#include "registry.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstddef>
#include <set>
#include <stdexcept>

namespace hub
{
namespace reflect
{
std::string humanize(std::string_view name)
{
  std::string out;
  for(std::size_t i = 0; i < name.size(); ++i)
  {
    const char c = name[i];
    const bool upper = std::isupper(static_cast<unsigned char>(c));
    if(i == 0)
      out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    else if(upper && !std::isupper(static_cast<unsigned char>(name[i - 1])))
      out += ' ', out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    else
      out += c;
  }
  return out;
}

json signal_json(const Signal &signal)
{
  json out = {{"key", signal.key}, {"label", signal.label}, {"kind", signal.kind}};
  if(!signal.unit.empty())
    out["unit"] = signal.unit;
  if(!signal.enumName.empty())
    out["enum"] = signal.enumName;
  if(signal.primary)
    out["primary"] = true;
  return out;
}
} // namespace reflect

namespace
{
// Monthly totals of `.monthly()` counters, then per-key sums of the primary
// values inside `.total()` arrays (monthly totals included).
void derive_signals(PeripheralType &t)
{
  using Kind = PeripheralType::Derived::Kind;
  const auto suffixed = [](const std::string &text, const char *suffix) { return text.empty() ? text : text + suffix; };
  for(std::size_t i = 0; i < t.signals.size(); ++i)
    if(const auto &s = t.signals[i]; s.monthly)
      t.derived.push_back({Kind::Month, {i},
                           {s.key + "Month", s.label + " this month", s.unit, "number", "", true, false,
                            suffixed(s.total, "Month"), suffixed(s.totalLabel, " this month")}});
  std::vector<std::pair<const reflect::Signal *, std::size_t>> all;
  for(std::size_t i = 0; i < t.signals.size(); ++i)
    all.push_back({&t.signals[i], i});
  for(std::size_t i = 0; i < t.derived.size(); ++i)
    all.push_back({&t.derived[i].signal, t.signals.size() + i});
  std::vector<PeripheralType::Derived> sums;
  for(const auto &[s, index] : all)
  {
    if(s->total.empty() || !s->primary || s->kind != "number")
      continue;
    auto it = std::find_if(sums.begin(), sums.end(), [&](const auto &d) { return d.signal.key == s->total; });
    if(it == sums.end())
      it = sums.insert(sums.end(), {Kind::Sum, {}, {s->total, s->totalLabel, s->unit, "number", "", true, false, "", ""}});
    it->sources.push_back(index);
  }
  t.derived.insert(t.derived.end(), sums.begin(), sums.end());
}

template <typename T>
constexpr bool present = !std::is_same_v<T, dex::meta::None>;

template <typename P>
constexpr const char *signal_root()
{
  if constexpr(requires { P::signal; })
    return P::signal;
  else
    return "value";
}

template <typename T>
T decode_exact(dex::Bytes data)
{
  if(data.size != sizeof(T))
    throw reflect::Error("payload is " + std::to_string(data.size) + " bytes, expected " +
                         std::to_string(sizeof(T)) + " (" + std::string(reflect::type_name<T>()) + ")");
  T value;
  std::memcpy(&value, data.data, sizeof(T));
  return value;
}

template <typename T>
Buffer bytes_of(const T &value)
{
  const auto *p = reinterpret_cast<const std::uint8_t *>(&value);
  return Buffer(p, p + sizeof(T));
}

template <typename T>
auto decoder()
{
  return [](dex::Bytes data) { return reflect::to_json(decode_exact<T>(data)); };
}

template <typename T>
auto encoder()
{
  return [](const json &j) { return bytes_of(reflect::parse<T>(j)); };
}

struct Built
{
  std::vector<PeripheralType> types;
  json types_schema = json::array();
};

template <typename P>
void add_type(Built &built, json &enums)
{
  using S = typename P::Status;
  using C = typename P::Config;
  using A = typename P::Action;
  using M = typename P::Monitoring;

  PeripheralType t;
  t.type = P::type;
  t.name = P::name;
  t.description = P::description;
  json entry = {{"type", P::type}, {"name", P::name}, {"description", P::description}};

  if constexpr(present<S>)
  {
    static_assert(std::is_base_of_v<dex::StatusData, S>, "Peripheral Status must derive from dex::StatusData");
    t.hasStatus = true;
    t.decodeStatus = decoder<S>();
    entry["status"] = reflect::schema_of<S>(enums);
  }
  if constexpr(present<C>)
  {
    t.hasConfig = true;
    t.decodeConfig = decoder<C>();
    t.encodeConfig = [](const json &current, const json &changes) {
      const auto config = reflect::patch<C>(current, changes);
      if constexpr(requires { P::valid(config); })
        if(!P::valid(config))
          throw reflect::Error(std::string(P::name) + " configuration rejected by its DEX validation rule");
      return bytes_of(config);
    };
    entry["config"] = reflect::schema_of<C>(enums);
  }
  if constexpr(present<A>)
  {
    t.hasAction = true;
    t.encodeAction = encoder<A>();
    entry["action"] = reflect::schema_of<A>(enums);
    entry["actionDefault"] = reflect::to_json(A{});
  }
  if constexpr(present<M>)
  {
    using X = decltype(M::data);
    t.hasMonitoring = true;
    t.monitoringSize = sizeof(M);
    t.decodeMonitoring = decoder<M>();
    constexpr bool compound = std::is_class_v<X> && !reflect::is_std_array<X>::value;
    const std::string root = compound ? "" : signal_root<P>();
    reflect::collect_signals<X>(t.signals, enums, root, compound ? "" : reflect::humanize(root), {});
    t.sample = [](dex::Bytes data, std::uint32_t &timestamp, std::vector<double> &values) {
      if(data.size != sizeof(M))
        return false;
      std::memcpy(&timestamp, data.data + offsetof(M, timestamp), sizeof(timestamp));
      reflect::collect_values<X>(data.data + offsetof(M, data), {}, values);
      return true;
    };
    derive_signals(t);
    json signals = json::array();
    for(const auto &signal : t.signals)
      signals.push_back(reflect::signal_json(signal));
    for(const auto &derived : t.derived)
      signals.push_back(reflect::signal_json(derived.signal));
    entry["signals"] = std::move(signals);
    entry["monitoring"] = reflect::schema_of<M>(enums);
  }
  entry["features"] = {{"status", t.hasStatus}, {"config", t.hasConfig}, {"action", t.hasAction},
                       {"monitoring", t.hasMonitoring}};
  built.types.push_back(std::move(t));
  built.types_schema.push_back(std::move(entry));
}

template <typename... P>
void add_all(Built &built, json &enums, dex::meta::List<P...>)
{
  (add_type<P>(built, enums), ...);
}

struct Registry
{
  Built built;
  json schema;

  Registry()
  {
    json enums = json::object();
    add_all(built, enums, dex::Peripherals{});
    std::set<std::uint8_t> seen;
    for(const auto &t : built.types)
      if(!seen.insert(t.type).second)
        throw std::logic_error("Duplicate DEX peripheral type " + std::to_string(t.type));

    json commands = json::array();
    for(const auto command : magic_enum::enum_values<dex::CommandId>())
    {
      const char *payload = command == dex::CommandId::Config || command == dex::CommandId::PeripheralConfig ? "config"
                            : command == dex::CommandId::PeripheralAction                                    ? "action"
                                                                                                             : "none";
      commands.push_back({{"name", magic_enum::enum_name(command)},
                          {"value", static_cast<int>(command)},
                          {"peripheral", is_peripheral_command(command)},
                          {"payload", payload}});
    }
    schema = {
        {"protocol", "DEX"},
        {"maxDatagram", dex::MaxDatagramSize},
        {"commands", std::move(commands)},
        {"device",
         {{"status", reflect::schema_of<dex::StatusData>(enums)},
          {"config", reflect::schema_of<dex::device::ConfigData>(enums)},
          {"peripheralInfo", reflect::schema_of<dex::peripheral::InfoData>(enums)}}},
        {"peripheralStatus", reflect::schema_of<dex::peripheral::StatusData>(enums)},
        {"capabilities", reflect::enum_schema<dex::peripheral::PeripheralCapability>(enums)},
        {"results", reflect::enum_schema<dex::Error>(enums)},
        {"types", built.types_schema},
    };
    schema["enums"] = std::move(enums);
  }
};

const Registry &registry()
{
  static const Registry instance;
  return instance;
}
} // namespace

bool is_peripheral_command(dex::CommandId command)
{
  return magic_enum::enum_name(command).starts_with("Peripheral");
}

const std::vector<PeripheralType> &peripheral_types() { return registry().built.types; }

const PeripheralType *find_type(std::uint8_t type)
{
  for(const auto &t : peripheral_types())
    if(t.type == type)
      return &t;
  return nullptr;
}

const json &schema() { return registry().schema; }

DeviceInfo decode_device_info(dex::Bytes data)
{
  dex::device::InfoLayout layout;
  if(!dex::device::info_layout(data.data, data.size, layout))
    throw reflect::Error("Invalid Info payload size " + std::to_string(data.size));
  DeviceInfo info;
  info.firmware = layout.firmware;
  if(layout.hasMac)
    info.mac = layout.mac;
  for(std::size_t i = 0; i < layout.count; ++i)
  {
    const auto *entry = data.data + layout.offset + i * layout.stride;
    const auto p = decode_exact<dex::peripheral::InfoData>({entry, sizeof(dex::peripheral::InfoData)});
    DeviceInfo::Entry e{p.id, std::nullopt, p.version, p.capabilities};
    if(layout.typed())
      e.type = entry[sizeof(dex::peripheral::InfoData)];
    info.peripherals.push_back(e);
  }
  return info;
}

std::string mac_key(const dex::device::Mac &mac)
{
  char text[13];
  std::snprintf(text, sizeof(text), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return text;
}

std::string mac_text(const dex::device::Mac &mac)
{
  char text[18];
  std::snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  return text;
}

bool is_mac_key(const std::string &key)
{
  return key.size() == 12 && std::all_of(key.begin(), key.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

json device_info_json(const DeviceInfo &info)
{
  json peripherals = json::array();
  for(const auto &p : info.peripherals)
  {
    json entry = {{"id", p.id},
                  {"version", reflect::to_json(p.version)},
                  {"capabilities", reflect::enum_to_json(p.capabilities)}};
    entry["type"] = p.type ? json(*p.type) : json();
    peripherals.push_back(std::move(entry));
  }
  json out = {{"firmware", reflect::to_json(info.firmware)}, {"peripherals", std::move(peripherals)}};
  out["mac"] = info.mac ? json(mac_text(*info.mac)) : json();
  return out;
}

json decode_device_status(dex::Bytes data, dex::StatusData &summary)
{
  constexpr auto head = sizeof(dex::StatusData), each = sizeof(dex::peripheral::StatusData);
  if(data.size < head || (data.size - head) % each != 0)
    throw reflect::Error("Invalid Status payload size " + std::to_string(data.size));
  summary = decode_exact<dex::StatusData>({data.data, head});
  json out = reflect::to_json(summary);
  json peripherals = json::array();
  for(std::size_t offset = head; offset < data.size; offset += each)
    peripherals.push_back(reflect::to_json(decode_exact<dex::peripheral::StatusData>({data.data + offset, each})));
  out["peripherals"] = std::move(peripherals);
  return out;
}

json decode_generic_status(dex::Bytes data)
{
  if(data.size < sizeof(dex::StatusData))
    throw reflect::Error("Status payload too short");
  return reflect::to_json(decode_exact<dex::StatusData>({data.data, sizeof(dex::StatusData)}));
}
} // namespace hub
