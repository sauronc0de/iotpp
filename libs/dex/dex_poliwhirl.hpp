#pragma once

#include <array>
#include "dex_peripheral.hpp"

// Poliwhirl: washer/dryer activity from MPU-6050 vibration. Every sample window
// (the monitoring sample period, 1 s by default) is summarized on the device;
// the summary is enough to study wash and dry cycles and choose the detection
// algorithm, which will then fill `machine`.
namespace dex::Poliwhirl
{
inline constexpr std::uint8_t Type = 61;

#pragma pack(push, 1)
enum class Machine : std::uint8_t
{
  None = 0,   // Neither machine is running.
  Washer = 1,
  Dryer = 2,
  Both = 3,
  Unknown = 0xFF // No detection yet (detailed mode: data only).
};

// One axis over a window. `mean` keeps gravity (it shows the orientation);
// `rms` and `peak` are the vibration around that mean: the standard deviation
// and half the peak-to-peak range within the window.
struct AccelAxis
{
  std::int16_t mean;  // 0.1 mg per unit
  std::uint16_t rms;  // 0.1 mg
  std::uint16_t peak; // 0.1 mg
};
struct GyroAxis
{
  std::int16_t mean;  // 0.01 °/s per unit
  std::uint16_t rms;  // 0.01 °/s
  std::uint16_t peak; // 0.01 °/s
};

struct Sample
{
  Machine machine;
  std::array<AccelAxis, 3> accel;      // X, Y, Z
  std::array<GyroAxis, 3> gyro;        // X, Y, Z
  std::uint16_t vibration;             // 0.1 mg: RMS of |acceleration| around its mean
  std::uint16_t dominantFrequency;     // 0.1 Hz: strongest component of |acceleration|
  std::uint16_t dominantAmplitude;     // 0.1 mg: amplitude of that component
  std::int16_t temperature;            // 0.01 °C, MPU-6050 die temperature
  std::uint16_t readings;              // Sensor readings in the window (rate check)
};

using MonitoringPublication = dex::MonitoringPublication<Sample>;

struct ConfigData : dex::peripheral::ConfigData
{
};
inline constexpr std::uint32_t MinSamplePeriodMs = 1000;
inline constexpr std::uint32_t MaxSamplePeriodMs = 60000;
inline constexpr std::uint32_t MaxPublishPeriodMs = 3600000;
inline constexpr std::uint32_t SensorRateHz = 250; // MPU-6050 output data rate

struct InfoData : dex::peripheral::InfoData
{
  std::uint8_t type = Type;
};
struct StatusData : dex::peripheral::StatusData
{
  Machine machine = Machine::Unknown;
};
#pragma pack(pop)

static_assert(sizeof(AccelAxis) == 6 && sizeof(GyroAxis) == 6);
static_assert(sizeof(Sample) == 47);
// Publications carry no type tag: hosts tell them apart by size.
static_assert(sizeof(MonitoringPublication) == 51);

// Single source of the configuration rule: firmware and hub both call it.
inline bool valid_config(const ConfigData &config)
{
  const auto &m = config.monitoring;
  return m.enabled <= 1 && m.samplePeriodMs >= MinSamplePeriodMs && m.samplePeriodMs <= MaxSamplePeriodMs &&
         m.publishPeriodMs >= m.samplePeriodMs && m.publishPeriodMs <= MaxPublishPeriodMs;
}

// ---- Metadata (see dex_meta.hpp) ------------------------------------------
constexpr auto dex_describe(const Sample *)
{
  using Self = Sample;
  return meta::fields(DEX_FIELD(machine),
                      DEX_FIELD(accel).label("Accel").doc("Mean (with gravity), RMS and peak of the vibration"),
                      DEX_FIELD(gyro).label("Gyro").doc("Mean, RMS and peak of the rotation rate"),
                      DEX_FIELD(vibration).unit("mg").scale(0.1).doc("RMS of |acceleration| around its mean"),
                      DEX_FIELD(dominantFrequency).label("Dominant frequency").unit("Hz").scale(0.1),
                      DEX_FIELD(dominantAmplitude).label("Dominant amplitude").unit("mg").scale(0.1),
                      DEX_FIELD(temperature).unit("°C").scale(0.01),
                      DEX_FIELD(readings).doc("Sensor readings in the window"));
}

constexpr auto dex_describe(const AccelAxis *)
{
  using Self = AccelAxis;
  return meta::fields(DEX_FIELD(mean).unit("mg").scale(0.1), DEX_FIELD(rms).unit("mg").scale(0.1),
                      DEX_FIELD(peak).unit("mg").scale(0.1));
}

constexpr auto dex_describe(const GyroAxis *)
{
  using Self = GyroAxis;
  return meta::fields(DEX_FIELD(mean).unit("°/s").scale(0.01), DEX_FIELD(rms).unit("°/s").scale(0.01),
                      DEX_FIELD(peak).unit("°/s").scale(0.01));
}

constexpr auto dex_describe(const ConfigData *)
{
  return meta::fields(meta::base<peripheral::ConfigData>(),
                      meta::at("monitoring.samplePeriodMs").range(MinSamplePeriodMs, MaxSamplePeriodMs)
                          .describe("Length of each summarized window"),
                      meta::at("monitoring.publishPeriodMs").range(MinSamplePeriodMs, MaxPublishPeriodMs)
                          .describe("Not shorter than the sample period"));
}

constexpr auto dex_describe(const StatusData *)
{
  using Self = StatusData;
  return meta::fields(meta::base<peripheral::StatusData>(), DEX_FIELD(machine));
}

struct Peripheral
{
  static constexpr std::uint8_t type = Type;
  static constexpr const char *name = "Poliwhirl";
  static constexpr const char *description = "Washer/dryer activity from vibration (MPU-6050)";
  using Status = StatusData;
  using Config = ConfigData;
  using Action = meta::None;
  using Monitoring = MonitoringPublication;
  static bool valid(const Config &config) { return valid_config(config); }
};
} // namespace dex::Poliwhirl
