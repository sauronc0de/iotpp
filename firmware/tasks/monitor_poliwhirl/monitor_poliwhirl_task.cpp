#include "monitor_poliwhirl_task.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <iterator>
#include <type_traits>
#include "dex.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "monitoring.hpp"
#include "mpu6050.hpp"
#include "laundry_control.hpp"
#include "machine_detector.hpp"
#include "sdkconfig.h"
#include "udp_async.hpp"
#include "utc.hpp"
#include "vibration_window.hpp"
#include "wifi.h"

// Laundry monitoring: one MPU-6050 per machine, each on its own I2C bus and
// its own DEX peripheral instance: Poliwag on the dryer (on top), Poliwhirl on
// the washer. The FIFO is read at 250 Hz and every sample window is summarized
// and published like Pikachu (15-minute FIFO, periodic sends). Each window also
// drives the machine's on/off detector; the washer's discounts the share of the
// dryer's vibration that reaches it.
namespace
{
constexpr char TAG[] = "laundry";
constexpr std::int64_t RetryUs = 5000000;
constexpr std::int64_t ReplayGapUs = 20000; // Bounded replay: at most 50 packets/s.
constexpr std::int64_t ShareMaxAgeUs = 5000000; // A dryer sensor window older than this is not used.
constexpr TickType_t LoopTicks = pdMS_TO_TICKS(20); // FIFO holds ~340 ms at 250 Hz.
constexpr auto MonitoringCommand = dex::CommandId::PeripheralMonitoring;
using Dryer = dex::Poliwag::Peripheral;
using Washer = dex::Poliwhirl::Peripheral;

// One sensor: its DEX peripheral instance and its I2C bus.
struct Instance
{
  std::uint8_t id;
  i2c_port_num_t port;
  gpio_num_t sda, scl;
  std::uint8_t address;
};
#if CONFIG_POLIWAG
constexpr Instance DryerInstance{CONFIG_POLIWAG_PERIPHERAL_ID, CONFIG_POLIWAG_I2C_PORT,
                                 static_cast<gpio_num_t>(CONFIG_POLIWAG_SDA_GPIO),
                                 static_cast<gpio_num_t>(CONFIG_POLIWAG_SCL_GPIO), CONFIG_POLIWAG_ADDRESS};
#endif
#if CONFIG_POLIWHIRL
constexpr Instance WasherInstance{CONFIG_POLIWHIRL_PERIPHERAL_ID, CONFIG_POLIWHIRL_I2C_PORT,
                                  static_cast<gpio_num_t>(CONFIG_POLIWHIRL_SDA_GPIO),
                                  static_cast<gpio_num_t>(CONFIG_POLIWHIRL_SCL_GPIO), CONFIG_POLIWHIRL_ADDRESS};
#endif
static_assert(CONFIG_POLIWAG || CONFIG_POLIWHIRL, "Laundry monitoring needs the dryer or the washer sensor");
#if CONFIG_POLIWAG && CONFIG_POLIWHIRL
static_assert(CONFIG_POLIWAG_I2C_PORT != CONFIG_POLIWHIRL_I2C_PORT, "Each sensor needs its own I2C controller");
static_assert(CONFIG_POLIWAG_PERIPHERAL_ID != CONFIG_POLIWHIRL_PERIPHERAL_ID, "DEX peripheral instance IDs must be unique");
#endif

SemaphoreHandle_t controlMutex = nullptr; // Guards every instance's Control.

// The dryer sensor's latest window, for the washer: a spin sways the dryer on
// top more than the washer itself. Both monitors run in the same task: no
// locking needed.
struct DryerShare
{
  bool valid = false;
  double spinMg = 0;  // RMS at 10–30 Hz (band 1)
  double dryerMg = 0; // RMS at 60–125 Hz (band 3)
  std::int64_t atUs = 0;
} dryerShare;

template <typename P>
struct Monitor
{
  using Config = typename P::Config;
  using Publication = typename P::Monitoring;
  using Sample = decltype(Publication::data);
  using History = monitoring::HistoryOf<Publication>;
  using Packet = dex::ResponsePacket<dex::peripheral::AddressedData<Publication>>;
  static constexpr bool IsWasher = std::is_same_v<P, Washer>;

  const Instance *instance = nullptr;
  laundry::Control<P> *control = nullptr;
  std::atomic<bool> sensorReady{false};
  std::atomic<dex::vibration::Machine> machine{dex::vibration::Machine::Unknown};
  mpu6050::Sensor sensor;
  udp::AsyncClient collector;
  History history;
  void *storage = nullptr;
  std::size_t historySlots = 0;
  Config config{};
  std::uint32_t configRevision = 0;
  laundry::Window window;
  laundry::Detector detector;
  Sample sample{};
  mpu6050::Reading readings[64];
  std::int64_t windowStart = 0, windowEnd = 0;
  std::uint32_t inFlight = 0, sensorErrors = 0;
  bool sendPending = false, draining = false, wiringChecked = false, historyReduced = false;
  std::int64_t nextNetwork = 0, nextPublish = 0, nextSend = 0, nextAllocation = 0, nextSensor = 0, nextDiagnostics = 0;
  std::uint32_t accepted = 0, sent = 0, lostWindows = 0, closeUs = 0; // closeUs: slowest window close
  // Usual mean acceleration (LSB): where gravity sits for this mounting. Many
  // windows refused in a row mean the sensor was moved: it is learnt again.
  std::array<double, 3> gravity{};
  bool gravityKnown = false;
  std::uint32_t refusedInRow = 0;
  static constexpr std::uint32_t RelearnAfterRefused = 60;
  static constexpr double GravityFollow = 0.01; // per window

  void restart_window(std::int64_t now)
  {
    window.reset();
    if(gravityKnown)
      window.set_reference(gravity);
    windowStart = now;
    windowEnd = now + config.monitoring.samplePeriodMs * 1000LL;
  }

  void diagnostics(std::int64_t now)
  {
    if(now < nextDiagnostics)
      return;
    nextDiagnostics = now + 30000000;
    ESP_LOGI(TAG, "%s #%u monitoring %s -> %s:%u, window/publish=%u/%u ms; sensor=%s, windows/sent/lost=%u/%u/%u, queued=%u, FIFO overflows/resyncs=%u/%u, slowest close=%u us, UDP=%s; machine=%s, level=%.1f mg",
             P::name, unsigned(instance->id), config.monitoring.enabled ? "enabled" : "disabled", CONFIG_MONITOR_HOST, unsigned(CONFIG_POLIWHIRL_PORT),
             unsigned(config.monitoring.samplePeriodMs), unsigned(config.monitoring.publishPeriodMs),
             sensorReady ? "ready" : "not ready", unsigned(accepted), unsigned(sent), unsigned(lostWindows),
             unsigned(history.size()), unsigned(sensor.overflows()), unsigned(sensor.resyncs()), unsigned(closeUs), collector.ready() ? "ready" : "not ready",
             machine == dex::vibration::Machine::On ? "ON" : machine == dex::vibration::Machine::Off ? "OFF" : "unknown", detector.level());
  }

  void configuration(std::int64_t now)
  {
    // A rare flash write must not block acquisition.
    if(xSemaphoreTake(controlMutex, 0) != pdTRUE)
      return;
    const auto revision = control->revision();
    const auto candidate = control->config();
    xSemaphoreGive(controlMutex);
    if(revision == configRevision)
      return;
    const bool newWindow = candidate.monitoring.samplePeriodMs != config.monitoring.samplePeriodMs;
    config = candidate;
    configRevision = revision;
    if(newWindow)
    {
      restart_window(now);
      nextAllocation = 0;
      historyReduced = false;
    }
    nextPublish = now + config.monitoring.publishPeriodMs * 1000LL;
    draining = false;
  }

  void network(std::int64_t now)
  {
    if(!wifi::is_connected() || now < nextNetwork)
      return;
    if(!collector.ready() && CONFIG_MONITOR_HOST[0] != '\0')
      collector.initialize(CONFIG_MONITOR_HOST, CONFIG_POLIWHIRL_PORT);
    nextNetwork = now + RetryUs;
  }

  void allocate_history(std::int64_t now)
  {
    const auto slots = History::capacity(config.monitoring.samplePeriodMs);
    if((storage != nullptr && (historySlots >= slots || historyReduced)) || !config.monitoring.enabled || now < nextAllocation)
      return;
    constexpr std::size_t Headroom = 32768; // Wi-Fi/lwIP keep their last RAM.
    constexpr std::size_t MinSlots = 120;   // Shorter queues only shorten what survives a receiver outage.
    const auto entry = History::required_bytes(config.monitoring.samplePeriodMs) / slots;
    auto granted = slots;
    void *replacement = heap_caps_malloc(granted * entry, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if(replacement == nullptr)
    {
      // Without PSRAM both sensors' 15-minute queues may not fit: take what is left.
      const auto free = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      const auto total = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
      const auto usable = total > Headroom ? std::min(free, total - Headroom) : 0;
      granted = std::min(slots, usable / entry);
      if(granted >= MinSlots && (storage == nullptr || granted > historySlots))
        replacement = heap_caps_malloc(granted * entry, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if(replacement == nullptr)
    {
      ESP_LOGE(TAG, "%s #%u queue needs %u bytes; internal free/largest block: %u/%u bytes", P::name,
               unsigned(instance->id), unsigned(slots * entry), unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
               unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
      nextAllocation = now + 30000000;
      return;
    }
    if(storage == nullptr)
      history.initialize(replacement, granted);
    else
    {
      history.relocate(replacement, granted); // Growing only; preserves every entry.
      heap_caps_free(storage);
    }
    storage = replacement;
    historySlots = granted;
    historyReduced = granted < slots;
    nextPublish = now + config.monitoring.publishPeriodMs * 1000LL;
    ESP_LOGI(TAG, "%s #%u queue: %u of %u slots (%u s), %u bytes", P::name, unsigned(instance->id), unsigned(granted),
             unsigned(slots), unsigned(granted * config.monitoring.samplePeriodMs / 1000), unsigned(granted * entry));
  }

  void acquisition(std::int64_t now)
  {
    if(!sensorReady)
    {
      if(now < nextSensor)
        return;
      const auto error = sensor.initialize({instance->port, instance->sda, instance->scl, instance->address,
                                            dex::vibration::SensorRateHz});
      if(error != ESP_OK)
      {
        ESP_LOGW(TAG, "%s #%u MPU-6050 not available: %s; retrying", P::name, unsigned(instance->id), esp_err_to_name(error));
        if(!wiringChecked)
          check_wiring();
        nextSensor = now + RetryUs;
        return;
      }
      sensorReady = true;
      sensorErrors = 0;
      restart_window(now);
    }
    allocate_history(now);
    std::size_t count = 0;
    const auto error = sensor.read(readings, std::size(readings), count);
    if(error == ESP_ERR_INVALID_SIZE)
    {
      // Readings were lost: the window would misreport its rate and spectrum.
      ESP_LOGW(TAG, "%s #%u MPU-6050 FIFO overflow; window discarded", P::name, unsigned(instance->id));
      ++lostWindows;
      restart_window(now);
      return;
    }
    if(error != ESP_OK)
    {
      if(++sensorErrors >= 10)
      {
        ESP_LOGE(TAG, "%s #%u MPU-6050 stopped answering: %s; reinitializing", P::name, unsigned(instance->id), esp_err_to_name(error));
        sensorReady = false;
        lose_detection();
      }
      return;
    }
    sensorErrors = 0;
    for(std::size_t i = 0; i < count; ++i)
      window.add(readings[i]);
    if(now < windowEnd)
      return;
    if(!window.plausible(gravityKnown ? &gravity : nullptr))
    {
      ESP_LOGW(TAG, "%s #%u MPU-6050 readings out of step; FIFO resynchronized, window discarded", P::name, unsigned(instance->id));
      sensor.resynchronize();
      ++lostWindows;
      if(++refusedInRow >= RelearnAfterRefused)
        gravityKnown = false;
      restart_window(now);
      return;
    }
    refusedInRow = 0;
    for(int axis = 0; axis < 3; ++axis)
      gravity[axis] = gravityKnown ? gravity[axis] + (window.accel_mean(axis) - gravity[axis]) * GravityFollow : window.accel_mean(axis);
    gravityKnown = true;
    const double seconds = (now - windowStart) / 1e6;
    // The rate the sensor really delivered, which the spectrum is based on.
    const double rate = seconds > 0 && window.count() != 0 ? window.count() / seconds : dex::vibration::SensorRateHz;
    const auto spectrum = window.analyze(rate);
    detect(now, spectrum);
    const auto utc = utc::get();
    if(config.monitoring.enabled && storage != nullptr && window.count() != 0 && utc != 0)
    {
      float temperature = 0;
      sensor.temperature(temperature);
      window.summarize(sample, spectrum, temperature);
      history.push({utc, sample}, static_cast<std::uint32_t>(now / 1000000));
      ++accepted;
    }
    closeUs = std::max<std::uint32_t>(closeUs, esp_timer_get_time() - now);
    restart_window(now);
  }

  static constexpr std::size_t SpinBand = 1;  // 10–30 Hz: a washer spin
  static constexpr std::size_t DryerBand = 3; // 60–125 Hz: the dryer's drum and motor

  // One step of the on/off detector per window; fills the detection fields.
  // Dryer: its sensor at 60–125 Hz. Washer: both sensors at 10–30 Hz (the dryer
  // sensor's latest window, if recent), minus the dryer's own share there.
  void detect(std::int64_t now, const laundry::Window::Spectrum &spectrum)
  {
    sample = Sample{};
    if(window.count() == 0)
      return;
    double power = 0;
    if constexpr(IsWasher)
    {
      double share = 0;
      power = spectrum.bands[SpinBand] * spectrum.bands[SpinBand];
      if(dryerShare.valid && now - dryerShare.atUs < ShareMaxAgeUs)
      {
        share = config.crossTalk / 1000.0 * dryerShare.dryerMg;
        power += dryerShare.spinMg * dryerShare.spinMg;
      }
      power -= share * share;
      sample.crossTalk = laundry::saturate<std::uint16_t>(share * 10);
    }
    else
    {
      power = spectrum.bands[DryerBand] * spectrum.bands[DryerBand];
      dryerShare = {true, spectrum.bands[SpinBand], spectrum.bands[DryerBand], now};
    }
    detector.update(now / 1e6, power, config.detection);
    const auto state = detector.state();
    if(state != machine.load())
      ESP_LOGI(TAG, "%s #%u machine %s (level %.1f mg)", P::name, unsigned(instance->id),
               state == dex::vibration::Machine::On ? "ON" : state == dex::vibration::Machine::Off ? "OFF" : "unknown",
               detector.level());
    machine = state;
    sample.machine = state;
    sample.level = laundry::saturate<std::uint16_t>(detector.level() * 10);
  }

  void lose_detection()
  {
    detector.reset();
    machine = dex::vibration::Machine::Unknown;
    if constexpr(!IsWasher)
      dryerShare.valid = false;
  }

  // Once, when the sensor does not answer: list what is on the bus, with the
  // configured pins and with SDA/SCL swapped, to tell wiring from address issues.
  void check_wiring()
  {
    wiringChecked = true;
    sensor.release();
    const auto sda = instance->sda, scl = instance->scl;
    for(const bool swapped : {false, true})
    {
      std::uint8_t found[8];
      const auto count = mpu6050::scan(instance->port, swapped ? scl : sda, swapped ? sda : scl, found, std::size(found));
      char list[8 * 5 + 1] = "none";
      for(std::size_t i = 0; i < count; ++i)
        std::snprintf(list + 5 * i, sizeof(list) - 5 * i, "0x%02x ", found[i]);
      ESP_LOGW(TAG, "%s #%u I2C scan SDA=%d SCL=%d%s: %s", P::name, unsigned(instance->id), int(swapped ? scl : sda), int(swapped ? sda : scl),
               swapped ? " (swapped)" : "", list);
    }
  }

  void publish(std::int64_t now)
  {
    if(storage == nullptr)
      return;
    history.expire(static_cast<std::uint32_t>(now / 1000000)); // Immune to UTC corrections.
    if(sendPending)
    {
      if(collector.send_pending())
        return;
      sendPending = false;
      // This is only local lwIP completion, never a receiver acknowledgement.
      if(collector.last_send_error() == ESP_OK)
      {
        history.consume(inFlight);
        ++sent;
      }
      nextSend = now + ReplayGapUs;
    }
    if(!config.monitoring.enabled)
      return;
    if(now >= nextPublish)
    {
      draining = true;
      const std::int64_t period = config.monitoring.publishPeriodMs * 1000LL;
      nextPublish += ((now - nextPublish) / period + 1) * period;
    }
    if(history.size() == 0)
    {
      draining = false;
      return;
    }
    if(!draining || !collector.ready() || !wifi::is_connected() || now < nextSend)
      return;
    Packet publication{};
    publication.command = MonitoringCommand;
    publication.data.peripheralId = instance->id;
    publication.data.data = *history.front();
    const auto id = history.front_id();
    if(collector.send(&publication, sizeof(publication)) == ESP_OK)
    {
      inFlight = id;
      sendPending = true;
    }
    else
      nextSend = now + ReplayGapUs;
  }
};

// Static: stable callback addresses, and the FIFOs stay out of the task stack.
#if CONFIG_POLIWAG
laundry::Control<Dryer> dryerControl{CONFIG_POLIWAG_PERIPHERAL_ID, CONFIG_POLIWHIRL_SAMPLE_PERIOD_MS,
                                     CONFIG_POLIWHIRL_PUBLISH_PERIOD_MS};
Monitor<Dryer> dryer;
#endif
#if CONFIG_POLIWHIRL
laundry::Control<Washer> washerControl{CONFIG_POLIWHIRL_PERIPHERAL_ID, CONFIG_POLIWHIRL_SAMPLE_PERIOD_MS,
                                       CONFIG_POLIWHIRL_PUBLISH_PERIOD_MS};
Monitor<Washer> washer;
#endif

// Calls f(monitor) on every configured monitor, the dryer first: the washer
// then uses the dryer's window of the same loop.
template <typename F>
void for_each_monitor(F &&f)
{
#if CONFIG_POLIWAG
  f(dryer);
#endif
#if CONFIG_POLIWHIRL
  f(washer);
#endif
}

// Calls f(monitor) on the monitor of peripheral `id`; false when there is none.
template <typename F>
bool with_monitor(std::uint8_t id, F &&f)
{
  bool found = false;
  for_each_monitor([&](auto &monitor) {
    if(!found && monitor.instance->id == id)
    {
      found = true;
      f(monitor);
    }
  });
  return found;
}

// One task drives every sensor: each step is short and the buses are separate,
// so a slow or missing sensor never starves the other one's FIFO.
void monitor_laundry_task(void *)
{
  auto nextWake = xTaskGetTickCount();
  while(true)
  {
    for_each_monitor([](auto &monitor) {
      const auto now = esp_timer_get_time();
      monitor.configuration(now);
      monitor.network(now);
      monitor.acquisition(now);
      monitor.publish(now);
      monitor.diagnostics(now);
    });
    xTaskDelayUntil(&nextWake, LoopTicks);
  }
}

template <typename P>
dex::ProcessResult status_reply(const Monitor<P> &monitor, const dex::Request &request, std::uint8_t *response,
                                std::size_t capacity)
{
  dex::Error error = dex::Error::None;
  dex::peripheral::AddressedData<typename P::Status> packet{};
  if(request.data.size != 1)
    error = dex::Error::InvalidParameter;
  else
  {
    packet.peripheralId = monitor.instance->id;
    auto &status = packet.data;
    const bool ready = monitor.sensorReady;
    status.state = !ready ? dex::State::Fault : monitor.config.monitoring.enabled ? dex::State::Running : dex::State::Disabled;
    status.errors = ready ? dex::Error::None : dex::Error::SensorFailed;
    status.notifications = dex::Notification::None;
    status.machine = monitor.machine;
  }
  const auto encoded = dex::encode_response(
      {request.command, error, error == dex::Error::None ? dex::as_bytes(packet) : dex::Bytes{}}, response, capacity);
  return {encoded.error, encoded.size, dex::Action::None};
}

dex::ProcessResult reply_error(const dex::Request &request, dex::Error error, std::uint8_t *response, std::size_t capacity)
{
  const auto encoded = dex::encode_response({request.command, error, {}}, response, capacity);
  return {encoded.error, encoded.size, dex::Action::None};
}
} // namespace

bool is_monitor_poliwhirl_peripheral(std::uint8_t id)
{
  return with_monitor(id, [](auto &) {});
}

dex::ProcessResult process_monitor_poliwhirl_request(const dex::Request &request, std::uint8_t *response, std::size_t capacity)
{
  if(request.data.data == nullptr || request.data.size == 0)
    return reply_error(request, dex::Error::InvalidParameter, response, capacity);
  dex::ProcessResult result{};
  const bool found = with_monitor(request.data.data[0], [&](auto &monitor) {
    if(request.command == dex::CommandId::PeripheralStatus)
    {
      result = status_reply(monitor, request, response, capacity);
      return;
    }
    config_store::Transaction transaction;
    if(!transaction)
    {
      result = reply_error(request, dex::Error::NotReady, response, capacity);
      return;
    }
    xSemaphoreTake(controlMutex, portMAX_DELAY);
    result = monitor.control->process(request, response, capacity);
    xSemaphoreGive(controlMutex);
  });
  return found ? result : reply_error(request, dex::Error::InvalidParameter, response, capacity);
}

esp_err_t restore_monitor_poliwhirl_config()
{
  controlMutex = xSemaphoreCreateMutex();
  if(controlMutex == nullptr)
    return ESP_ERR_NO_MEM;
#if CONFIG_POLIWAG
  dryer.instance = &DryerInstance;
  dryer.control = &dryerControl;
#endif
#if CONFIG_POLIWHIRL
  washer.instance = &WasherInstance;
  washer.control = &washerControl;
#endif
  esp_err_t error = ESP_OK;
  for_each_monitor([&](auto &monitor) {
    if(error != ESP_OK)
      return;
    const auto result = monitor.control->restore();
    if(result != config_store::Result::Ok && result != config_store::Result::NotFound)
    {
      ESP_LOGE(TAG, "#%u cannot restore its configuration (%d)", unsigned(monitor.instance->id), int(result));
      error = ESP_FAIL;
      return;
    }
    if(!monitor.control->valid(monitor.control->config()))
    {
      error = ESP_ERR_INVALID_ARG;
      return;
    }
    monitor.config = monitor.control->config();
    monitor.configRevision = monitor.control->revision();
  });
  return error;
}

esp_err_t start_monitor_poliwhirl_task()
{
  bool pins = true;
  for_each_monitor([&](auto &monitor) { pins = pins && monitor.instance->sda != monitor.instance->scl; });
  if(!pins)
    return ESP_ERR_INVALID_ARG;
  // The sensors are initialized by the task and retried: a missing or loose MPU
  // is reported as SensorFailed instead of stopping the device.
  return xTaskCreate(monitor_laundry_task, "laundry", 8192, nullptr, 4, nullptr) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
