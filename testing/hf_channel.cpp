#include "hf_channel.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <random>

#include "hfc/dsp.hpp"

namespace hfc::testing {

namespace {

using cd = std::complex<double>;

// The smallest n' >= n whose prime factors are 2, 3 and 5 (the FFT's sizes).
std::size_t smoothAtLeast(std::size_t n) {
  for (std::size_t m = std::max<std::size_t>(n, 1);; ++m)
    if (isSmooth235(static_cast<long>(m))) return m;
}

// Forward or inverse transform of `x` (padded with zeros to the plan's size).
std::vector<cd> transform(const std::vector<cd>& x, std::size_t n, bool inverse) {
  const auto plan = sharedFft(static_cast<int>(n), inverse);
  std::vector<cfloat> in(n, cfloat(0, 0)), out(n);
  for (std::size_t i = 0; i < std::min(n, x.size()); ++i) in[i] = cfloat(static_cast<float>(x[i].real()), static_cast<float>(x[i].imag()));
  plan->run(in.data(), out.data());
  std::vector<cd> y(n);
  for (std::size_t i = 0; i < n; ++i) y[i] = cd(out[i].real(), out[i].imag());
  return y;
}

// A path's gain, at `rate` for `n` samples: complex Gaussian, mean power 1,
// with a Gaussian spectrum of standard deviation spreadHz / 2. Made in the
// frequency domain at a low rate (white noise shaped by the spectrum's
// square root), over four times the length needed, so that it does not wrap
// around and its spectrum is finely sampled, then interpolated linearly.
std::vector<cd> fadingGain(std::size_t n, double rate, double spreadHz, std::mt19937& rng) {
  const double sigma = spreadHz / 2;
  const double slowRate = std::max(16.0, 16.0 * spreadHz);
  const double seconds = static_cast<double>(n) / rate;
  const std::size_t m = smoothAtLeast(static_cast<std::size_t>(4 * seconds * slowRate) + 16);
  std::normal_distribution<double> g(0, 1);
  std::vector<cd> spec(m);
  double energy = 0;
  for (std::size_t k = 0; k < m; ++k) {
    const double f = (k <= m / 2 ? static_cast<double>(k) : static_cast<double>(k) - static_cast<double>(m)) * slowRate / static_cast<double>(m);
    const double h = std::exp(-f * f / (4 * sigma * sigma));  // |h|^2: the Gaussian spectrum
    spec[k] = cd(g(rng), g(rng)) * h;
    energy += h * h;
  }
  std::vector<cd> slow = transform(spec, m, true);
  // E|slow|^2 = 2 * energy (unit-variance real and imaginary parts).
  const double scale = 1.0 / std::sqrt(2 * energy);
  std::vector<cd> out(n);
  for (std::size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / rate * slowRate;
    const auto k = static_cast<std::size_t>(t);
    const double frac = t - static_cast<double>(k);
    out[i] = (slow[k % m] * (1 - frac) + slow[(k + 1) % m] * frac) * scale;
  }
  return out;
}

}  // namespace

std::vector<float> throughChannel(const std::vector<float>& audio, double rate, const HfChannel& ch, uint32_t seed) {
  const std::size_t n = audio.size();
  if (n == 0) return {};
  // The analytic signal: positive frequencies doubled, negative ones removed.
  const std::size_t nf = smoothAtLeast(n);
  std::vector<cd> x(n);
  for (std::size_t i = 0; i < n; ++i) x[i] = cd(audio[i], 0);
  std::vector<cd> spec = transform(x, nf, false);
  for (std::size_t k = 1; k < nf; ++k) spec[k] *= k < (nf + 1) / 2 ? 2.0 : (2 * k == nf ? 1.0 : 0.0);
  std::vector<cd> z = transform(spec, nf, true);
  for (auto& v : z) v /= static_cast<double>(nf);

  std::mt19937 rng(seed);
  const int paths = ch.delayMs > 0 ? 2 : 1;
  std::vector<double> out(n, 0.0);
  std::vector<cd> sum(n, cd(0, 0));
  for (int p = 0; p < paths; ++p) {
    const auto delay = static_cast<std::size_t>(std::lround(p * ch.delayMs * 1e-3 * rate));
    std::vector<cd> gain = ch.spreadHz > 0 ? fadingGain(n, rate, ch.spreadHz, rng) : std::vector<cd>(n, cd(1, 0));
    const double share = 1.0 / std::sqrt(static_cast<double>(paths));
    for (std::size_t i = delay; i < n; ++i) sum[i] += z[i - delay] * gain[i] * share;
  }
  std::vector<float> r(n);
  for (std::size_t i = 0; i < n; ++i) {
    const double ph = 2 * kPi * ch.shiftHz * static_cast<double>(i) / rate;
    r[i] = static_cast<float>((sum[i] * cd(std::cos(ph), std::sin(ph))).real());
  }
  return r;
}

void addNoiseIn3k(std::vector<float>& audio, double rate, double snrDb, uint32_t seed, double signalPower) {
  if (audio.empty()) return;
  double p = signalPower;
  if (p < 0) {
    p = 0;
    for (float v : audio) p += static_cast<double>(v) * v;
    p /= static_cast<double>(audio.size());
  }
  // White over 0 .. rate / 2: noise power in 3 kHz = p / snr.
  const double sigma = std::sqrt(p / std::pow(10.0, snrDb / 10) * (rate / 2) / 3000);
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0, sigma);
  for (float& v : audio) v += static_cast<float>(g(rng));
}

}  // namespace hfc::testing
