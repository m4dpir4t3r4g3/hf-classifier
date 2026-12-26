// 3G ALE bursts with BW1's preamble: a BW1 (36 Walsh symbols of data) is
// decoded as before; a burst whose Walsh-coded data ends after 25 symbols is
// named STANAG 4538's BW5, after 16 a burst with BW1's preamble but 16
// symbols, instead of failing as a "too weak or damaged" BW1 (as real
// STANAG 4538 traffic did, at 25 dB).
#include <cmath>
#include <random>
#include <string>
#include <vector>

#include "navtex/ale.hpp"
#include "navtex/ale_synth.hpp"
#include "test_framework.hpp"

namespace {

namespace ale = navtex::ale;

// 8PSK symbols at 2400 Bd on 1800 Hz, root-raised-cosine (35 %), 12 kHz
// audio (5 samples a symbol), with noise before and after.
std::vector<float> audioOf(const std::vector<int>& symbols, double snrDb, unsigned seed) {
  const int sps = 5, half = 6 * sps;
  const double pi = 3.14159265358979323846, a = 0.35;
  auto rrc = [&](double t) {
    if (std::fabs(t) < 1e-9) return 1 - a + 4 * a / pi;
    if (std::fabs(std::fabs(t) - 1 / (4 * a)) < 1e-9)
      return a / std::sqrt(2.0) * ((1 + 2 / pi) * std::sin(pi / (4 * a)) + (1 - 2 / pi) * std::cos(pi / (4 * a)));
    return (std::sin(pi * t * (1 - a)) + 4 * a * t * std::cos(pi * t * (1 + a))) / (pi * t * (1 - 16 * a * a * t * t));
  };
  // (1.5 s after: the receiver decides once 36 Walsh symbols could have come.)
  const std::size_t lead = 6000, n = lead + symbols.size() * sps + 18000;
  std::vector<double> re(n, 0.0), im(n, 0.0);
  for (std::size_t k = 0; k < symbols.size(); ++k) {
    const double ph = pi / 4 * symbols[k];
    for (int i = -half; i <= half; ++i) {
      const std::size_t at = lead + k * sps + static_cast<std::size_t>(i + half) - half;
      const double g = rrc(static_cast<double>(i) / sps);
      re[at] += g * std::cos(ph);
      im[at] += g * std::sin(ph);
    }
  }
  std::mt19937 rng(seed);
  std::normal_distribution<double> gauss(0.0, 1.0);
  // Signal power about 1 / sps per sample in each of re, im; noise in 3 kHz.
  const double sigma = std::sqrt(1.0 / sps / std::pow(10.0, snrDb / 10.0) * 6000.0 / 3000.0);
  std::vector<float> out(n);
  for (std::size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / 12000.0;
    out[i] = static_cast<float>(0.1 * (re[i] * std::cos(2 * pi * 1800 * t) - im[i] * std::sin(2 * pi * 1800 * t)) +
                                0.1 * sigma * gauss(rng));
  }
  return out;
}

struct Collect : navtex::AleSink {
  std::vector<navtex::AleEvent> events;
  void onAle(const navtex::AleEvent& e) override {
    if (e.kind == navtex::AleEvent::Pdu || e.kind == navtex::AleEvent::Failed) events.push_back(e);
  }
};

std::vector<navtex::AleEvent> decode(const std::vector<float>& audio) {
  navtex::AleDecoder d;
  navtex::AleConfig c;
  c.sampleRate = 12000;
  c.enable2g = false;
  c.enable3g = true;
  c.enable4g = false;
  c.showFailed = true;
  d.configure(c);
  Collect sink;
  d.setAleSink(&sink);
  d.process(audio.data(), audio.size());
  d.flush();
  return sink.events;
}

// A BW1 burst whose data is cut to `units` Walsh symbols.
std::vector<int> bw1Cut(int units) {
  ale::Bits pdu(48);
  for (int i = 0; i < 48; ++i) pdu[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((i * 7 + 3) % 5 < 2);
  std::vector<int> s = ale::bw1Symbols(pdu);
  s.resize(256 + 576 + 64 * static_cast<std::size_t>(units));
  return s;
}

}  // namespace

TEST(ale3g_bw1_preamble_with_short_data_is_named_not_failed) {
  // 25 Walsh symbols: BW5, at a strong and a moderate SNR.
  for (double snr : {20.0, 8.0}) {
    const auto ev = decode(audioOf(bw1Cut(25), snr, 1));
    CHECK(ev.size() == 1);
    if (ev.empty()) continue;
    std::printf("    %.0f dB: %s %s\n", snr, ev[0].waveform, ev[0].text);
    CHECK(ev[0].recognised && std::string(ev[0].waveform) == "BW5");
    CHECK(std::string(ev[0].text).find("25 Walsh symbols") != std::string::npos);
  }
  // 16 and 24: named by their length, not BW5.
  for (int units : {16, 24}) {
    const auto ev = decode(audioOf(bw1Cut(units), 20.0, 2));
    for (const auto& e : ev) std::printf("    %d: %s %s\n", units, e.waveform, e.text);
    CHECK(ev.size() == 1);
    if (ev.empty()) continue;
    CHECK(ev[0].recognised && std::string(ev[0].waveform) == "BW1");
    CHECK(std::string(ev[0].text).find(std::to_string(units) + " Walsh symbols") != std::string::npos);
  }
  // A whole BW1 (36): not "recognised"; it is decoded as a BW1 (this PDU's
  // CRC is not right, so it fails as intact).
  const auto ev = decode(audioOf(bw1Cut(36), 20.0, 3));
  CHECK(ev.size() == 1);
  if (!ev.empty()) {
    std::printf("    36: %s %s\n", ev[0].waveform, ev[0].text);
    CHECK(!ev[0].recognised && std::string(ev[0].waveform) == "BW1" && ev[0].intact);
  }
}
