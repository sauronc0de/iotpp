#pragma once

#include <array>
#include "dex_vibration.hpp"

// Poliwag: dryer running or not, from the vibration of an MPU-6050 on the
// dryer. The dryer shakes it mostly at 60–125 Hz (band 3), which a washer spin
// below (10–30 Hz, though it sways the stack more than the dryer does) does not
// reach: the dryer level is that band, averaged. Each window (the monitoring
// sample period, 1 s by default) is summarized on the device.
namespace dex::Poliwag
{
inline constexpr std::uint8_t Type = 60;
using Machine = vibration::Machine;
using vibration::AccelAxis;
using vibration::GyroAxis;

#pragma pack(push, 1)
struct Sample
{
  Machine machine;
  std::array<AccelAxis, 3> accel;  // X, Y, Z
  std::array<GyroAxis, 3> gyro;    // X, Y, Z
  std::uint16_t vibration;         // 0.1 mg: RMS of |acceleration| around its mean
  std::uint16_t dominantFrequency; // 0.1 Hz: strongest component of |acceleration|
  std::uint16_t dominantAmplitude; // 0.1 mg: amplitude of that component
  std::array<std::uint16_t, vibration::BandCount> bands; // 0.1 mg: RMS of |acceleration| per band
  std::int16_t temperature;        // 0.01 °C, MPU-6050 die temperature
  std::uint16_t readings;          // Sensor readings in the window (rate check)
  std::uint16_t level;             // 0.1 mg: averaged level the decision is based on
};

using MonitoringPublication = dex::MonitoringPublication<Sample>;

struct ConfigData : dex::peripheral::ConfigData
{
  vibration::Detection detection{80, 50, 5, 60, 120};
};
using vibration::MaxPublishPeriodMs;
using vibration::MaxSamplePeriodMs;
using vibration::MinSamplePeriodMs;
using vibration::SensorRateHz;

struct InfoData : dex::peripheral::InfoData
{
  std::uint8_t type = Type;
};
struct StatusData : dex::peripheral::StatusData
{
  Machine machine = Machine::Unknown;
};
#pragma pack(pop)

static_assert(sizeof(Sample) == 57);
// Publications carry no type tag: hosts tell them apart by size.
static_assert(sizeof(MonitoringPublication) == 61);

// Single source of the configuration rule: firmware and hub both call it.
inline bool valid_config(const ConfigData &config)
{
  return vibration::valid_monitoring(config) && vibration::valid_detection(config.detection);
}

// ---- Metadata (see dex_meta.hpp) ------------------------------------------
constexpr auto dex_describe(const Sample *)
{
  using Self = Sample;
  return meta::fields(DEX_FIELD(machine).doc("Dryer running, decided on the device"),
                      DEX_FIELD(accel).label("Accel").doc("Mean (with gravity), RMS and peak of the vibration"),
                      DEX_FIELD(gyro).label("Gyro").doc("Mean, RMS and peak of the rotation rate"),
                      DEX_FIELD(vibration).unit("mg").scale(0.1).doc("RMS of |acceleration| around its mean"),
                      DEX_FIELD(dominantFrequency).label("Dominant frequency").unit("Hz").scale(0.1),
                      DEX_FIELD(dominantAmplitude).label("Dominant amplitude").unit("mg").scale(0.1),
                      DEX_FIELD(bands).label("Band").unit("mg").scale(0.1).doc(vibration::BandsDoc),
                      DEX_FIELD(temperature).unit("°C").scale(0.01),
                      DEX_FIELD(readings).doc("Sensor readings in the window"),
                      DEX_FIELD(level).label("Dryer level").unit("mg").scale(0.1).doc("Averaged 60–125 Hz vibration"));
}

constexpr auto dex_describe(const ConfigData *)
{
  using Self = ConfigData;
  return meta::fields(meta::base<peripheral::ConfigData>(),
                      meta::at("monitoring.samplePeriodMs").range(MinSamplePeriodMs, MaxSamplePeriodMs)
                          .describe("Length of each summarized window"),
                      meta::at("monitoring.publishPeriodMs").range(MinSamplePeriodMs, MaxPublishPeriodMs)
                          .describe("Not shorter than the sample period"),
                      DEX_FIELD(detection));
}

constexpr auto dex_describe(const StatusData *)
{
  using Self = StatusData;
  return meta::fields(meta::base<peripheral::StatusData>(), DEX_FIELD(machine));
}

struct Peripheral
{
  static constexpr std::uint8_t type = Type;
  static constexpr const char *name = "Poliwag";
  static constexpr const char *description = "Dryer running, from vibration (MPU-6050)";
  using Status = StatusData;
  using Config = ConfigData;
  using Action = meta::None;
  using Monitoring = MonitoringPublication;
  static bool valid(const Config &config) { return valid_config(config); }
};
} // namespace dex::Poliwag
