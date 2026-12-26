// Telegraphs by frequency shift (F1B): recognised with their rate and shift,
// idling or sending; other signals are not; in the pipeline one emission,
// labelled, with no Morse read from it.
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

#include "hfc/pipeline.hpp"
#include "hfc/telegraph.hpp"
#include "iq_scene.hpp"
#include "morse/synth.hpp"
#include "navtex/synth.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

constexpr double kFs = 12000;

std::vector<float> noisy(std::vector<float> a, double snrDb, unsigned seed) {
  const double sigma = std::sqrt(testing::meanPower(a) / std::pow(10.0, snrDb / 10.0) * (kFs / 2) / 3000.0);
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0.0, sigma);
  for (float& v : a) v += static_cast<float>(g(rng));
  return a;
}

// Bits at `baud`, `shift` apart around `centre`: random, or 1 and 0 in turn.
std::vector<float> fsk(double baud, double shift, double seconds, bool idle, unsigned seed, double centre = 1500) {
  std::mt19937 rng(seed);
  std::vector<bool> bits(static_cast<std::size_t>(baud * seconds));
  for (std::size_t i = 0; i < bits.size(); ++i) bits[i] = idle ? i % 2 : rng() & 1;
  navtex::SynthConfig c;
  c.sampleRate = kFs;
  c.centreHz = centre;
  c.baud = baud;
  c.shiftHz = shift;
  c.leadSeconds = c.tailSeconds = 0.1;
  return navtex::synthesizeBits(bits, c).samples;
}

Telegraph heard(const std::vector<float>& a, double width = 1200, double* sure = nullptr) {
  TelegraphMeter m(kFs, 1500, width);
  Telegraph best;
  double most = 0;
  for (std::size_t i = 0; i + 600 <= a.size(); i += 600) {
    m.process(a.data() + i, 600);
    if (m.now().found() && m.sureSeconds() >= most) most = m.sureSeconds(), best = m.now();
  }
  if (sure) *sure = most;
  std::printf("    %s at %+.0f Hz, %s, agree %.2f, the same for %.0f s\n", best.found() ? best.text().c_str() : "nothing", best.centreHz,
              best.idle ? "idle" : "sending", best.agree, most);
  return best;
}

}  // namespace

TEST(telegraph_rates_and_shifts) {
  unsigned seed = 1;
  for (const auto& [baud, shift] : {std::pair<double, double>{36, 200}, {45.45, 170}, {50, 200}, {50, 450}, {50, 85}, {75, 850}, {100, 170}, {200, 1000}})
    for (const bool idle : {false, true}) {
      if (idle && shift < 100) continue;  // (its rhythm's lines, 50 Hz apart, hide the tones)
      double sure = 0;
      const Telegraph t = heard(noisy(fsk(baud, shift, 16, idle, ++seed), 12, seed), shift > 500 ? 2400 : 1200, &sure);
      CHECK_NEAR(t.baud, baud, 0.01 * baud);
      CHECK_NEAR(t.shiftHz, shift, 5.0 + 0.05 * shift);
      CHECK(std::fabs(t.centreHz) < 10);
      CHECK(t.idle == idle);
      CHECK(sure >= 6.0);
    }
}

// Beside a stronger neighbour; and weak.
TEST(telegraph_beside_a_neighbour) {
  std::vector<float> a = fsk(36, 200, 16, false, 5);
  morse::SynthConfig mc;
  mc.sampleRate = kFs;
  mc.toneHz = 1500 - 480;
  mc.wpm = 20;
  const auto cw = morse::synthesize("VVV VVV DE ABC ABC NR 23 23 23 K", mc);
  for (std::size_t i = 0; i < a.size() && i < cw.samples.size(); ++i) a[i] += 3.0f * cw.samples[i];
  const Telegraph t = heard(noisy(a, 20, 6));
  CHECK_NEAR(t.baud, 36, 0.4);
  CHECK_NEAR(t.shiftHz, 200, 10);
  CHECK_NEAR(heard(noisy(fsk(50, 200, 20, false, 7), 0, 8)).baud, 50, 0.5);
}

TEST(telegraph_not_from_other_signals) {
  auto none = [](const std::vector<float>& a) {
    double sure = 0;
    heard(a, 1200, &sure);
    return sure < 6.0;
  };
  for (double wpm : {14.0, 22.0, 35.0}) {
    morse::SynthConfig mc;
    mc.sampleRate = kFs;
    mc.toneHz = 1500;
    mc.wpm = wpm;
    const char* text = "CQ CQ DE DL1ABC DL1ABC K QRL TNX FER CALL UR RST 599 599 NAME HANS HANS QTH KIEL KIEL BK";
    CHECK(none(noisy(morse::synthesize(text, mc).samples, 15, 1)));
    // By frequency shift (slower than any telegraph), and two stations.
    std::vector<float> two = morse::synthesize(text, mc).samples;
    mc.toneHz = 1640;
    const auto other = morse::synthesize("VVV DE PA3XYZ PA3XYZ TEST 5NN 14 TU CQ TEST PA3XYZ QRZ 73 73 GL", mc).samples;
    for (std::size_t i = 0; i < two.size(); ++i) two[i] += i < other.size() ? other[i] : 0.0f;
    CHECK(none(noisy(two, 15, 2)));
  }
  CHECK(none(noisy(testing::speechLikeAudio(16, 3), 20, 3)));
  std::vector<float> lines(static_cast<std::size_t>(16 * kFs));
  for (std::size_t i = 0; i < lines.size(); ++i)
    lines[i] = static_cast<float>(std::sin(2 * 3.14159265358979 * 1400 * i / kFs) + std::sin(2 * 3.14159265358979 * 1600 * i / kFs));
  CHECK(none(noisy(lines, 15, 4)));
  std::vector<float> noise(lines.size(), 0.0f);
  noise[0] = 1.0f;
  CHECK(none(noisy(noise, 0, 5)));
}

TEST(pipeline_one_emission_for_a_telegraph) {
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 45);
  auto scaled = [&](std::vector<float> a) {
    const double g = sig / std::sqrt(testing::meanPower(a));
    for (float& v : a) v = static_cast<float>(v * g);
    return a;
  };
  // Idling for 20 s, then sending.
  std::vector<float> a = fsk(50, 200, 20, true, 1);
  const auto b = fsk(50, 200, 20, false, 2);
  a.insert(a.end(), b.begin(), b.end());
  sc.addUsbAudio(scaled(a), 12000, 10000 - 1500, 2.0);
  // One that can be read, wide apart.
  navtex::SynthConfig rc;
  rc.sampleRate = 12000;
  rc.centreHz = 1500;
  rc.baud = 50;
  rc.shiftHz = 450;
  rc.phasingSeconds = 12;
  const auto rtty = navtex::synthesizeRtty("CQ CQ CQ DE DDK2 DDH7 DDK9 FREQUENCIES 4583 KHZ 7646 KHZ 10100.8 KHZ RYRYRYRY CQ CQ CQ DE DDK2 DDH7 DDK9", rc);
  sc.addUsbAudio(scaled(rtty.samples), 12000, -10000 - 1500, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 12, 2500, 3);
  const auto iq = sc.render();
  Pipeline p;
  std::vector<DecodeEvent> d;
  std::vector<Emission> ended;
  std::string features;
  p.setDecodeCallback([&](const DecodeEvent& e) { d.push_back(e); });
  p.setFeaturesCallback([&](uint64_t, const EmissionFeatures& f) { features += f.summary() + "; "; });
  p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission& e) {
    if (k == Pipeline::EmissionEvent::Ended && !e.mergedInto) ended.push_back(e);
  });
  const double t0 = 1700000000.0;
  p.configure(rate, 5200000, t0);
  const std::size_t block = 3125;
  for (std::size_t i = 0; i < iq.size() / 2; i += block) {
    p.process(iq.data() + 2 * i, std::min(block, iq.size() / 2 - i), t0 + static_cast<double>(i) / rate);
    p.poll();
  }
  p.flush();
  std::string idleText, readText;
  bool morse = false;
  for (const auto& e : d) {
    std::printf("    %.0f s %s %+.0f: %s\n", e.utc - t0, e.decoder.c_str(), e.freqHz - 5200000, e.text.c_str());
    morse = morse || e.decoder == "CW" || e.decoder == "TIME";
    (e.freqHz > 5200000 ? idleText : readText) += e.decoder + ": " + e.text + "; ";
  }
  int up = 0, down = 0;
  for (const Emission& e : ended) {
    if (e.endUtc - e.startUtc < 8) continue;
    std::printf("    emission %+.0f, %.0f Hz wide, %.1f to %.1f s\n", e.centreHz - 5200000, e.bandwidthHz(), e.startUtc - t0, e.endUtc - t0);
    (e.centreHz > 5200000 ? up : down) += 1;
  }
  std::printf("    %s\n", features.c_str());
  CHECK(!morse);
  CHECK(idleText.find("F1B 50 Bd, shift 200 Hz") != std::string::npos && idleText.find("idling") != std::string::npos && idleText.find("sending") != std::string::npos);
  CHECK(readText.find("RTTY 50/450") != std::string::npos && readText.find("DDK2") != std::string::npos && readText.find("7646 KHZ") != std::string::npos);
  CHECK(up == 1 && down == 1);
  CHECK(features.find("2-FSK, shift 200 Hz, 50") != std::string::npos);
}
