#pragma once

#include <cstddef>
#include <cstdint>
#include "driver/i2c_master.h"
#include "esp_err.h"

// MPU-6050 over I2C with its hardware FIFO: the sensor samples accelerometer and
// gyroscope at a fixed rate and the application drains whole readings in bursts,
// so no reading is lost however the task is scheduled.
namespace mpu6050
{
inline constexpr float AccelLsbPerG = 16384.0f;  // ±2 g full scale
inline constexpr float GyroLsbPerDps = 131.0f;   // ±250 °/s full scale

struct Config
{
  i2c_port_num_t port;
  gpio_num_t sda;
  gpio_num_t scl;
  std::uint8_t address; // 0x68 (AD0 low) or 0x69
  std::uint32_t rateHz; // Output data rate: 1 kHz / n, at most 1000
};

struct Reading
{
  std::int16_t accel[3]; // X, Y, Z in LSB (AccelLsbPerG)
  std::int16_t gyro[3];  // X, Y, Z in LSB (GyroLsbPerDps)
};

class Sensor
{
public:
  esp_err_t initialize(const Config &config);
  // Moves up to `capacity` complete readings out of the FIFO. On overflow the
  // FIFO is reset (readings were lost) and ESP_ERR_INVALID_SIZE is returned.
  esp_err_t read(Reading *readings, std::size_t capacity, std::size_t &count);
  esp_err_t temperature(float &celsius);
  std::uint8_t identity() const { return identity_; } // WHO_AM_I
  void release(); // Frees the bus, e.g. to run scan() on the same controller.
  std::uint32_t overflows() const { return overflows_; }
  // Drops the FIFO contents to start again at a reading boundary, after an
  // interrupted read or when the readings no longer look like accel + gyro.
  esp_err_t resynchronize();
  std::uint32_t resyncs() const { return resyncs_; }

private:
  esp_err_t write(std::uint8_t reg, std::uint8_t value);
  esp_err_t read_registers(std::uint8_t reg, std::uint8_t *data, std::size_t size);
  esp_err_t reset_fifo();

  i2c_master_bus_handle_t bus_ = nullptr;
  i2c_master_dev_handle_t device_ = nullptr;
  std::uint8_t identity_ = 0;
  std::size_t fifoBytes_ = 1024;
  std::uint32_t overflows_ = 0;
  std::uint32_t resyncs_ = 0;
};
// Wiring check: the 7-bit addresses answering on a temporary bus with these
// pins. The controller must not be in use.
std::size_t scan(i2c_port_num_t port, gpio_num_t sda, gpio_num_t scl, std::uint8_t *found, std::size_t capacity);
} // namespace mpu6050
