// VoiceCleaner (hfc/voice_clean.hpp): a steady tone is cut, the noise in
// the pauses is lowered, a voice-like sound keeps its level.
#include <cmath>
#include <random>
#include <vector>

#include "hfc/voice_clean.hpp"
#include "test_framework.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;

// Power of `x` at `hz` over [a, b) (Goertzel).
double powerAt(const std::vector<float>& x, double hz, std::size_t a, std::size_t b, double rate) {
  const double w = 2 * kPi * hz / rate, c = 2 * std::cos(w);
  double s1 = 0, s2 = 0;
  for (std::size_t i = a; i < b; ++i) {
    const double s = x[i] + c * s1 - s2;
    s2 = s1;
    s1 = s;
  }
  return (s1 * s1 + s2 * s2 - c * s1 * s2) / static_cast<double>(b - a);
}

double meanSquare(const std::vector<float>& x, std::size_t a, std::size_t b) {
  double s = 0;
  for (std::size_t i = a; i < b; ++i) s += static_cast<double>(x[i]) * x[i];
  return s / static_cast<double>(b - a);
}

}  // namespace

TEST(voice_cleaner_cuts_a_pilot_tone_and_the_noise_not_the_voice) {
  const double rate = 16000;
  const std::size_t n = static_cast<std::size_t>(20 * rate);
  std::mt19937 rng(1);
  std::normal_distribution<float> noise(0.0f, 0.02f);
  std::vector<float> in(n), voice(n, 0.0f);
  // A voice-like sound: 1 s of harmonics of a pitch gliding 120..180 Hz,
  // then 1 s of pause, ten times; a tone at 700 Hz 20 dB over it all along.
  double ph = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / rate;
    const bool on = static_cast<long>(t) % 2 == 0;
    const double f0 = 120 + 60 * (t - std::floor(t));
    ph += 2 * kPi * f0 / rate;
    double v = 0;
    if (on)
      for (int k = 2; k <= 15; ++k) v += std::sin(k * ph) / k;
    voice[i] = static_cast<float>(0.05 * v);
    in[i] = voice[i] + static_cast<float>(0.3 * std::sin(2 * kPi * 700.0 * t)) + noise(rng);
  }
  hfc::VoiceCleaner c(rate);
  std::vector<float> out;
  c.process(in.data(), in.size(), out);
  CHECK(out.size() + 512 >= n);
  const std::size_t lag = 512;  // one frame
  auto shifted = [&](std::size_t i) { return i + lag; };
  // The tone: the last 10 s (found within the first second).
  const double toneIn = powerAt(in, 700, n / 2, n - 1024, rate);
  const double toneOut = powerAt(out, 700, shifted(n / 2), n - 1024, rate);
  std::printf("    tone %.1f dB\n", 10 * std::log10(toneOut / toneIn));
  CHECK(toneOut < toneIn * 1e-3);  // at least 30 dB down
  const auto tones = c.tones();
  CHECK(!tones.empty() && std::fabs(tones.front() - 700) < 40);
  // A pause (17.2-17.8 s) and the voice (16.2-16.8 s).
  const auto at = [&](double s) { return static_cast<std::size_t>(s * rate); };
  const double pauseIn = 0.02 * 0.02;  // the noise's power
  const double pauseOut = meanSquare(out, shifted(at(17.2)), shifted(at(17.8)));
  const double voiceIn = meanSquare(voice, at(16.2), at(16.8));
  const double voiceOut = meanSquare(out, shifted(at(16.2)), shifted(at(16.8)));
  std::printf("    pause %.1f dB, voice %.1f dB\n", 10 * std::log10(pauseOut / std::max(pauseIn, 1e-12)),
              10 * std::log10(voiceOut / voiceIn));
  CHECK(pauseOut < 0.4 * pauseIn);                           // noise at least 4 dB down
  CHECK(voiceOut > 0.6 * voiceIn && voiceOut < 1.6 * voiceIn);  // the voice within 2 dB
}
