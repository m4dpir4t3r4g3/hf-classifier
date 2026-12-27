// Voices found by their dials (VoiceFinder): the dial, the sideband and the
// carrier of USB, LSB, reduced and full carrier voices, each one emission;
// the sideband the user sets for a frequency; and no voice in modems.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "hfc/pipeline.hpp"
#include "demo_scene.hpp"
#include "iq_scene.hpp"
#include "navtex/synth.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

constexpr double kRate = 62500, kCentre = 5200000, kT0 = 1700000000, kSig = 0.003;

std::vector<float> scaled(std::vector<float> a, double rms = kSig) {
  const double g = rms / std::sqrt(testing::meanPower(a));
  for (float& v : a) v = static_cast<float>(v * g);
  return a;
}

// Speech in the lower sideband: its spectrum mirrored (f to 6000 - f at
// 12 kHz), to be put 6 kHz below the dial.
std::vector<float> mirrored(std::vector<float> a) {
  for (std::size_t i = 1; i < a.size(); i += 2) a[i] = -a[i];
  return a;
}

struct Heard {
  std::vector<Emission> ended;  // those not part of another
  std::map<uint64_t, EmissionFeatures> features;
  std::map<uint64_t, std::string> label, text;
  // The voice with its dial within 200 Hz of `offset`; null: none.
  const EmissionFeatures* at(double offset) const {
    for (const auto& [id, f] : features)
      if (!f.voiceMode.empty() && std::fabs(f.dialHz - kCentre - offset) < 200) return &f;
    return nullptr;
  }
  // Emissions of 5 s and more with their middle in (lo, hi), from the centre.
  int count(double lo, double hi) const {
    return static_cast<int>(std::count_if(ended.begin(), ended.end(), [&](const Emission& e) {
      return e.endUtc - e.startUtc >= 5 && e.centreHz - kCentre > lo && e.centreHz - kCentre < hi;
    }));
  }
};

Heard listen(const testing::IqScene& sc, const std::vector<DecodeRule>& rules = {}) {
  const auto iq = sc.render();
  Pipeline::Config cfg;
  if (!rules.empty()) cfg.decoders.rules = std::make_shared<const std::vector<DecodeRule>>(rules);
  Pipeline p(cfg);
  Heard h;
  p.setDecodeCallback([&](const DecodeEvent& d) { h.text[d.emissionId] += d.text + "; "; });
  p.setFeaturesCallback([&](uint64_t id, const EmissionFeatures& f) {
    if (f.valid) h.features[id] = f;
  });
  p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission& e) {
    h.label[e.id] = p.label(e.id);
    if (k == Pipeline::EmissionEvent::Ended && !e.mergedInto) h.ended.push_back(e);
  });
  p.configure(kRate, kCentre, kT0);
  const std::size_t block = 3125;
  for (std::size_t i = 0; i < iq.size() / 2; i += block) {
    p.process(iq.data() + 2 * i, std::min(block, iq.size() / 2 - i), kT0 + static_cast<double>(i) / kRate);
    p.poll();
  }
  p.flush();
  for (const auto& [id, f] : h.features)
    if (!f.voiceMode.empty()) std::printf("    %s %s dial %+.0f Hz, carrier %.0f dB, pitch %.0f Hz\n", f.voiceMode.c_str(), f.designator.c_str(), f.dialHz - kCentre, f.carrierDb, f.pitchHz);
  return h;
}

}  // namespace

TEST(voice_finder_gives_dial_sideband_and_carrier) {
  testing::IqScene sc(kRate, 40);
  const double seconds = 38;
  sc.addUsbAudio(scaled(testing::speechLikeAudio(seconds, 31)), 12000, 4000, 1.0);                    // USB, no carrier
  sc.addUsbAudio(mirrored(scaled(testing::speechLikeAudio(seconds, 32))), 12000, -4000 - 6000, 1.0);  // LSB
  sc.addUsbAudio(scaled(testing::speechLikeAudio(seconds, 33)), 12000, 15000, 1.0);                   // USB, a reduced carrier
  sc.addCarrier(15000, 0.15 * kSig, 1.0, 39.0);
  sc.addUsbAudio(scaled(testing::speechLikeAudio(seconds, 34)), 12000, -22000, 1.0);                  // USB, a full one
  sc.addCarrier(-22000, 1.3 * kSig, 1.0, 39.0);
  sc.addNoiseInBand(20 * std::log10(kSig) - 18, 2500, 35);
  const Heard h = listen(sc);
  struct Want {
    double dial;
    const char *mode, *designator;
  };
  for (const Want& w : {Want{4000, "USB", "J3E"}, Want{-4000, "LSB", "J3E"}, Want{15000, "USB", "R3E"}, Want{-22000, "USB", "H3E"}}) {
    const EmissionFeatures* f = h.at(w.dial);
    CHECK(f != nullptr);
    if (!f) continue;
    CHECK(f->voiceMode == w.mode && f->designator == w.designator);
    CHECK_NEAR(f->dialHz - kCentre, w.dial, 30);
    // One emission all the while.
    const double lo = f->voiceMode == "USB" ? w.dial - 300 : w.dial - 3000;
    CHECK(h.count(lo, lo + 3300) == 1);
  }
}

// A window made for a voice decides: the sideband, the dial at its edge, one
// emission; and taken for what it says whatever the finder hears.
TEST(the_users_sideband_decides) {
  testing::IqScene sc(kRate, 30);
  sc.addUsbAudio(mirrored(scaled(testing::speechLikeAudio(28, 41))), 12000, 10000 - 6000, 1.0);  // LSB, dial at +10 kHz
  sc.addNoiseInBand(20 * std::log10(kSig) - 18, 2500, 42);
  const Heard h = listen(sc, {{kCentre + 7000, kCentre + 10000, "Voice USB", "", 0}});
  const EmissionFeatures* f = h.at(7000);
  CHECK(f && f->voiceMode == "USB" && f->modeChosen && std::fabs(f->dialHz - kCentre - 7000) < 1);
  CHECK(h.at(10000) == nullptr && h.count(6500, 10300) == 1);
  bool said = false;
  for (const auto& [id, t] : h.text) said = said || t.find("Voice (USB), dial 5207.00 kHz, J3E, as you set it for this frequency") != std::string::npos;
  CHECK(said);
  // As the finder hears it, without the window.
  const Heard plain = listen(sc);
  const EmissionFeatures* g = plain.at(10000);
  CHECK(g && g->voiceMode == "LSB" && !g->modeChosen);
}

TEST(voice_finder_hears_no_voice_in_a_radiofax) {
  // A chart's lines come back as a voice's harmonics do, and its decoder can
  // name it only some 28 s after its start tone: no voice before that either.
  // The demo's part with the fax, begun at two moments.
  const auto part = testing::demoScene()[1];
  for (const std::size_t from : {std::size_t{13020}, std::size_t{36456}}) {
    Pipeline p(Pipeline::Config{});
    int voices = 0, faxes = 0;
    p.setDecodeCallback([&](const DecodeEvent& d) {
      voices += d.decoder == "Voice" || d.decoder == "AM";
      faxes += d.decoder == "FAX";
    });
    p.configure(part.sampleRate, part.centreHz, kT0);
    const std::size_t block = 3125, end = part.iq.size() / 2;
    for (std::size_t i = from; i < end; i += block) {
      p.process(part.iq.data() + 2 * i, std::min(block, end - i), kT0 + static_cast<double>(i - from) / part.sampleRate);
      p.poll();
    }
    p.flush();
    CHECK(voices == 0);
    CHECK(faxes >= 1);
  }
}

TEST(voice_finder_hears_no_voice_in_modems) {
  testing::IqScene sc(kRate, 40);
  std::vector<bool> bits(200 * 38);
  uint32_t seed = 3;
  auto rnd = [&] {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  for (std::size_t i = 0; i < bits.size(); ++i) bits[i] = rnd() & 1;
  navtex::SynthConfig c;
  c.sampleRate = 12000;
  c.centreHz = 1500;
  c.baud = 200;
  c.shiftHz = 1000;
  sc.addUsbAudio(scaled(navtex::synthesizeBits(bits, c).samples), 12000, -20000, 1.0);
  // Sixteen tones 110 Hz apart, each with a phase of its own every 13 ms;
  // and a serial tone of 2400 Bd.
  std::vector<float> tones(12000 * 38), serial(12000 * 38);
  std::vector<double> phase(16, 0.0);
  for (std::size_t i = 0; i < tones.size(); ++i) {
    if (i % 160 == 0)
      for (double& p : phase) p = 1.5707963 * static_cast<double>(rnd() % 4);
    double v = 0;
    for (int k = 0; k < 16; ++k) v += std::cos(6.283185307 * (675 + 110.0 * k) * static_cast<double>(i) / 12000 + phase[static_cast<std::size_t>(k)]);
    tones[i] = static_cast<float>(v);
  }
  double p = 0;
  for (std::size_t i = 0; i < serial.size(); ++i) {
    if (i % 5 == 0) p = 0.78539816 * static_cast<double>(rnd() % 8);
    serial[i] = static_cast<float>(std::cos(6.283185307 * 1800 * static_cast<double>(i) / 12000 + p));
  }
  sc.addUsbAudio(scaled(tones), 12000, -5000, 1.0);
  sc.addUsbAudio(scaled(serial), 12000, 12000, 1.0);
  sc.addNoiseInBand(20 * std::log10(kSig) - 18, 2500, 5);
  const Heard h = listen(sc);
  for (const auto& [id, f] : h.features) CHECK(f.voiceMode.empty());
}
