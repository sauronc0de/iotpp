#pragma once

#include <array>
#include "dex_peripheral.hpp"

// Building blocks shared by the vibration peripherals (Poliwag: dryer,
// Poliwhirl: washer). Each peripheral type keeps its own sample, configuration
// and detection rule; only the units and the summary fields are common.
namespace dex::vibration
{
#pragma pack(push, 1)
// Whether the monitored machine is running, as decided on the device.
enum class Machine : std::uint8_t
{
  Off = 0,
  On = 1,
  Unknown = 0xFF // Not enough data yet (just started, sensor missing).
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

// On/off decision with hysteresis on the averaged vibration level:
// On after `level >= onLevel` for onSeconds, Off after `level < offLevel` for
// offSeconds. The level is a moving RMS with an averageSeconds time constant.
struct Detection
{
  std::uint16_t onLevel;        // 0.1 mg
  std::uint16_t offLevel;       // 0.1 mg, not above onLevel
  std::uint16_t averageSeconds; // Time constant of the level
  std::uint16_t onSeconds;      // Confirmation before On
  std::uint16_t offSeconds;     // Confirmation before Off: longer than the machine's pauses
};
#pragma pack(pop)

static_assert(sizeof(AccelAxis) == 6 && sizeof(GyroAxis) == 6 && sizeof(Detection) == 10);

inline constexpr std::uint32_t MinSamplePeriodMs = 1000;
inline constexpr std::uint32_t MaxSamplePeriodMs = 60000;
inline constexpr std::uint32_t MaxPublishPeriodMs = 3600000;
inline constexpr std::uint32_t SensorRateHz = 250; // MPU-6050 output data rate
inline constexpr std::uint16_t MaxSeconds = 7200;
// Spectrum bands of the samples: 0-10, 10-30, 30-60 and 60-125 Hz. The washer's
// drum and spin stay in the first two; the dryer's motor shows at ~48 and ~100 Hz.
inline constexpr std::size_t BandCount = 4;
inline constexpr const char *BandsDoc = "RMS of |acceleration| in 0-10, 10-30, 30-60 and 60-125 Hz";

inline bool valid_monitoring(const peripheral::ConfigData &config)
{
  const auto &m = config.monitoring;
  return m.enabled <= 1 && m.samplePeriodMs >= MinSamplePeriodMs && m.samplePeriodMs <= MaxSamplePeriodMs &&
         m.publishPeriodMs >= m.samplePeriodMs && m.publishPeriodMs <= MaxPublishPeriodMs;
}

inline bool valid_detection(const Detection &d)
{
  return d.onLevel != 0 && d.offLevel <= d.onLevel && d.averageSeconds >= 1 && d.averageSeconds <= MaxSeconds &&
         d.onSeconds <= MaxSeconds && d.offSeconds <= MaxSeconds;
}

// ---- Metadata (see dex_meta.hpp) ------------------------------------------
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

constexpr auto dex_describe(const Detection *)
{
  using Self = Detection;
  return meta::fields(
      DEX_FIELD(onLevel).label("On level").unit("mg").scale(0.1).range(0.1, 6553.5).doc("Level that turns the machine On"),
      DEX_FIELD(offLevel).label("Off level").unit("mg").scale(0.1).range(0, 6553.5).doc("Level below which it turns Off; not above the On level"),
      DEX_FIELD(averageSeconds).label("Averaging").unit("s").range(1, MaxSeconds).doc("Time constant of the vibration level"),
      DEX_FIELD(onSeconds).label("On after").unit("s").range(0, MaxSeconds).doc("Time above the On level before On"),
      DEX_FIELD(offSeconds).label("Off after").unit("s").range(0, MaxSeconds).doc("Time below the Off level before Off: longer than the pauses of a cycle"));
}
} // namespace dex::vibration
