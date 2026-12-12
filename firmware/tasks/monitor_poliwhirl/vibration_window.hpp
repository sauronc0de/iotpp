#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include "dex_vibration.hpp"
#include "mpu6050.hpp"

// Summary of one window of MPU-6050 readings into a Poliwag/Poliwhirl sample.
namespace laundry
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
  // Lower edge of each spectrum band (Hz), see dex::vibration::BandCount.
  static constexpr std::size_t BandCount = dex::vibration::BandCount;
  static constexpr float BandEdgesHz[BandCount] = {0, 10, 30, 60};
  static constexpr double GravityTolerance = 0.3; // g
  static constexpr double MaxGyroBiasDps = 20;
  // A cabinet does not turn this fast: a reading this large is accel data in a gyro field.
  static constexpr double MaxGyroDps = 100;
  // How far the mean acceleration may move from where the sensor usually sees gravity.
  static constexpr double MaxGravityShiftMg = 100;
  // A single reading this far from gravity is not vibration (these machines stay
  // well under 100 mg) but a corrupt reading: it is left out of the window.
  static constexpr double MaxReadingShiftMg = 500;
  // More readings left out than this share of the window: they are out of step.
  static constexpr double MaxOutlierShare = 0.1;

  void reset() { *this = Window{}; }

  // Where gravity usually is for this mounting (LSB), to leave out corrupt readings.
  void set_reference(const std::array<double, 3> &gravity)
  {
    reference_ = gravity;
    hasReference_ = true;
  }

  void add(const mpu6050::Reading &r)
  {
    for(int axis = 0; axis < 3; ++axis)
      maxGyro_ = std::max(maxGyro_, std::abs(int(r.gyro[axis])));
    const double magnitude = std::sqrt(double(r.accel[0]) * r.accel[0] + double(r.accel[1]) * r.accel[1] +
                                       double(r.accel[2]) * r.accel[2]);
    double shift = 0;
    if(hasReference_)
      for(int axis = 0; axis < 3; ++axis)
        shift += (r.accel[axis] - reference_[axis]) * (r.accel[axis] - reference_[axis]);
    else
      shift = (magnitude - mpu6050::AccelLsbPerG) * (magnitude - mpu6050::AccelLsbPerG);
    if(std::sqrt(shift) * 1000.0 / mpu6050::AccelLsbPerG > MaxReadingShiftMg)
    {
      ++outliers_;
      return;
    }
    for(int axis = 0; axis < 3; ++axis)
    {
      accel_[axis].add(r.accel[axis]);
      gyro_[axis].add(r.gyro[axis]);
    }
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
  // A shift for part of a window, or one that swaps accel axes, can still look
  // like gravity: so also no single fast gyro reading and, given the usual mean
  // acceleration of this mounting (`reference`, LSB), a mean close to it.
  bool plausible(const std::array<double, 3> *reference = nullptr) const
  {
    if(outliers_ > MaxOutlierShare * (count_ + outliers_))
      return false;
    if(count_ == 0)
      return true;
    if(maxGyro_ > MaxGyroDps * mpu6050::GyroLsbPerDps)
      return false;
    if(reference != nullptr)
    {
      double shift = 0;
      for(int axis = 0; axis < 3; ++axis)
        shift += (accel_[axis].mean() - (*reference)[axis]) * (accel_[axis].mean() - (*reference)[axis]);
      if(std::sqrt(shift) * 1000.0 / mpu6050::AccelLsbPerG > MaxGravityShiftMg)
        return false;
    }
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

  double accel_mean(int axis) const { return accel_[axis].mean(); } // LSB

  // RMS of |acceleration| around its mean, in mg.
  double vibration_mg() const { return magnitude_.deviation() * 1000.0 / mpu6050::AccelLsbPerG; }

  // Frequency content of |acceleration| over the first SpectrumSize readings:
  // the strongest non-DC component and the RMS within each band (mg).
  struct Spectrum
  {
    double frequency = 0, amplitude = 0; // Hz, mg (peak amplitude of that sinusoid)
    std::array<double, BandCount> bands{};
  };

  // Fills the summary fields shared by the Poliwag and Poliwhirl samples.
  template <typename Sample>
  void summarize(Sample &s, const Spectrum &spectrum, double temperatureC) const
  {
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
    s.dominantFrequency = saturate<std::uint16_t>(spectrum.frequency * 10);
    s.dominantAmplitude = saturate<std::uint16_t>(spectrum.amplitude * 10);
    for(std::size_t band = 0; band < BandCount; ++band)
      s.bands[band] = saturate<std::uint16_t>(spectrum.bands[band] * 10);
    s.temperature = saturate<std::int16_t>(temperatureC * 100);
    s.readings = saturate<std::uint16_t>(count_);
  }

  // Hann-windowed DFT, O(N²) on 256 points. Single precision only: the ESP32
  // FPU has no double, and a slow window close would let the sensor FIFO overflow.
  Spectrum analyze(double sampleRateHz) const
  {
    Spectrum result;
    const std::size_t n = spectrumCount_;
    if(n < 16)
      return result;
    float mean = 0;
    for(std::size_t i = 0; i < n; ++i)
      mean += spectrum_[i];
    mean /= n;
    float weighted[SpectrumSize];
    float gain = 0, energy = 0;
    for(std::size_t i = 0; i < n; ++i)
    {
      const float w = 0.5f * (1 - std::cos(2 * float(M_PI) * i / (n - 1)));
      weighted[i] = (spectrum_[i] - mean) * w;
      gain += w;
      energy += w * w;
    }
    float best = 0;
    std::size_t bestBin = 0;
    float bandPower[BandCount]{};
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
      const float frequency = k * float(sampleRateHz) / n;
      std::size_t band = 0;
      while(band + 1 < BandCount && frequency >= BandEdgesHz[band + 1])
        ++band;
      bandPower[band] += power;
    }
    constexpr double Mg = 1000.0 / mpu6050::AccelLsbPerG;
    if(bestBin != 0)
    {
      result.frequency = bestBin * sampleRateHz / n;
      result.amplitude = 2 * std::sqrt(best) / gain * Mg;
    }
    // Parseval: the variance of a stationary signal is 2·Σ|X_k|² / (N·Σw²)
    // over the positive frequencies.
    for(std::size_t band = 0; band < BandCount; ++band)
      result.bands[band] = std::sqrt(2 * bandPower[band] / (n * energy)) * Mg;
    return result;
  }

private:
  Channel accel_[3], gyro_[3], magnitude_;
  float spectrum_[SpectrumSize]{};
  std::size_t spectrumCount_ = 0;
  std::uint32_t count_ = 0;
  int maxGyro_ = 0; // LSB, largest |gyro| of any axis and reading
  std::uint32_t outliers_ = 0; // Readings left out, see MaxReadingShiftMg
  std::array<double, 3> reference_{};
  bool hasReference_ = false;
};
} // namespace laundry
