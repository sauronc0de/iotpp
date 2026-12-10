#include "monitor_poliwhirl_task.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <iterator>
#include "dex.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "monitoring.hpp"
#include "mpu6050.hpp"
#include "poliwhirl_control.hpp"
#include "sdkconfig.h"
#include "udp_async.hpp"
#include "utc.hpp"
#include "vibration_window.hpp"
#include "wifi.h"

// Poliwhirl: reads the MPU-6050 FIFO at 250 Hz, summarizes every sample window
// and publishes the summaries like Pikachu (15-minute FIFO, periodic bursts).
// Detection is not implemented yet: `machine` is Unknown (detailed mode).
namespace
{
constexpr char TAG[] = "poliwhirl";
constexpr std::int64_t RetryUs = 5000000;
constexpr std::int64_t ReplayGapUs = 20000; // Bounded replay: at most 50 packets/s.
constexpr TickType_t LoopTicks = pdMS_TO_TICKS(20); // FIFO holds ~340 ms at 250 Hz.
constexpr auto MonitoringCommand = dex::CommandId::PeripheralMonitoring;
using Poliwhirl = dex::Poliwhirl::MonitoringPublication;
using Publication = dex::ResponsePacket<dex::peripheral::AddressedData<Poliwhirl>>;
using History = monitoring::HistoryOf<Poliwhirl>;
static_assert(sizeof(Publication) == 57);

SemaphoreHandle_t controlMutex = nullptr;
poliwhirl::Control control{CONFIG_POLIWHIRL_PERIPHERAL_ID, CONFIG_POLIWHIRL_SAMPLE_PERIOD_MS, CONFIG_POLIWHIRL_PUBLISH_PERIOD_MS};
std::atomic<bool> sensorReady{false};

struct Monitor
{
  mpu6050::Sensor sensor;
  udp::AsyncClient collector;
  History history;
  void *storage = nullptr;
  std::size_t historySlots = 0;
  dex::Poliwhirl::ConfigData config{};
  std::uint32_t configRevision = 0;
  poliwhirl::Window window;
  mpu6050::Reading readings[64];
  std::int64_t windowStart = 0, windowEnd = 0;
  std::uint32_t inFlight = 0, sensorErrors = 0;
  bool sendPending = false, draining = false, wiringChecked = false;
  std::int64_t nextNetwork = 0, nextPublish = 0, nextSend = 0, nextAllocation = 0, nextSensor = 0, nextDiagnostics = 0;
  std::uint32_t accepted = 0, sent = 0, lostWindows = 0, closeUs = 0; // closeUs: slowest window close

  void restart_window(std::int64_t now)
  {
    window.reset();
    windowStart = now;
    windowEnd = now + config.monitoring.samplePeriodMs * 1000LL;
  }

  void diagnostics(std::int64_t now)
  {
    if(now < nextDiagnostics)
      return;
    nextDiagnostics = now + 30000000;
    ESP_LOGI(TAG, "Monitoring %s -> %s:%u, window/publish=%u/%u ms; sensor=%s, windows/sent/lost=%u/%u/%u, queued=%u, FIFO overflows=%u, slowest close=%u us, UDP=%s",
             config.monitoring.enabled ? "enabled" : "disabled", CONFIG_MONITOR_HOST, unsigned(CONFIG_POLIWHIRL_PORT),
             unsigned(config.monitoring.samplePeriodMs), unsigned(config.monitoring.publishPeriodMs),
             sensorReady ? "ready" : "not ready", unsigned(accepted), unsigned(sent), unsigned(lostWindows),
             unsigned(history.size()), unsigned(sensor.overflows()), unsigned(closeUs), collector.ready() ? "ready" : "not ready");
  }

  void configuration(std::int64_t now)
  {
    // A rare flash write must not block acquisition.
    if(xSemaphoreTake(controlMutex, 0) != pdTRUE)
      return;
    const auto revision = control.revision();
    const auto candidate = control.config();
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
    if((storage != nullptr && historySlots >= slots) || !config.monitoring.enabled || now < nextAllocation)
      return;
    const auto bytes = History::required_bytes(config.monitoring.samplePeriodMs);
    void *replacement = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    // Keep headroom for Wi-Fi/lwIP; do not consume their last RAM block.
    if(replacement == nullptr && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) > bytes + 32768)
      replacement = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if(replacement == nullptr)
    {
      ESP_LOGE(TAG, "15-minute FIFO needs %u bytes; internal free/largest block: %u/%u bytes",
               unsigned(bytes), unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
               unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
      nextAllocation = now + 30000000;
      return;
    }
    if(storage == nullptr)
      history.initialize(replacement, slots);
    else
    {
      history.relocate(replacement, slots); // Growing only; preserves every entry.
      heap_caps_free(storage);
    }
    storage = replacement;
    historySlots = slots;
    nextPublish = now + config.monitoring.publishPeriodMs * 1000LL;
    ESP_LOGI(TAG, "15-minute FIFO: %u slots, %u bytes", unsigned(slots), unsigned(bytes));
  }

  void acquisition(std::int64_t now)
  {
    if(!sensorReady)
    {
      if(now < nextSensor)
        return;
      const auto error = sensor.initialize({CONFIG_POLIWHIRL_I2C_PORT, static_cast<gpio_num_t>(CONFIG_POLIWHIRL_SDA_GPIO),
                                            static_cast<gpio_num_t>(CONFIG_POLIWHIRL_SCL_GPIO), CONFIG_POLIWHIRL_ADDRESS,
                                            dex::Poliwhirl::SensorRateHz});
      if(error != ESP_OK)
      {
        ESP_LOGW(TAG, "MPU-6050 not available: %s; retrying", esp_err_to_name(error));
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
      ESP_LOGW(TAG, "MPU-6050 FIFO overflow; window discarded");
      ++lostWindows;
      restart_window(now);
      return;
    }
    if(error != ESP_OK)
    {
      if(++sensorErrors >= 10)
      {
        ESP_LOGE(TAG, "MPU-6050 stopped answering: %s; reinitializing", esp_err_to_name(error));
        sensorReady = false;
      }
      return;
    }
    sensorErrors = 0;
    for(std::size_t i = 0; i < count; ++i)
      window.add(readings[i]);
    if(now < windowEnd)
      return;
    const auto utc = utc::get();
    if(config.monitoring.enabled && storage != nullptr && window.count() != 0 && utc != 0)
    {
      float temperature = 0;
      sensor.temperature(temperature);
      const double seconds = (now - windowStart) / 1e6;
      // The rate the sensor really delivered, which the spectrum is based on.
      const double rate = seconds > 0 ? window.count() / seconds : dex::Poliwhirl::SensorRateHz;
      history.push({utc, window.summarize(rate, temperature)}, static_cast<std::uint32_t>(now / 1000000));
      ++accepted;
      closeUs = std::max<std::uint32_t>(closeUs, esp_timer_get_time() - now);
    }
    restart_window(now);
  }

  // Once, when the sensor does not answer: list what is on the bus, with the
  // configured pins and with SDA/SCL swapped, to tell wiring from address issues.
  void check_wiring()
  {
    wiringChecked = true;
    sensor.release();
    const auto sda = static_cast<gpio_num_t>(CONFIG_POLIWHIRL_SDA_GPIO), scl = static_cast<gpio_num_t>(CONFIG_POLIWHIRL_SCL_GPIO);
    for(const bool swapped : {false, true})
    {
      std::uint8_t found[8];
      const auto count = mpu6050::scan(CONFIG_POLIWHIRL_I2C_PORT, swapped ? scl : sda, swapped ? sda : scl, found, std::size(found));
      char list[8 * 5 + 1] = "none";
      for(std::size_t i = 0; i < count; ++i)
        std::snprintf(list + 5 * i, sizeof(list) - 5 * i, "0x%02x ", found[i]);
      ESP_LOGW(TAG, "I2C scan SDA=%d SCL=%d%s: %s", int(swapped ? scl : sda), int(swapped ? sda : scl),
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
    Publication publication{};
    publication.command = MonitoringCommand;
    publication.data.peripheralId = CONFIG_POLIWHIRL_PERIPHERAL_ID;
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

// Static: stable callback addresses, and the FIFO stays out of the task stack.
Monitor monitor;

void monitor_poliwhirl_task(void *)
{
  auto nextWake = xTaskGetTickCount();
  while(true)
  {
    const auto now = esp_timer_get_time();
    monitor.configuration(now);
    monitor.network(now);
    monitor.acquisition(now);
    monitor.publish(now);
    monitor.diagnostics(now);
    xTaskDelayUntil(&nextWake, LoopTicks);
  }
}

dex::ProcessResult status_reply(const dex::Request &request, std::uint8_t *response, std::size_t capacity)
{
  dex::Error error = dex::Error::None;
  dex::peripheral::AddressedData<dex::Poliwhirl::StatusData> packet{};
  if(request.data.size != 1)
    error = dex::Error::InvalidParameter;
  else
  {
    packet.peripheralId = CONFIG_POLIWHIRL_PERIPHERAL_ID;
    auto &status = packet.data;
    const bool ready = sensorReady;
    status.state = !ready ? dex::State::Fault : monitor.config.monitoring.enabled ? dex::State::Running : dex::State::Disabled;
    status.errors = ready ? dex::Error::None : dex::Error::SensorFailed;
    status.notifications = dex::Notification::None;
    status.machine = dex::Poliwhirl::Machine::Unknown;
  }
  const auto encoded = dex::encode_response(
      {request.command, error, error == dex::Error::None ? dex::as_bytes(packet) : dex::Bytes{}}, response, capacity);
  return {encoded.error, encoded.size, dex::Action::None};
}
} // namespace

dex::ProcessResult process_monitor_poliwhirl_request(const dex::Request &request, std::uint8_t *response, std::size_t capacity)
{
  if(request.command == dex::CommandId::PeripheralStatus)
    return status_reply(request, response, capacity);
  config_store::Transaction transaction;
  if(!transaction)
  {
    const auto encoded = dex::encode_response({request.command, dex::Error::NotReady, {}}, response, capacity);
    return {encoded.error, encoded.size, dex::Action::None};
  }
  xSemaphoreTake(controlMutex, portMAX_DELAY);
  const auto result = control.process(request, response, capacity);
  xSemaphoreGive(controlMutex);
  return result;
}

esp_err_t restore_monitor_poliwhirl_config()
{
  controlMutex = xSemaphoreCreateMutex();
  if(controlMutex == nullptr)
    return ESP_ERR_NO_MEM;
  const auto result = control.restore();
  if(result != config_store::Result::Ok && result != config_store::Result::NotFound)
  {
    ESP_LOGE(TAG, "Cannot restore Poliwhirl configuration (%d)", int(result));
    return ESP_FAIL;
  }
  if(!poliwhirl::Control::valid(control.config()))
    return ESP_ERR_INVALID_ARG;
  monitor.config = control.config();
  monitor.configRevision = control.revision();
  return ESP_OK;
}

esp_err_t start_monitor_poliwhirl_task()
{
  if(CONFIG_POLIWHIRL_SDA_GPIO == CONFIG_POLIWHIRL_SCL_GPIO)
    return ESP_ERR_INVALID_ARG;
  // The sensor is initialized by the task and retried: a missing or loose MPU
  // is reported as SensorFailed instead of stopping the device.
  return xTaskCreate(monitor_poliwhirl_task, "poliwhirl", 8192, nullptr, 4, nullptr) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
