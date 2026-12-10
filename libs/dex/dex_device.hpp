#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <array>

#include "dex_peripheral.hpp"

namespace dex::device
{
#pragma pack(push, 1)

// Factory WiFi station MAC: the device identity, stable across IP changes.
using Mac = std::array<std::uint8_t, 6>;

// Info DATA: InfoHeader, then `peripheralCount` entries. An entry is a
// peripheral::InfoData, followed by the peripheral type byte in typed entries.
struct InfoHeader
{
  Version firmwareVersion;
  Mac mac;
  std::uint8_t peripheralCount;
};
static_assert(sizeof(InfoHeader) == 10);
inline constexpr std::size_t TypedInfoEntrySize = sizeof(peripheral::InfoData) + 1;

template <size_t peripheralCount>
struct StatusData
{
  State state;
  Error errors;
  Notification notifications;
  std::array<peripheral::StatusData, peripheralCount> peripherals;
};

struct ConfigData
{
};

#pragma pack(pop)

// Where the peripheral entries of an Info payload are, for every layout.
struct InfoLayout
{
  Version firmware{};
  bool hasMac = false; // Firmware before device identity sends no InfoHeader.
  Mac mac{};
  std::size_t offset = 0, count = 0, stride = 0;
  bool typed() const { return stride == TypedInfoEntrySize; }
};

// Returns false when the size matches no layout. Legacy payloads are a Version
// followed by entries (a lone Version plus one padding byte when there are none):
// 3 + 6n or 3 + 5n bytes, never 10 + 6n.
inline bool info_layout(const std::uint8_t *data, std::size_t size, InfoLayout &out)
{
  out = {};
  if(size >= sizeof(InfoHeader))
  {
    InfoHeader header;
    std::memcpy(&header, data, sizeof(header));
    for(const auto stride : {TypedInfoEntrySize, sizeof(peripheral::InfoData)})
      if(size - sizeof(header) == header.peripheralCount * stride)
      {
        out = {header.firmwareVersion, true, header.mac, sizeof(header), header.peripheralCount, stride};
        return true;
      }
  }
  if(size < sizeof(Version))
    return false;
  std::memcpy(&out.firmware, data, sizeof(Version));
  out.offset = sizeof(Version);
  if(size == sizeof(Version) + 1)
    return true;
  for(const auto stride : {TypedInfoEntrySize, sizeof(peripheral::InfoData)})
    if((size - sizeof(Version)) % stride == 0)
    {
      out.count = (size - sizeof(Version)) / stride;
      out.stride = stride;
      return true;
    }
  return false;
}
} // namespace dex::device
