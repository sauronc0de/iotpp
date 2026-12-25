#pragma once

#include <array>
#include "dex_peripheral.hpp"

namespace dex::Pikachu
{
inline constexpr std::uint8_t Type = 25;
inline constexpr std::size_t BasicChannelCount = 3;

// Current transformer of a channel: a YHDC SCT-013 voltage-output clamp by its
// rated current. The values are the rbAmp's SCT-013 model codes. In the
// configuration, Module keeps whatever the rbAmp already has stored; in the
// status, Other is a sensor outside the SCT-013 class (or not read yet).
enum class CtModel : std::uint8_t
{
  Module = 0,
  A5 = 1,
  A10 = 2,
  A30 = 3,
  A50 = 4,
  A100 = 5,
  A20 = 6,
  A60 = 7,
  Other = 0xFF
};
inline constexpr bool settable_ct_model(CtModel model)
{
  return model >= CtModel::Module && model <= CtModel::A60;
}

#pragma pack(push, 1)
struct BasicChannelSample
{
  std::uint16_t current;     // 0.01 A per unit
  std::uint16_t peakCurrent; // 0.01 A per unit
  std::int16_t power;        // 1 W per unit, signed
  std::int16_t powerFactor;  // 0.001 per unit
  double energy;             // Wh accumulated during this ESP32 session, signed
};

struct BasicSample
{
  std::uint16_t frequency;   // 0.01 Hz per unit
  std::uint16_t voltage;     // 0.1 V per unit, shared by all three channels
  std::uint16_t peakVoltage; // 0.1 V per unit
  std::array<BasicChannelSample, BasicChannelCount> channels;
};

using MonitoringPublication = dex::MonitoringPublication<BasicSample>;

struct ConfigData : dex::peripheral::ConfigData
{
  std::array<CtModel, BasicChannelCount> ctModels{}; // Module: keep the rbAmp's stored model
};
inline constexpr std::uint32_t MinSamplePeriodMs = 1000;
inline constexpr std::uint32_t MaxSamplePeriodMs = 60000;
inline constexpr std::uint32_t MaxPublishPeriodMs = 3600000;
struct InfoData : dex::peripheral::InfoData
{
  std::uint8_t type = Type;
};
struct StatusData : dex::peripheral::StatusData
{
  std::array<CtModel, BasicChannelCount> ctModels{CtModel::Other, CtModel::Other, CtModel::Other}; // Stored in the rbAmp
};
#pragma pack(pop)

static_assert(sizeof(BasicChannelSample) == 16);
static_assert(sizeof(BasicSample) == 54);
static_assert(sizeof(MonitoringPublication) == 58);
static_assert(sizeof(ConfigData) == sizeof(dex::peripheral::ConfigData) + BasicChannelCount);

// Single source of the configuration rule: firmware and hub both call it.
inline bool valid_config(const ConfigData &config)
{
  const auto &m = config.monitoring;
  for(const auto model : config.ctModels)
    if(!settable_ct_model(model))
      return false;
  return m.enabled <= 1 && m.samplePeriodMs >= MinSamplePeriodMs && m.samplePeriodMs <= MaxSamplePeriodMs &&
         m.publishPeriodMs >= m.samplePeriodMs && m.publishPeriodMs <= MaxPublishPeriodMs;
}

// ---- Metadata (see dex_meta.hpp) ------------------------------------------
constexpr auto dex_describe(const BasicChannelSample *)
{
  using Self = BasicChannelSample;
  return meta::fields(DEX_FIELD(current).unit("A").scale(0.01).primary(),
                      DEX_FIELD(peakCurrent).unit("A").scale(0.01),
                      DEX_FIELD(power).unit("W").primary(),
                      DEX_FIELD(powerFactor).scale(0.001),
                      DEX_FIELD(energy).unit("Wh").monthly().doc("Accumulated during this ESP32 session"));
}

constexpr auto dex_describe(const BasicSample *)
{
  using Self = BasicSample;
  return meta::fields(DEX_FIELD(frequency).unit("Hz").scale(0.01),
                      DEX_FIELD(voltage).unit("V").scale(0.1),
                      DEX_FIELD(peakVoltage).unit("V").scale(0.1),
                      DEX_FIELD(channels).label("Channel").total());
}

constexpr auto dex_describe(const ConfigData *)
{
  using Self = ConfigData;
  return meta::fields(meta::base<peripheral::ConfigData>(),
                      meta::at("monitoring.samplePeriodMs").range(MinSamplePeriodMs, MaxSamplePeriodMs),
                      meta::at("monitoring.publishPeriodMs").range(MinSamplePeriodMs, MaxPublishPeriodMs)
                          .describe("Not shorter than the sample period"),
                      DEX_FIELD(ctModels).label("CT model")
                          .doc("SCT-013 clamp of each channel by its rated current; Module keeps the rbAmp's stored model"));
}

constexpr auto dex_describe(const StatusData *)
{
  using Self = StatusData;
  return meta::fields(meta::base<peripheral::StatusData>(),
                      DEX_FIELD(ctModels).label("CT model").doc("SCT-013 model stored in the rbAmp for each channel"));
}

// Peripheral traits: everything a host needs to drive this peripheral.
struct Peripheral
{
  static constexpr std::uint8_t type = Type;
  static constexpr const char *name = "Pikachu";
  static constexpr const char *description = "Three-channel power meter (RBAMP)";
  using Status = StatusData;
  using Config = ConfigData;
  using Action = meta::None;
  using Monitoring = MonitoringPublication;
  static bool valid(const Config &config) { return valid_config(config); }
};
} // namespace dex::Pikachu
