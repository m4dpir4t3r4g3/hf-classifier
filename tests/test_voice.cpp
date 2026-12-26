// Voice (SSB): speech-like audio is recognised, with its sideband; noise and
// data modems are not.
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "hfc/pipeline.hpp"
#include "hfc/voice.hpp"
#include "iq_scene.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

constexpr double kFs = 12000, kPiD = 3.14159265358979323846;

// `signal` (any level) at `snrDb` in 3 kHz of white noise.
std::vector<float> withNoise(std::vector<float> signal, double snrDb, unsigned seed) {
  const double p = testing::meanPower(signal);
  const double sigma = std::sqrt(p / std::pow(10.0, snrDb / 10.0) * (kFs / 2) / 3000.0);
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0.0, sigma);
  for (float& v : signal) v += static_cast<float>(g(rng));
  return signal;
}

// Random M-FSK at `baud`, tones `spacing` apart around 1500 Hz, continuous phase.
std::vector<float> mfsk(int tones, double spacing, double baud, double seconds, unsigned seed) {
  std::mt19937 rng(seed);
  std::vector<float> out(static_cast<std::size_t>(seconds * kFs));
  const auto sps = static_cast<std::size_t>(kFs / baud);
  double phase = 0, f = 1500;
  for (std::size_t i = 0; i < out.size(); ++i) {
    if (i % sps == 0) f = 1500 + spacing * (static_cast<int>(rng() % tones) - (tones - 1) / 2.0);
    phase += 2 * kPiD * f / kFs;
    out[i] = static_cast<float>(std::sin(phase));
  }
  return out;
}

// Random BPSK at 1200 Bd on 1500 Hz, raised-cosine shaped.
std::vector<float> bpsk(double seconds, unsigned seed) {
  std::mt19937 rng(seed);
  const int sps = 10;
  std::vector<double> sym(static_cast<std::size_t>(seconds * kFs / sps) + 8);
  for (double& s : sym) s = rng() % 2 ? 1.0 : -1.0;
  std::vector<float> out(static_cast<std::size_t>(seconds * kFs));
  for (std::size_t i = 0; i < out.size(); ++i) {
    double v = 0;
    const long k0 = static_cast<long>(i / sps);
    for (long k = k0 - 3; k <= k0 + 3; ++k) {
      if (k < 0) continue;
      const double t = (static_cast<double>(i) - static_cast<double>(k * sps)) / sps;
      const double rc = std::fabs(t) < 1e-9 ? 1.0
                        : std::fabs(std::fabs(t) - 1.0) < 1e-9 ? 0.25 * kPiD * std::sin(kPiD * t) / (kPiD * t)
                        : std::sin(kPiD * t) / (kPiD * t) * std::cos(kPiD * 0.5 * t) / (1 - t * t);
      v += sym[static_cast<std::size_t>(k)] * rc;
    }
    out[i] = static_cast<float>(v * std::cos(2 * kPiD * 1500 * static_cast<double>(i) / kFs));
  }
  return out;
}

// 16 steady tones 110 Hz apart, each random QPSK at 75 Bd (a parallel-tone modem).
std::vector<float> parallelTones(double seconds, unsigned seed) {
  std::mt19937 rng(seed);
  std::vector<float> out(static_cast<std::size_t>(seconds * kFs));
  const auto sps = static_cast<std::size_t>(kFs / 75);
  std::vector<double> ph(16, 0.0);
  for (std::size_t i = 0; i < out.size(); ++i) {
    if (i % sps == 0)
      for (double& p : ph) p = kPiD / 2 * static_cast<double>(rng() % 4);
    double v = 0;
    for (int k = 0; k < 16; ++k) v += std::cos(2 * kPiD * (675 + 110.0 * k) * static_cast<double>(i) / kFs + ph[static_cast<std::size_t>(k)]);
    out[i] = static_cast<float>(v);
  }
  return out;
}

bool isVoice(const std::vector<float>& audio, double width, std::string* side = nullptr) {
  VoiceDetector d(kFs, 1500, width);
  d.process(audio.data(), audio.size());
  const VoiceMeasures& m = d.measures();
  std::printf("    voiced %.2f pauses %.2f steady %.2f flux %.2f edges %.1f/%.1f -> %s %s\n", m.voiced, m.pauses, m.steady,
              m.flux, m.lowerEdgeDb, m.upperEdgeDb, d.voice() ? "voice" : "not voice", d.sideband().c_str());
  if (side) *side = d.sideband();
  return d.voice();
}

}  // namespace

TEST(voice_detector_speech_yes_noise_and_modems_no) {
  // Speech-like audio, USB, at 20 and 10 dB, over many draws of the noise: one
  // draw decides nothing, and the same seed gives other noise with another
  // standard library. 26 s are four of the detector's windows, of
  // which it needs two. Measured over 400 draws: 96 % heard at 20 dB, all but
  // one of them as USB, and 91 % at 10 dB.
  const auto clear = testing::speechLikeAudio(26, 1), weak = testing::speechLikeAudio(26, 3);
  int usb = 0, heard = 0;
  for (unsigned k = 0; k < 20; ++k) {
    std::string side;
    usb += isVoice(withNoise(clear, 20, 2 + 1000 * k), 2400, &side) && side == "USB";
    heard += isVoice(withNoise(weak, 10, 4 + 1000 * k), 2400);
  }
  std::printf("    of 20: %d heard as USB at 20 dB, %d heard at 10 dB\n", usb, heard);
  CHECK(usb >= 16);
  CHECK(heard >= 14);
  // Not voice.
  std::vector<float> silence(static_cast<std::size_t>(13 * kFs), 0.0f);
  silence[0] = 1.0f;  // (a level for the noise)
  std::vector<float> noise = withNoise(std::vector<float>(silence.size(), 0.01f), 0, 5);
  CHECK(!isVoice(noise, 2400));
  CHECK(!isVoice(withNoise(mfsk(2, 170, 100, 13, 6), 15, 7), 2400));
  CHECK(!isVoice(withNoise(mfsk(8, 125, 125, 13, 8), 15, 9), 2400));
  CHECK(!isVoice(withNoise(bpsk(13, 10), 15, 11), 2400));
  CHECK(!isVoice(withNoise(parallelTones(13, 12), 15, 13), 2400));
}

TEST(pipeline_labels_usb_and_lsb_voice) {
  const double rate = 62500;
  testing::IqScene sc(rate, 20);
  const auto usb = testing::speechLikeAudio(18, 21);
  // LSB: the audio's spectrum mirrored (f -> 6000 - f at 12 kHz), placed
  // above a dial 6 kHz below the suppressed carrier.
  auto lsb = testing::speechLikeAudio(18, 22);
  for (std::size_t i = 0; i < lsb.size(); ++i)
    if (i % 2) lsb[i] = -lsb[i];
  const double sig = 0.003;
  auto scaled = [&](std::vector<float> a) {
    const double g = sig / std::sqrt(testing::meanPower(a));
    for (float& v : a) v = static_cast<float>(v * g);
    return a;
  };
  sc.addUsbAudio(scaled(usb), 12000, 10000, 1.0);          // USB, carrier at +10 kHz
  sc.addUsbAudio(scaled(lsb), 12000, -10000 - 6000, 1.0);  // LSB, carrier at -10 kHz
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 23);
  const auto iq = sc.render();
  Pipeline p;
  std::vector<DecodeEvent> d;
  p.setDecodeCallback([&](const DecodeEvent& e) { d.push_back(e); });
  const double t0 = 1700000000.0;
  p.configure(rate, 7100000, t0);
  const std::size_t block = 3125;
  for (std::size_t i = 0; i < iq.size() / 2; i += block) {
    p.process(iq.data() + 2 * i, std::min(block, iq.size() / 2 - i), t0 + static_cast<double>(i) / rate);
    p.poll();
  }
  p.flush();
  std::string up, down;
  for (const auto& e : d) {
    std::printf("    %s %+.0f: %s\n", e.decoder.c_str(), e.freqHz - 7100000, e.text.c_str());
    if (e.decoder != "Voice") continue;
    if (e.freqHz > 7100000) up += e.text;
    else down += e.text;
  }
  CHECK(up.find("Voice (USB)") != std::string::npos);
  CHECK(down.find("Voice (LSB)") != std::string::npos);
}

