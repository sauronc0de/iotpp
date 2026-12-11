#include "mpu6050.hpp"

#include <algorithm>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace mpu6050
{
namespace
{
constexpr char Tag[] = "mpu6050";
constexpr int TimeoutMs = 50;
constexpr std::size_t ReadingBytes = 12; // Accel XYZ then gyro XYZ, big-endian.
constexpr std::size_t FifoBytes = 1024;      // MPU-6050
constexpr std::size_t SmallFifoBytes = 512;  // MPU-6500 family (WHO_AM_I 0x70) default
constexpr std::size_t BurstReadings = 10;

// Register map (MPU-6000/6050 Register Map, rev 4.2).
constexpr std::uint8_t SmplrtDiv = 0x19, ConfigReg = 0x1A, GyroConfig = 0x1B, AccelConfig = 0x1C, AccelConfig2 = 0x1D;
constexpr std::uint8_t FifoEn = 0x23, IntPinCfg = 0x37, IntEnable = 0x38, IntStatus = 0x3A;
constexpr std::uint8_t TempOutH = 0x41, SignalPathReset = 0x68, UserCtrl = 0x6A, PwrMgmt1 = 0x6B;
constexpr std::uint8_t FifoCountH = 0x72, FifoRw = 0x74, WhoAmI = 0x75;
constexpr std::uint8_t FifoOverflow = 0x10;

std::int16_t be16(const std::uint8_t *p) { return static_cast<std::int16_t>((p[0] << 8) | p[1]); }
} // namespace

esp_err_t Sensor::write(std::uint8_t reg, std::uint8_t value)
{
  const std::uint8_t data[] = {reg, value};
  return i2c_master_transmit(device_, data, sizeof(data), TimeoutMs);
}

esp_err_t Sensor::read_registers(std::uint8_t reg, std::uint8_t *data, std::size_t size)
{
  return i2c_master_transmit_receive(device_, &reg, 1, data, size, TimeoutMs);
}

esp_err_t Sensor::reset_fifo()
{
  auto error = write(UserCtrl, 0x04); // FIFO_RESET (clears itself), FIFO disabled
  if(error == ESP_OK)
    error = write(UserCtrl, 0x40);    // FIFO_EN
  return error;
}

esp_err_t Sensor::resynchronize()
{
  ++resyncs_;
  return reset_fifo();
}

esp_err_t Sensor::initialize(const Config &config)
{
  if(config.rateHz == 0 || config.rateHz > 1000 || 1000 % config.rateHz != 0)
    return ESP_ERR_INVALID_ARG;
  // Safe to call again after a failure: the bus and device are created once.
  esp_err_t error = ESP_OK;
  if(bus_ == nullptr)
  {
    i2c_master_bus_config_t bus{};
    bus.i2c_port = config.port;
    bus.sda_io_num = config.sda;
    bus.scl_io_num = config.scl;
    bus.clk_source = I2C_CLK_SRC_DEFAULT;
    bus.glitch_ignore_cnt = 7;
    bus.flags.enable_internal_pullup = true; // The GY-521 also has 4.7 kΩ pull-ups.
    if((error = i2c_new_master_bus(&bus, &bus_)) != ESP_OK)
    {
      bus_ = nullptr;
      return error;
    }
  }
  // A reset in the middle of a read leaves the sensor holding SDA low: clock the
  // bus free before talking to it.
  i2c_master_bus_reset(bus_);
  error = i2c_master_probe(bus_, config.address, TimeoutMs);
  ESP_LOGI(Tag, "I2C SDA=%d SCL=%d address=0x%02x: %s", int(config.sda), int(config.scl),
           unsigned(config.address), esp_err_to_name(error));
  if(error != ESP_OK)
    return error;
  if(device_ == nullptr)
  {
    i2c_device_config_t device{};
    device.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    device.device_address = config.address;
    device.scl_speed_hz = 400000;
    if((error = i2c_master_bus_add_device(bus_, &device, &device_)) != ESP_OK)
    {
      device_ = nullptr;
      return error;
    }
  }

  if((error = write(PwrMgmt1, 0x80)) != ESP_OK) // DEVICE_RESET
    return error;
  vTaskDelay(pdMS_TO_TICKS(100));
  if((error = write(SignalPathReset, 0x07)) != ESP_OK)
    return error;
  vTaskDelay(pdMS_TO_TICKS(100));
  if((error = read_registers(WhoAmI, &identity_, 1)) != ESP_OK)
    return error;
  // Genuine parts answer 0x68; compatible clones answer other values.
  ESP_LOGI(Tag, "WHO_AM_I=0x%02x%s", identity_, identity_ == 0x68 ? "" : " (not a genuine MPU-6050 ID; continuing)");
  const std::uint8_t setup[][2] = {
      {PwrMgmt1, 0x01},                                         // Wake, PLL on gyro X
      {ConfigReg, 0x02},                                        // DLPF ~94 Hz: below Nyquist at 250 Hz, gyro at 1 kHz
      {SmplrtDiv, static_cast<std::uint8_t>(1000 / config.rateHz - 1)},
      {GyroConfig, 0x00},                                       // ±250 °/s
      {AccelConfig, 0x00},                                      // ±2 g
      {IntPinCfg, 0x00},
      {IntEnable, FifoOverflow},                                // INT pin is not used yet
      {FifoEn, 0x78},                                           // Gyro XYZ + accel into the FIFO
  };
  for(const auto &[reg, value] : setup)
    if((error = write(reg, value)) != ESP_OK)
      return error;
  // Compatible parts (MPU-6500 family) filter the accelerometer separately and
  // have a smaller FIFO. The register does not exist on a genuine MPU-6050.
  fifoBytes_ = identity_ == 0x68 ? FifoBytes : SmallFifoBytes;
  if(identity_ != 0x68 && (error = write(AccelConfig2, 0x02)) != ESP_OK) // Accel DLPF ~99 Hz
    return error;
  return reset_fifo();
}

void Sensor::release()
{
  if(device_)
    i2c_master_bus_rm_device(device_);
  if(bus_)
    i2c_del_master_bus(bus_);
  device_ = nullptr;
  bus_ = nullptr;
}

std::size_t scan(i2c_port_num_t port, gpio_num_t sda, gpio_num_t scl, std::uint8_t *found, std::size_t capacity)
{
  i2c_master_bus_config_t config{};
  config.i2c_port = port;
  config.sda_io_num = sda;
  config.scl_io_num = scl;
  config.clk_source = I2C_CLK_SRC_DEFAULT;
  config.glitch_ignore_cnt = 7;
  config.flags.enable_internal_pullup = true;
  i2c_master_bus_handle_t bus = nullptr;
  if(i2c_new_master_bus(&config, &bus) != ESP_OK)
    return 0;
  std::size_t count = 0;
  for(std::uint8_t address = 0x08; address < 0x78 && count < capacity; ++address)
    if(i2c_master_probe(bus, address, 20) == ESP_OK)
      found[count++] = address;
  i2c_del_master_bus(bus);
  return count;
}

esp_err_t Sensor::read(Reading *readings, std::size_t capacity, std::size_t &count)
{
  count = 0;
  std::uint8_t status = 0, raw[2];
  auto error = read_registers(IntStatus, &status, 1); // Reading clears it.
  if(error == ESP_OK)
    error = read_registers(FifoCountH, raw, sizeof(raw));
  if(error != ESP_OK)
    return error;
  const std::size_t bytes = (raw[0] << 8) | raw[1];
  // After an overflow the FIFO holds a partial reading at its head: start over.
  // A count that is not a multiple of a reading is normal: the sensor may be
  // writing one; the partial reading is read next time.
  if((status & FifoOverflow) || bytes >= fifoBytes_)
  {
    ++overflows_;
    error = reset_fifo();
    if(error == ESP_OK)
      error = read_registers(IntStatus, &status, 1); // Drop a flag raised before the reset.
    return error == ESP_OK ? ESP_ERR_INVALID_SIZE : error;
  }
  std::size_t available = std::min(bytes / ReadingBytes, capacity);
  std::uint8_t buffer[BurstReadings * ReadingBytes];
  while(available != 0)
  {
    const auto burst = std::min(available, BurstReadings);
    if((error = read_registers(FifoRw, buffer, burst * ReadingBytes)) != ESP_OK)
    {
      // The sensor may have popped part of the burst: the FIFO no longer starts
      // at a reading boundary and every later reading would mix accel and gyro.
      resynchronize();
      return error;
    }
    for(std::size_t i = 0; i < burst; ++i)
    {
      const auto *p = buffer + i * ReadingBytes;
      auto &r = readings[count++];
      for(int axis = 0; axis < 3; ++axis)
      {
        r.accel[axis] = be16(p + 2 * axis);
        r.gyro[axis] = be16(p + 6 + 2 * axis);
      }
    }
    available -= burst;
  }
  return ESP_OK;
}

esp_err_t Sensor::temperature(float &celsius)
{
  std::uint8_t raw[2];
  const auto error = read_registers(TempOutH, raw, sizeof(raw));
  if(error == ESP_OK)
    celsius = be16(raw) / 340.0f + 36.53f;
  return error;
}
} // namespace mpu6050
