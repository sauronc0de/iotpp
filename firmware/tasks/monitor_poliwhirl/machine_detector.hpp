#pragma once

#include <algorithm>
#include <cmath>
#include "dex_vibration.hpp"

// Machine on/off from a per-window vibration power (mg²): a moving mean of the
// power (time constant averageSeconds) gives the level, its RMS; hysteresis on
// the level and on time keeps short pauses and bumps from flipping the state.
namespace laundry
{
class Detector
{
public:
  using Machine = dex::vibration::Machine;

  // `power` may be negative after discounting another machine's share: it is
  // averaged as is, so that noise around zero cancels out.
  void update(double seconds, double power, const dex::vibration::Detection &config)
  {
    const double tau = config.averageSeconds;
    if(!started_)
    {
      started_ = true;
      firstSeconds_ = lastSeconds_ = seconds;
      mean_ = power;
    }
    else
    {
      const double dt = std::max(0.0, seconds - lastSeconds_);
      mean_ += (power - mean_) * std::min(1.0, dt / tau);
      lastSeconds_ = seconds;
    }
    level_ = std::sqrt(std::max(0.0, mean_));
    const double on = config.onLevel / 10.0, off = config.offLevel / 10.0;
    if(state_ == Machine::Unknown)
    {
      // Decide once the average has seen a full time constant: Off at once,
      // On only after onSeconds above, as from Off (a start in the middle of a
      // short burst, such as a dryer's anti-crease turn, stays Off).
      if(seconds - firstSeconds_ < tau)
        return;
      if(level_ < on)
        state_ = Machine::Off;
      else if(!above_)
        above_ = true;
      else if(seconds - since_ >= config.onSeconds)
        state_ = Machine::On;
      else
        return;
      since_ = seconds;
      return;
    }
    // since_: when the level first crossed towards the other state.
    const bool towardsOther = state_ == Machine::Off ? level_ >= on : level_ < off;
    if(!towardsOther)
    {
      since_ = seconds;
      return;
    }
    const double needed = state_ == Machine::Off ? config.onSeconds : config.offSeconds;
    if(seconds - since_ >= needed)
    {
      state_ = state_ == Machine::Off ? Machine::On : Machine::Off;
      since_ = seconds;
    }
  }

  // After a sensor outage the history no longer describes the machine.
  void reset() { *this = Detector{}; }

  Machine state() const { return state_; }
  double level() const { return level_; } // mg

private:
  bool started_ = false, above_ = false;
  double firstSeconds_ = 0, lastSeconds_ = 0, since_ = 0, mean_ = 0, level_ = 0;
  Machine state_ = Machine::Unknown;
};
} // namespace laundry
