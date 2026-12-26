#pragma once

// SQLite persistence. Samples use a narrow (signal, ts, value) table so any
// new DEX signal is stored without schema changes; signals are registered on
// first sight. One connection, WAL mode, serialized by a mutex.

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

struct sqlite3;

namespace hub
{
using json = nlohmann::ordered_json;

struct Event
{
  std::int64_t id = 0;
  std::int64_t ts = 0; // Unix ms.
  std::string device;
  int peripheral = -1;
  std::string severity; // info | success | warning | error | notification
  std::string title;
  std::string detail;
  bool acked = false;
  json to_json() const;
};

struct DeviceRow
{
  std::string key;
  std::string host;
  int port = 0;
  std::string name;
  std::string labels = "{}"; // JSON {"<peripheral>": {"<label part>": "<name>"}}: user names for signal rows.
};

struct Sample
{
  std::int64_t signal;
  std::int64_t ts; // Unix ms.
  double value;
};

// Increase of a counter that restarts at 0 when its device restarts. Falling
// below half the previous reading is a restart (all of `value` is new); smaller
// drops are noise around a steady counter (e.g. a slightly negative power).
inline double counter_increase(double previous, double value)
{
  return value < previous * 0.5 ? std::max(value, 0.0) : value - previous;
}

// Running calendar-month increase of one counter signal.
struct MonthCounter
{
  std::int64_t month = 0;  // Unix ms of the month start; 0 = not loaded.
  std::int64_t lastTs = 0; // Last counter sample used; 0 = none yet (the next one is the baseline).
  double last = 0;
  double total = 0;
};

class Storage
{
public:
  explicit Storage(const std::string &path);
  ~Storage();
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;

  std::int64_t signal_id(const std::string &device, int peripheral, int type, const std::string &key);
  void insert(const std::vector<Sample> &samples);
  json history(const std::vector<std::int64_t> &ids, std::int64_t from, std::int64_t to, int points);
  json signals(const std::string &device = {});
  // Month total of `counter` from the samples in [monthStart, before), also
  // written as `total` samples where those are missing (charts from day 1).
  MonthCounter month_counter(std::int64_t counter, std::int64_t total, std::int64_t monthStart, std::int64_t before);

  std::int64_t add_event(Event &event);
  json events(int limit, std::int64_t beforeId, const std::string &severity, const std::string &device, bool unackedOnly);
  int ack(const std::vector<std::int64_t> &ids); // Empty = all.
  json event_counts();

  void save_device(const DeviceRow &device); // Labels are kept: set_labels changes them.
  void set_labels(const std::string &key, const std::string &labels);
  void remove_device(const std::string &key);
  // Moves everything stored under `from` (row, signals, samples, events) to `to`,
  // merging signals both have. The name of `from` is kept if `to` has none.
  void merge_device(const std::string &from, const std::string &to);
  std::vector<DeviceRow> devices();

  void prune(std::int64_t olderThanMs);
  json stats();

private:
  void exec(const char *sql);

  sqlite3 *db_ = nullptr;
  std::mutex mutex_;
  std::map<std::tuple<std::string, int, std::string>, std::int64_t> signalCache_;
};
} // namespace hub
