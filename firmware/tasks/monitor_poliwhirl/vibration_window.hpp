#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include "dex.hpp"
#include "mpu6050.hpp"

// Summary of one window of MPU-6050 readings into a Poliwhirl sample.
namespace poliwhirl
{
inline constexpr double AccelUnitsPerLsb = 10000.0 / mpu6050::AccelLsbPerG; // 0.1 mg
inline constexpr double GyroUnitsPerLsb = 100.0 / mpu6050::GyroLsbPerDps;   // 0.01 °/s

template <typename Integer>
Integer saturate(double value)
{
  if(!std::isfinite(value))
    return 0;
  value = std::round(value);
  return static_cast<Integer>(std::clamp<double>(value, std::numeric_limits<Integer>::lowest(),
                                                 std::numeric_limits<Integer>::max()));
}

// Mean, standard deviation and range of one signal. Sums are taken around the
// first value so that a large offset (gravity) does not swamp a small vibration.
class Channel
{
public:
  void add(double x)
  {
    if(count_ == 0)
      offset_ = min_ = max_ = x;
    const double d = x - offset_;
    sum_ += d;
    squares_ += d * d;
    min_ = std::min(min_, x);
    max_ = std::max(max_, x);
    ++count_;
  }
  double mean() const { return count_ ? offset_ + sum_ / count_ : 0; }
  double deviation() const
  {
    if(count_ == 0)
      return 0;
    const double m = sum_ / count_;
    return std::sqrt(std::max(0.0, squares_ / count_ - m * m));
  }
  double half_range() const { return count_ ? (max_ - min_) / 2 : 0; }

private:
  std::uint32_t count_ = 0;
  double offset_ = 0, sum_ = 0, squares_ = 0, min_ = 0, max_ = 0;
};

class Window
{
public:
  // The dominant frequency uses the first SpectrumSize magnitudes of the window
  // (about 1 s at 250 Hz: 1 Hz resolution, up to 125 Hz).
  static constexpr std::size_t SpectrumSize = 256;
  static constexpr double GravityTolerance = 0.3; // g
  static constexpr double MaxGyroBiasDps = 40;

  void reset() { *this = Window{}; }

  void add(const mpu6050::Reading &r)
  {
    for(int axis = 0; axis < 3; ++axis)
    {
      accel_[axis].add(r.accel[axis]);
      gyro_[axis].add(r.gyro[axis]);
    }
    const double magnitude = std::sqrt(double(r.accel[0]) * r.accel[0] + double(r.accel[1]) * r.accel[1] +
                                       double(r.accel[2]) * r.accel[2]);
    magnitude_.add(magnitude);
    if(spectrumCount_ < SpectrumSize)
      spectrum_[spectrumCount_++] = static_cast<float>(magnitude);
    ++count_;
  }

  std::uint32_t count() const { return count_; }

  // Whether the readings look like accel + gyro of a sensor at rest on average:
  // gravity in the accelerometer, only a small bias in the gyroscope. A FIFO
  // read that lost bytes shifts every later reading, so that gyro data lands in
  // the accel fields (about 0 g) or accel data in the gyro ones (large means).
  bool plausible() const
  {
    if(count_ == 0)
      return true;
    double gravity = 0;
    for(int axis = 0; axis < 3; ++axis)
    {
      gravity += accel_[axis].mean() * accel_[axis].mean();
      if(std::abs(gyro_[axis].mean()) > MaxGyroBiasDps * mpu6050::GyroLsbPerDps)
        return false;
    }
    gravity = std::sqrt(gravity) / mpu6050::AccelLsbPerG;
    return gravity > 1 - GravityTolerance && gravity < 1 + GravityTolerance;
  }

  dex::Poliwhirl::Sample summarize(double sampleRateHz, double temperatureC) const
  {
    dex::Poliwhirl::Sample s{};
    s.machine = dex::Poliwhirl::Machine::Unknown;
    for(int axis = 0; axis < 3; ++axis)
    {
      s.accel[axis] = {saturate<std::int16_t>(accel_[axis].mean() * AccelUnitsPerLsb),
                       saturate<std::uint16_t>(accel_[axis].deviation() * AccelUnitsPerLsb),
                       saturate<std::uint16_t>(accel_[axis].half_range() * AccelUnitsPerLsb)};
      s.gyro[axis] = {saturate<std::int16_t>(gyro_[axis].mean() * GyroUnitsPerLsb),
                      saturate<std::uint16_t>(gyro_[axis].deviation() * GyroUnitsPerLsb),
                      saturate<std::uint16_t>(gyro_[axis].half_range() * GyroUnitsPerLsb)};
    }
    s.vibration = saturate<std::uint16_t>(magnitude_.deviation() * AccelUnitsPerLsb);
    double frequency = 0, amplitude = 0;
    dominant(sampleRateHz, frequency, amplitude);
    s.dominantFrequency = saturate<std::uint16_t>(frequency * 10);
    s.dominantAmplitude = saturate<std::uint16_t>(amplitude * AccelUnitsPerLsb);
    s.temperature = saturate<std::int16_t>(temperatureC * 100);
    s.readings = saturate<std::uint16_t>(count_);
    return s;
  }

private:
  // Strongest non-DC component of the magnitude (Hann-windowed DFT), O(N²) on
  // 256 points. Single precision only: the ESP32 FPU has no double, and a slow
  // window close would let the sensor FIFO overflow.
  void dominant(double sampleRateHz, double &frequency, double &amplitude) const
  {
    const std::size_t n = spectrumCount_;
    if(n < 16)
      return;
    float mean = 0;
    for(std::size_t i = 0; i < n; ++i)
      mean += spectrum_[i];
    mean /= n;
    float weighted[SpectrumSize];
    float gain = 0;
    for(std::size_t i = 0; i < n; ++i)
    {
      const float w = 0.5f * (1 - std::cos(2 * float(M_PI) * i / (n - 1)));
      weighted[i] = (spectrum_[i] - mean) * w;
      gain += w;
    }
    float best = 0;
    std::size_t bestBin = 0;
    for(std::size_t k = 1; k < n / 2; ++k)
    {
      const float step = 2 * float(M_PI) * k / n, cs = std::cos(step), sn = std::sin(step);
      float c = 1, s = 0, re = 0, im = 0;
      for(std::size_t i = 0; i < n; ++i)
      {
        re += weighted[i] * c;
        im -= weighted[i] * s;
        const float next = c * cs - s * sn;
        s = s * cs + c * sn;
        c = next;
      }
      const float power = re * re + im * im;
      if(power > best)
        best = power, bestBin = k;
    }
    if(bestBin == 0)
      return;
    frequency = bestBin * sampleRateHz / n;
    amplitude = 2 * std::sqrt(best) / gain; // Peak amplitude of that sinusoid.
  }

  Channel accel_[3], gyro_[3], magnitude_;
  float spectrum_[SpectrumSize]{};
  std::size_t spectrumCount_ = 0;
  std::uint32_t count_ = 0;
};
} // namespace poliwhirl
