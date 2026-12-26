#include "iq_scene.hpp"

#include <algorithm>
#include <cmath>
#include <random>
#include <stdexcept>

#include "hfc/dsp.hpp"

extern "C" {
#include "ft8/constants.h"
#include "ft8/encode.h"
#include "ft8/message.h"
}

namespace hfc::testing {

namespace {

void fftDouble(std::vector<std::complex<double>>& v, bool inverse) {
  // KISS FFT in float is plenty for test signals.
  std::vector<cfloat> in(v.size()), out(v.size());
  for (std::size_t i = 0; i < v.size(); ++i) in[i] = cfloat(static_cast<float>(v[i].real()), static_cast<float>(v[i].imag()));
  Fft f(static_cast<int>(v.size()), inverse);
  f.run(in.data(), out.data());
  for (std::size_t i = 0; i < v.size(); ++i) v[i] = std::complex<double>(out[i].real(), out[i].imag());
}

std::size_t checkedSize(double rate, double seconds) {
  const double n = rate * seconds;
  const auto r = static_cast<long>(std::llround(n));
  if (std::fabs(n - static_cast<double>(r)) > 1e-6 || !isSmooth235(r))
    throw std::invalid_argument("IqScene: rate * seconds must be an integer with factors 2, 3 and 5 only");
  return static_cast<std::size_t>(r);
}

}  // namespace

IqScene::IqScene(double sampleRate, double seconds)
    : rate_(sampleRate), seconds_(seconds), n_(checkedSize(sampleRate, seconds)) {
  spec_.assign(n_, {0, 0});
  time_.assign(n_, {0, 0});
}

void IqScene::addUsbAudio(const std::vector<float>& audio, double audioRate, double dialOffsetHz,
                          double startSeconds, double gain) {
  const std::size_t na = checkedSize(audioRate, seconds_);
  std::vector<std::complex<double>> a(na, {0, 0});
  const auto start = static_cast<std::size_t>(std::llround(startSeconds * audioRate));
  for (std::size_t i = 0; i < audio.size() && start + i < na; ++i) a[start + i] = gain * audio[i];
  fftDouble(a, false);
  // Bins are 1/seconds apart in both; the dial offset is rounded to a bin.
  const long dialBin = std::lround(dialOffsetHz * seconds_);
  const double scale = 2.0 * static_cast<double>(n_) / static_cast<double>(na);  // analytic, size change
  const long n = static_cast<long>(n_);
  for (std::size_t k = 1; k < na / 2; ++k) {
    long dst = (dialBin + static_cast<long>(k)) % n;
    if (dst < 0) dst += n;
    spec_[static_cast<std::size_t>(dst)] += a[k] * scale;
  }
}

void IqScene::addDsbAudio(const std::vector<float>& audio, double audioRate, double carrierOffsetHz,
                          double startSeconds, double gain) {
  const std::size_t na = checkedSize(audioRate, seconds_);
  std::vector<std::complex<double>> a(na, {0, 0});
  const auto start = static_cast<std::size_t>(std::llround(startSeconds * audioRate));
  for (std::size_t i = 0; i < audio.size() && start + i < na; ++i) a[start + i] = gain * audio[i];
  fftDouble(a, false);
  const long carrierBin = std::lround(carrierOffsetHz * seconds_);
  const double scale = static_cast<double>(n_) / static_cast<double>(na);  // the whole spectrum, size change
  const long n = static_cast<long>(n_);
  for (std::size_t k = 1; k < na / 2; ++k) {
    long up = (carrierBin + static_cast<long>(k)) % n, down = (carrierBin - static_cast<long>(k)) % n;
    if (up < 0) up += n;
    if (down < 0) down += n;
    spec_[static_cast<std::size_t>(up)] += a[k] * scale;
    spec_[static_cast<std::size_t>(down)] += a[na - k] * scale;
  }
}

void IqScene::addCarrier(double offsetHz, double amplitude, double startSeconds, double stopSeconds) {
  const auto a = static_cast<std::size_t>(std::max(0.0, startSeconds * rate_));
  const auto b = std::min(n_, static_cast<std::size_t>(stopSeconds * rate_));
  const double w = 2 * kPi * offsetHz / rate_;
  for (std::size_t i = a; i < b; ++i) time_[i] += amplitude * std::polar(1.0, w * static_cast<double>(i));
}

void IqScene::addNoise(double dbfs, uint32_t seed) {
  std::mt19937 g(seed);
  std::normal_distribution<double> nd(0.0, 1.0);
  const double sigma = std::sqrt(std::pow(10.0, dbfs / 10.0) / 2.0);
  for (auto& v : time_) v += std::complex<double>(sigma * nd(g), sigma * nd(g));
}

void IqScene::addNoiseInBand(double dbfs, double bandHz, uint32_t seed) {
  addNoise(dbfs + 10.0 * std::log10(rate_ / bandHz), seed);
}

std::vector<std::complex<float>> IqScene::renderFloat() const {
  std::vector<std::complex<double>> t = spec_;
  fftDouble(t, true);
  std::vector<std::complex<float>> out(n_);
  for (std::size_t i = 0; i < n_; ++i) {
    const auto v = t[i] / static_cast<double>(n_) + time_[i];
    out[i] = std::complex<float>(static_cast<float>(v.real()), static_cast<float>(v.imag()));
  }
  return out;
}

std::vector<int16_t> IqScene::render() const {
  const auto f = renderFloat();
  std::vector<int16_t> out(2 * n_);
  for (std::size_t i = 0; i < n_; ++i) {
    out[2 * i] = static_cast<int16_t>(std::lround(std::clamp(f[i].real() * 32768.0, -32768.0, 32767.0)));
    out[2 * i + 1] = static_cast<int16_t>(std::lround(std::clamp(f[i].imag() * 32768.0, -32768.0, 32767.0)));
  }
  return out;
}

std::vector<float> ftxAudio(const std::string& message, double toneHz, bool ft4, double sampleRate) {
  ftx_message_t msg;
  if (ftx_message_encode(&msg, nullptr, message.c_str()) != FTX_MESSAGE_RC_OK)
    throw std::invalid_argument("cannot pack FT8/FT4 message: " + message);
  const int nn = ft4 ? FT4_NN : FT8_NN;
  std::vector<uint8_t> tones(static_cast<std::size_t>(nn));
  if (ft4) ft4_encode(msg.payload, tones.data());
  else ft8_encode(msg.payload, tones.data());
  const double period = ft4 ? FT4_SYMBOL_PERIOD : FT8_SYMBOL_PERIOD;
  const double bt = ft4 ? 1.0 : 2.0;
  const int sps = static_cast<int>(0.5 + sampleRate * period);
  const int nwave = nn * sps;
  // Gaussian-smoothed frequency pulse, 3 symbols long.
  std::vector<double> pulse(static_cast<std::size_t>(3 * sps));
  const double k = 5.336446;  // pi * sqrt(2 / ln 2)
  for (int i = 0; i < 3 * sps; ++i) {
    const double t = i / static_cast<double>(sps) - 1.5;
    pulse[static_cast<std::size_t>(i)] = (std::erf(k * bt * (t + 0.5)) - std::erf(k * bt * (t - 0.5))) / 2;
  }
  std::vector<double> dphi(static_cast<std::size_t>(nwave + 2 * sps), 2 * kPi * toneHz / sampleRate);
  const double peak = 2 * kPi / sps;
  for (int i = 0; i < nn; ++i)
    for (int j = 0; j < 3 * sps; ++j) dphi[static_cast<std::size_t>(i * sps + j)] += peak * tones[static_cast<std::size_t>(i)] * pulse[static_cast<std::size_t>(j)];
  for (int j = 0; j < 2 * sps; ++j) {
    dphi[static_cast<std::size_t>(j)] += peak * pulse[static_cast<std::size_t>(j + sps)] * tones[0];
    dphi[static_cast<std::size_t>(j + nn * sps)] += peak * pulse[static_cast<std::size_t>(j)] * tones[static_cast<std::size_t>(nn - 1)];
  }
  std::vector<float> out(static_cast<std::size_t>(nwave));
  double phi = 0;
  for (int i = 0; i < nwave; ++i) {
    out[static_cast<std::size_t>(i)] = static_cast<float>(std::sin(phi));
    phi = std::fmod(phi + dphi[static_cast<std::size_t>(i + sps)], 2 * kPi);
  }
  const int ramp = sps / 8;
  for (int i = 0; i < ramp; ++i) {
    const float env = static_cast<float>((1 - std::cos(2 * kPi * i / (2 * ramp))) / 2);
    out[static_cast<std::size_t>(i)] *= env;
    out[static_cast<std::size_t>(nwave - 1 - i)] *= env;
  }
  return out;
}

namespace {

// Uniform in [0, 1) and normal, the same numbers from the same seed on every
// system: the standard fixes std::mt19937's but not its distributions', and
// each library has its own. (These are as MSVC's.)
struct SameUniform {
  double operator()(std::mt19937& rng) const {
    const double low = static_cast<double>(rng());
    const double high = static_cast<double>(rng());
    return (low + high * 4294967296.0) / 18446744073709551616.0;
  }
};
struct SameNormal {
  SameUniform u;
  double saved = 0;
  bool have = false;
  double operator()(std::mt19937& rng) {
    if (have) {
      have = false;
      return saved;
    }
    double x, y, r2;
    do {
      x = 2 * u(rng) - 1;
      y = 2 * u(rng) - 1;
      r2 = x * x + y * y;
    } while (r2 >= 1 || r2 == 0);
    const double k = std::sqrt(-2 * std::log(r2) / r2);
    saved = y * k;
    have = true;
    return x * k;
  }
};

}  // namespace

std::vector<float> speechLikeAudio(double seconds, uint32_t seed) {
  const double fs = 12000;
  const std::size_t n = static_cast<std::size_t>(seconds * fs);
  std::vector<double> x(n, 0.0);
  std::mt19937 rng(seed);
  SameUniform u;
  SameNormal g;
  static const double kVowels[5][3] = {{730, 1090, 2440}, {270, 2290, 3010}, {300, 870, 2240}, {530, 1840, 2480}, {570, 840, 2410}};
  // Additive synthesis: every harmonic of the pitch, weighted by three
  // formant peaks that glide from one vowel to the next through each
  // syllable. Words are continuous voicing, syllables separated by 10 dB
  // dips, some starting with a hiss; silence only between words.
  std::vector<double> phase(40, 0.0);
  const double* prev = kVowels[0];
  std::size_t t = static_cast<std::size_t>(0.2 * fs);
  double hissState = 0;
  while (t < n) {
    const int syllables = 2 + static_cast<int>(u(rng) * 3);
    const double base = 110 + 50 * u(rng);
    const double intonation = 2 * kPi * u(rng);
    std::size_t wordStart = t;
    for (int s = 0; s < syllables && t < n; ++s) {
      const double* v = kVowels[static_cast<int>(u(rng) * 5) % 5];
      const auto len = static_cast<std::size_t>((0.16 + 0.12 * u(rng)) * fs);
      // Consonants before most syllables: a fricative (50 to 90 ms of noise
      // around 1.5 to 3 kHz) or a stop (30 to 50 ms closure, then a burst).
      const double kind = u(rng);
      if (kind < 0.45) {
        const auto clen = static_cast<std::size_t>((0.05 + 0.04 * u(rng)) * fs);
        const double fc = 1500 + 1500 * u(rng), r = std::exp(-kPi * 700 / fs);
        double y1 = 0, y2 = 0;
        for (std::size_t i = 0; i < clen && t < n; ++i, ++t) {
          const double y = (1 - r) * g(rng) * 6 + 2 * r * std::cos(2 * kPi * fc / fs) * y1 - r * r * y2;
          y2 = y1;
          y1 = y;
          x[t] = 0.7 * y;
        }
      } else if (kind < 0.75) {
        t += static_cast<std::size_t>((0.03 + 0.02 * u(rng)) * fs);
        for (std::size_t i = 0; i < static_cast<std::size_t>(0.012 * fs) && t < n; ++i, ++t) x[t] = 0.8 * g(rng);
      }
      const bool hiss = false;
      double jitter = 1;
      for (std::size_t i = 0; i < len && t < n; ++i, ++t) {
        const double k = static_cast<double>(i) / static_cast<double>(len);
        const double tw = static_cast<double>(t - wordStart) / fs;
        if (i % 60 == 0) jitter = 1 + 0.015 * g(rng);
        const double f0 = base * (1.05 - 0.12 * tw) * (1 + 0.08 * std::sin(2 * kPi * 3 * tw + intonation)) * jitter;
        double F[3];
        for (int j = 0; j < 3; ++j) F[j] = prev[j] + (v[j] - prev[j]) * std::min(1.0, k / 0.7);
        double y = 0;
        for (int h = 1; h < 40 && h * f0 < 3400; ++h) {
          const double f = h * f0;
          double a = 0;
          for (int j = 0; j < 3; ++j) a += 1.0 / (1.0 + std::pow((f - F[j]) / (60.0 + 30 * j), 2));
          a *= 300.0 / std::max(300.0, f);  // speech falls 6 dB an octave (glottis and lips)
          phase[static_cast<std::size_t>(h)] += 2 * kPi * f / fs;
          y += a * std::sin(phase[static_cast<std::size_t>(h)]);
        }
        // a 10 dB dip at the syllable's edges (30 ms)
        const double edge = std::min(k, 1 - k) * static_cast<double>(len) / fs;
        double env = edge < 0.03 ? 0.32 + 0.68 * edge / 0.03 : 1.0;
        // a hiss over the syllable's first 60 ms instead of voicing
        if (hiss && i < static_cast<std::size_t>(0.06 * fs)) {
          hissState = 0.6 * hissState + g(rng);
          y = 0.8 * (g(rng) - 0.6 * hissState);
          env = 0.7;
        }
        x[t] = env * y;
      }
      prev = v;
    }
    t += static_cast<std::size_t>((0.12 + 0.18 * u(rng)) * fs);  // the pause between words
  }
  // 300 to 2700 Hz, as an SSB transmitter's filter: a windowed-sinc band pass.
  const int half = 120;
  std::vector<double> h(2 * half + 1);
  for (int k = -half; k <= half; ++k) {
    auto lp = [&](double fc) { return k == 0 ? 2 * fc / fs : std::sin(2 * kPi * fc / fs * k) / (kPi * k); };
    h[static_cast<std::size_t>(k + half)] = (lp(2700) - lp(300)) * (0.54 + 0.46 * std::cos(kPi * k / half));
  }
  std::vector<float> out(n);
  double peak = 1e-12;
  for (std::size_t i = 0; i < n; ++i) {
    double acc = 0;
    for (int k = -half; k <= half; ++k) {
      const long j = static_cast<long>(i) - k;
      if (j >= 0 && j < static_cast<long>(n)) acc += h[static_cast<std::size_t>(k + half)] * x[static_cast<std::size_t>(j)];
    }
    out[i] = static_cast<float>(acc);
    peak = std::max(peak, std::fabs(acc));
  }
  for (float& v : out) v = static_cast<float>(v / peak * 0.5);
  return out;
}

double meanPower(const std::vector<float>& audio) {
  double s = 0;
  for (float v : audio) s += double(v) * v;
  return audio.empty() ? 0.0 : s / static_cast<double>(audio.size());
}

}  // namespace hfc::testing
