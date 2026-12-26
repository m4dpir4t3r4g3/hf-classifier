#include "signals.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <random>

namespace hfc::testing {

namespace {
constexpr double kPi2 = 6.283185307179586;
}

std::vector<float> mfsk(int tones, double spacing, double baud, double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  double ph = 0;
  int sym = 0;
  long index = -1;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const auto k = static_cast<long>(std::floor(static_cast<double>(i) * baud / rate));
    if (k != index) index = k, sym = static_cast<int>(rng() % static_cast<unsigned>(tones));
    const double f = centre + (sym - (tones - 1) / 2.0) * spacing;
    ph += kPi2 * f / rate;
    a[i] = static_cast<float>(0.5 * std::sin(ph));
  }
  return a;
}

std::vector<float> bpsk(double baud, double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  int prev = 1, cur = 1;
  long index = -1;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const double s = static_cast<double>(i) * baud / rate;
    const double pos = s - std::floor(s);
    if (static_cast<long>(std::floor(s)) != index) {
      index = static_cast<long>(std::floor(s));
      prev = cur;
      cur = rng() % 2 ? -cur : cur;
    }
    // The amplitude goes through zero mid-transition when the phase reverses.
    const double amp = prev == cur ? 1.0 : std::cos(kPi2 / 2 * pos);
    const double sign = prev == cur ? cur : (pos < 0.5 ? prev : cur);
    a[i] = static_cast<float>(0.5 * sign * std::fabs(amp) * std::sin(kPi2 * centre * static_cast<double>(i) / rate));
  }
  return a;
}

std::vector<float> ook(double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  const auto dot = static_cast<std::size_t>(0.06 * rate);
  std::size_t i = 0;
  while (i < a.size()) {
    const std::size_t on = (rng() % 2 ? 3 : 1) * dot;
    for (std::size_t k = 0; k < on && i < a.size(); ++k, ++i)
      a[i] = static_cast<float>(0.5 * std::sin(kPi2 * centre * static_cast<double>(i) / rate));
    i += (rng() % 3 == 0 ? 3 : 1) * dot;
  }
  return a;
}

std::vector<float> multiCarrier(int carriers, double spacing, double baud, double seconds, unsigned seed, double rate,
                                double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate), 0.0f);
  std::vector<double> ph(static_cast<std::size_t>(carriers));
  const auto sym = static_cast<std::size_t>(rate / baud);
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (i % sym == 0)
      for (auto& p : ph) p = (rng() % 4) * kPi2 / 4;
    double v = 0;
    for (int c = 0; c < carriers; ++c) {
      const double f = centre + (c - (carriers - 1) / 2.0) * spacing;
      v += std::sin(kPi2 * f * static_cast<double>(i) / rate + ph[static_cast<std::size_t>(c)]);
    }
    a[i] = static_cast<float>(0.5 * v / std::sqrt(static_cast<double>(carriers)));
  }
  return a;
}

std::vector<float> asyncRtty(double baud, double shift, double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  std::vector<int> bits;  // in half bits: +1 mark, -1 space
  while (bits.size() < static_cast<std::size_t>(seconds * baud * 2) + 20) {
    bits.push_back(-1), bits.push_back(-1);
    for (int b = 0; b < 5; ++b) {
      const int v = rng() % 2 ? 1 : -1;
      bits.push_back(v), bits.push_back(v);
    }
    for (int k = 0; k < 3; ++k) bits.push_back(1);
    if (rng() % 3 == 0)
      for (unsigned k = 0, n = rng() % 9; k < n; ++k) bits.push_back(1);  // a pause of 0..4 bits
  }
  const double half = rate / baud / 2;
  double ph = 0, jitter = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    // A pause also shifts the clock by a random fraction of a half bit.
    const auto k = static_cast<std::size_t>((static_cast<double>(i) + jitter) / half);
    if (k < bits.size() && k > 0 && bits[k - 1] == 1 && bits[k] == 1 && rng() % 4000 == 0)
      jitter += half * static_cast<double>(rng() % 1000) / 1000.0;
    const int v = bits[std::min(k, bits.size() - 1)];
    ph += kPi2 * (centre + v * shift / 2) / rate;
    a[i] = static_cast<float>(0.5 * std::sin(ph));
  }
  return a;
}

std::vector<float> serialPsk(double baud, double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  double sign = 1;
  long index = -1;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const auto k = static_cast<long>(std::floor(static_cast<double>(i) * baud / rate));
    if (k != index) index = k, sign = rng() % 2 ? 1.0 : -1.0;
    a[i] = static_cast<float>(0.5 * sign * std::sin(kPi2 * centre * static_cast<double>(i) / rate));
  }
  return a;
}

std::vector<float> framedPsk(double baud, int frame, int known, double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<int> preamble(static_cast<std::size_t>(known));
  for (int& v : preamble) v = static_cast<int>(rng() % 8);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  int sym = 0;
  long index = -1;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const auto k = static_cast<long>(std::floor(static_cast<double>(i) * baud / rate));
    if (k != index) {
      index = k;
      const auto pos = static_cast<int>(k % frame);
      sym = pos < known ? preamble[static_cast<std::size_t>(pos)] : static_cast<int>(rng() % 8);
    }
    a[i] = static_cast<float>(0.5 * std::sin(kPi2 * centre * static_cast<double>(i) / rate + kPi2 / 8 * sym));
  }
  return a;
}

std::vector<float> crossFadedRtty(double baud, double shift, double fade, double seconds, unsigned seed, double rate,
                                  double centre) {
  std::mt19937 rng(seed);
  std::vector<int> half;  // half bits: 1 mark, 0 space
  while (half.size() < static_cast<std::size_t>(seconds * baud * 2) + 20) {
    half.push_back(0), half.push_back(0);
    for (int b = 0; b < 5; ++b) {
      const int v = static_cast<int>(rng() % 2);
      half.push_back(v), half.push_back(v);
    }
    for (int k = 0; k < 3; ++k) half.push_back(1);
  }
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  const double per = rate / baud / 2, ramp = fade * rate;
  double mark = 1;  // the mark tone's share, slewed towards the bit sent
  for (std::size_t i = 0; i < a.size(); ++i) {
    const int v = half[std::min(half.size() - 1, static_cast<std::size_t>(static_cast<double>(i) / per))];
    mark = std::clamp(mark + (v ? 1.0 : -1.0) / ramp, 0.0, 1.0);
    const double w = 0.5 - 0.5 * std::cos(kPi2 / 2 * mark);
    const double t = static_cast<double>(i) / rate;
    a[i] = static_cast<float>(0.5 * (w * std::sin(kPi2 * (centre + shift / 2) * t) + (1 - w) * std::sin(kPi2 * (centre - shift / 2) * t + 1.0)));
  }
  return a;
}

namespace {

// The root-raised-cosine pulse at `x` symbols from its centre.
double rrc(double x, double alpha) {
  const double pi = kPi2 / 2;
  if (std::fabs(x) < 1e-9) return 1 - alpha + 4 * alpha / pi;
  if (alpha > 0 && std::fabs(std::fabs(x) - 1 / (4 * alpha)) < 1e-9)
    return alpha / std::sqrt(2.0) * ((1 + 2 / pi) * std::sin(pi / (4 * alpha)) + (1 - 2 / pi) * std::cos(pi / (4 * alpha)));
  return (std::sin(pi * x * (1 - alpha)) + 4 * alpha * x * std::cos(pi * x * (1 + alpha))) /
         (pi * x * (1 - (4 * alpha * x) * (4 * alpha * x)));
}

}  // namespace

std::vector<float> serialModem(const SerialModem& m, double seconds, unsigned seed, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<std::complex<double>> known(static_cast<std::size_t>(std::max(0, m.known)));
  for (auto& v : known) v = std::polar(1.0, kPi2 * static_cast<double>(rng() % static_cast<unsigned>(m.order)) / m.order);
  // The symbols and their times.
  struct Sym { double t; std::complex<double> a; };
  std::vector<Sym> syms;
  const double period = m.burstSeconds > 0 ? m.burstSeconds + m.gapSeconds : seconds + 1;
  const double on = m.burstSeconds > 0 ? m.burstSeconds : seconds + 1;
  for (double start = 0; start < seconds; start += period) {
    const auto count = static_cast<long>(std::min(on, seconds + 1 - start) * m.baud);
    for (long k = 0; k < count; ++k) {
      const bool isKnown = m.frame > 0 && k % m.frame < m.known;
      std::complex<double> a =
          isKnown ? known[static_cast<std::size_t>(k % m.frame)]
                  : std::polar(1.0, kPi2 * static_cast<double>(rng() % static_cast<unsigned>(m.order)) / m.order);
      if (!m.pattern.empty() && m.pattern[static_cast<std::size_t>(k) % m.pattern.size()] != 0.0)
        a = m.pattern[static_cast<std::size_t>(k) % m.pattern.size()];
      syms.push_back({start + static_cast<double>(k) / m.baud, a});
    }
  }
  std::vector<float> out(static_cast<std::size_t>(seconds * rate), 0.0f);
  const double span = 8;  // symbols either side
  std::size_t first = 0;
  for (std::size_t i = 0; i < out.size(); ++i) {
    const double t = static_cast<double>(i) / rate;
    while (first < syms.size() && syms[first].t < t - span / m.baud) ++first;
    std::complex<double> s(0, 0);
    for (std::size_t k = first; k < syms.size() && syms[k].t <= t + span / m.baud; ++k)
      s += syms[k].a * rrc((t - syms[k].t) * m.baud, m.rolloff);
    const double ph = kPi2 * centre * t;
    out[i] = static_cast<float>(0.5 * (s * std::complex<double>(std::cos(ph), std::sin(ph))).real());
  }
  return out;
}

std::vector<float> aleWords(double seconds, unsigned seed, int repeats, double rate, double centre) {
  std::mt19937 rng(seed);
  std::vector<float> a(static_cast<std::size_t>(seconds * rate));
  std::vector<int> word(49);
  double ph = 0;
  long index = -1;
  int sym = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const auto k = static_cast<long>(std::floor(static_cast<double>(i) * 125.0 / rate));
    if (k != index) {
      index = k;
      if (k % (49L * repeats) == 0)
        for (int& v : word) v = static_cast<int>(rng() % 8);
      sym = word[static_cast<std::size_t>(k % 49)];
    }
    ph += kPi2 * (centre + (sym - 3.5) * 250.0) / rate;
    a[i] = static_cast<float>(0.5 * std::sin(ph));
  }
  return a;
}

double powerWhileOn(const std::vector<float>& audio) {
  double p = 0;
  std::size_t n = 0;
  for (float v : audio)
    if (std::fabs(v) > 1e-6f) p += static_cast<double>(v) * v, ++n;
  return n ? p / static_cast<double>(n) : 0;
}

}  // namespace hfc::testing
