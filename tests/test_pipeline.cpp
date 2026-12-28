#include <atomic>
// End-to-end decoding: IQ scenes built from the decoders' own signal
// generators go through the Pipeline (channelizer, detector, decoder host);
// each signal must come out decoded, by the right decoder, tied to its
// emission, and noise must decode as nothing.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "PskModulator.h"
#include "hfc/frequency_list.hpp"
#include "hfc/interference.hpp"
#include "hfc/decoder_host.hpp"
#include "hfc/ftx_decoder.hpp"
#include "demo_scene.hpp"
#include "hfc/akula.hpp"
#include "hfc/dsc.hpp"
#include "hfc/pipeline.hpp"
#include "iq_scene.hpp"
#include "morse/synth.hpp"
#include "navtex/ale_pdu.hpp"
#include "navtex/ale_synth.hpp"
#include "navtex/synth.hpp"
#include "hfc/worker_pool.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

constexpr double kT0 = 1699999995.0;  // a multiple of 15 s: FT8 slots start with the scene
constexpr double kCentre = 14080000.0;

std::vector<float> scaled(std::vector<float> a, double rms) {
  const double p = testing::meanPower(a);
  for (auto& v : a) v *= static_cast<float>(rms / std::sqrt(p));
  return a;
}

struct Run {
  std::vector<DecodeEvent> decodes;
  std::map<uint64_t, EmissionFeatures> features;
  std::map<uint64_t, Emission> emissions;  // as ended
  std::map<uint64_t, std::string> labels;  // label at the end
};

Run runPipeline(const testing::IqScene& sc, double centre, double blockSeconds = 0.05, const Pipeline::Config& cfg = {}) {
  const auto iq = sc.render();
  const double rate = sc.sampleRate();
  Pipeline p(cfg);
  Run r;
  p.setDecodeCallback([&](const DecodeEvent& d) { r.decodes.push_back(d); });
  p.setFeaturesCallback([&](uint64_t id, const EmissionFeatures& f) { r.features[id] = f; });
  p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission& e) {
    if (k != Pipeline::EmissionEvent::Ended) return;
    r.emissions[e.id] = e;
    r.labels[e.id] = p.label(e.id);
  });
  p.configure(rate, centre, kT0);
  const auto block = static_cast<std::size_t>(rate * blockSeconds);
  for (std::size_t i = 0; i < iq.size() / 2; i += block) {
    const std::size_t n = std::min(block, iq.size() / 2 - i);
    p.process(iq.data() + 2 * i, n, kT0 + static_cast<double>(i) / rate);
    p.poll();
  }
  p.flush();
  return r;
}

// All text one decoder produced near `hz`, in order.
std::string textOf(const Run& r, const std::string& decoder, double hz, double tol = 100) {
  std::string s;
  for (const auto& d : r.decodes)
    if (d.decoder == decoder && std::fabs(d.freqHz - hz) < tol) s += d.text + " ";
  return s;
}

bool has(const std::string& text, const std::string& what) { return text.find(what) != std::string::npos; }

}  // namespace

TEST(pipeline_decodes_every_mode_in_one_band) {
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 48);

  navtex::SynthConfig nc;
  nc.sampleRate = 12000;
  nc.centreHz = 1500;
  nc.phasingSeconds = 4;
  nc.leadSeconds = nc.tailSeconds = 0.5;
  const auto nav = navtex::synthesize(navtex::navtexMessage("OA23", "GALE WARNING NUMBER 12 SOUTHERN NORTH SEA"), nc);
  sc.addUsbAudio(scaled(nav.samples, sig), 12000, 8000 - 1500, 2.0);

  navtex::SynthConfig rc = nc;
  rc.baud = 45.45;
  rc.phasingSeconds = 1;
  const auto rtty = navtex::synthesizeRtty("CQ CQ DE W1AW W1AW K RYRYRY THE QUICK BROWN FOX", rc);
  sc.addUsbAudio(scaled(rtty.samples, sig), 12000, -15000 - 1500, 3.0);

  morse::SynthConfig mc;
  mc.sampleRate = 12000;
  mc.toneHz = 700;
  mc.wpm = 22;
  const auto cw = morse::synthesize("CQ CQ DE DL1ABC DL1ABC K   TEST 599 73", mc);
  sc.addUsbAudio(scaled(cw.samples, sig), 12000, 12000 - 700, 2.0);

  psk::Modulator pm(12000, psk::Mode::Bpsk31, 1000);
  const auto psk31 = pm.Transmission("CQ CQ CQ de G4XYZ G4XYZ pse k  hello from psk31 test ");
  sc.addUsbAudio(scaled(psk31, sig), 12000, 16000 - 1000, 2.0);

  navtex::ale::AleChannel ac;
  ac.sampleRate = 12000;
  ac.leadSeconds = ac.tailSeconds = 0.1;
  const auto ale = navtex::ale::synth2g(navtex::ale::ale2gCall("K1ABC", "W2XYZ", 12), ac);
  sc.addUsbAudio(scaled(ale.samples, sig), 12000, -24000, 3.0);

  // FT8 in the 14074 kHz sub-band, second slot; FT4 at 14080 kHz, second slot.
  sc.addUsbAudio(scaled(testing::ftxAudio("CQ K1ABC FN42", 1200, false), sig * 0.3), 12000, 14074000 - kCentre, 15.5);
  sc.addUsbAudio(scaled(testing::ftxAudio("W2XYZ K1ABC -12", 1800, false), sig * 0.1), 12000, 14074000 - kCentre, 15.6);
  sc.addUsbAudio(scaled(testing::ftxAudio("CQ DL1ABC JO62", 1000, true), sig * 0.3), 12000, 14080000 - kCentre, 8.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 7);

  const Run r = runPipeline(sc, kCentre);

  CHECK(has(textOf(r, "NAVTEX", kCentre + 8000), "ZCZC OA23"));
  CHECK(has(textOf(r, "NAVTEX", kCentre + 8000), "GALE WARNING NUMBER 12"));
  CHECK(has(textOf(r, "NAVTEX", kCentre + 8000), "NNNN"));
  CHECK(has(textOf(r, "RTTY 45.45/170", kCentre - 15000), "W1AW"));
  CHECK(has(textOf(r, "RTTY 45.45/170", kCentre - 15000), "QUICK BROWN FOX"));
  CHECK(has(textOf(r, "CW", kCentre + 12000), "DL1ABC"));
  CHECK(has(textOf(r, "PSK31", kCentre + 16000), "G4XYZ"));
  CHECK(has(textOf(r, "ALE 2G", kCentre - 22375, 300), "TO K1ABC"));
  CHECK(has(textOf(r, "FT8", kCentre - 4778, 30), "CQ K1ABC FN42"));
  CHECK(has(textOf(r, "FT8", kCentre - 4178, 30), "W2XYZ K1ABC -12"));
  CHECK(has(textOf(r, "FT4", kCentre + 1031, 30), "CQ DL1ABC JO62"));

  // Nothing else: every decode is one of the above.
  for (const auto& d : r.decodes) {
    const double off = d.freqHz - kCentre;
    const bool known = std::fabs(off - 8000) < 100 || std::fabs(off + 15000) < 100 || std::fabs(off - 12000) < 100 ||
                       std::fabs(off - 16000) < 100 || std::fabs(off + 22375) < 400 || std::fabs(off + 4500) < 400 ||
                       std::fabs(off - 1031) < 50;
    if (!known) std::printf("    unexpected decode %s at %+.0f Hz: %s\n", d.decoder.c_str(), off, d.text.c_str());
    CHECK(known);
  }
  // Decodes are tied to emissions, which are labelled with the decoder.
  int labelled = 0;
  for (const auto& d : r.decodes) {
    if (!d.first) continue;
    CHECK(d.emissionId != 0);
    // FT8/FT4 decodes arrive from the worker thread, after the emission
    // ended or not depending on timing; the label check leaves them out.
    if (d.decoder == "FT8" || d.decoder == "FT4") continue;
    auto it = r.labels.find(d.emissionId);
    if (it != r.labels.end() && it->second == d.decoder) ++labelled;
  }
  CHECK(labelled == 5);  // NAVTEX, RTTY, CW, PSK31, ALE
  // UTC: the FT8 decode carries the slot time plus its offset.
  for (const auto& d : r.decodes)
    if (d.decoder == "FT8" && has(d.text, "CQ K1ABC")) CHECK_NEAR(d.utc, kT0 + 15.5, 0.3);
}

// The sessions run on several threads; what comes out, and in what order,
// is the same as on one.
TEST(pipeline_decodes_the_same_on_one_thread_and_on_several) {
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 24);
  navtex::SynthConfig nc;
  nc.sampleRate = 12000;
  nc.centreHz = 1500;
  nc.phasingSeconds = 2;
  nc.leadSeconds = nc.tailSeconds = 0.5;
  sc.addUsbAudio(scaled(navtex::synthesize(navtex::navtexMessage("OA23", "GALE WARNING"), nc).samples, sig), 12000, 8000 - 1500, 1.0);
  navtex::SynthConfig rc = nc;
  rc.baud = 45.45;
  rc.phasingSeconds = 1;
  sc.addUsbAudio(scaled(navtex::synthesizeRtty("CQ CQ DE W1AW W1AW K RYRYRY", rc).samples, sig), 12000, -15000 - 1500, 1.5);
  morse::SynthConfig mc;
  mc.sampleRate = 12000;
  mc.toneHz = 700;
  mc.wpm = 22;
  for (int i = 0; i < 4; ++i)
    sc.addUsbAudio(scaled(morse::synthesize("CQ CQ DE DL1ABC DL1ABC K   TEST 599 73", mc).samples, sig), 12000,
                   20000 + 3000 * i - 700, 1.0 + i);
  psk::Modulator pm(12000, psk::Mode::Bpsk31, 1000);
  sc.addUsbAudio(scaled(pm.Transmission("CQ CQ CQ de G4XYZ G4XYZ pse k "), sig), 12000, 16000 - 1000, 1.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 7);
  Pipeline::Config one, many;
  one.decoders.threads = 1;
  many.decoders.threads = 4;
  const Run a = runPipeline(sc, kCentre, 0.05, one), b = runPipeline(sc, kCentre, 0.05, many);
  CHECK(a.decodes.size() >= 6);
  CHECK(a.decodes.size() == b.decodes.size());
  for (std::size_t i = 0; i < a.decodes.size() && i < b.decodes.size(); ++i)
    CHECK(a.decodes[i].decoder == b.decodes[i].decoder && a.decodes[i].text == b.decodes[i].text &&
          a.decodes[i].emissionId == b.decodes[i].emissionId && a.decodes[i].utc == b.decodes[i].utc);
  CHECK(has(textOf(b, "CW", kCentre + 20000), "DL1ABC") && has(textOf(b, "PSK31", kCentre + 16000), "G4XYZ"));
}

// Morse of a net, as on a user's recording (short codes, many single E's,
// no callsigns) passes once its emission is measured as a keyed tone; a
// carrier in deep fading and random on-off keying at a fixed rate, which a
// Morse decoder also makes letters of, still give nothing.
TEST(pipeline_decodes_net_morse_but_not_fading_or_random_keying) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  const int secs = 40;
  testing::IqScene sc(rate, secs);
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 700;
  mc.wpm = 20;
  sc.addUsbAudio(scaled(morse::synthesize("E RPT K   E E E E E   R 853 K   QSL 22 K   E E   R 471 K", mc).samples, sig), fs,
                 -12000 - 700, 1.0);
  const std::size_t n = static_cast<std::size_t>(fs * (secs - 2));
  uint32_t seed = 12345;
  auto rnd = [&] {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) / 16777216.0;
  };
  // A carrier fading in and out (a complex Gaussian, low-passed to about
  // 0.7 Hz: fades of 20 dB and more, several a second... and slower).
  std::vector<float> fade(n);
  double re = 0, im = 0;
  for (std::size_t i = 0; i < n; ++i) {
    re += 0.0004 * ((rnd() - 0.5) * 2 * 3.4641 - re * 0.4);
    im += 0.0004 * ((rnd() - 0.5) * 2 * 3.4641 - im * 0.4);
    fade[i] = static_cast<float>(std::hypot(re, im) * std::sin(2 * kPi * 700.0 * static_cast<double>(i) / fs));
  }
  sc.addUsbAudio(scaled(fade, sig), fs, 6000 - 700, 1.0);
  // Random on-off keying at 8, 12 and 20 symbols a second, 5 ms edges.
  const double bauds[] = {8, 12, 20};
  for (int k = 0; k < 3; ++k) {
    std::vector<float> ook(n);
    const std::size_t sym = static_cast<std::size_t>(fs / bauds[k]);
    double level = 0;
    bool on = false;
    for (std::size_t i = 0; i < n; ++i) {
      if (i % sym == 0) on = rnd() < 0.5;
      level += ((on ? 1.0 : 0.0) - level) / 60.0;
      ook[i] = static_cast<float>(level * std::sin(2 * kPi * 700.0 * static_cast<double>(i) / fs));
    }
    sc.addUsbAudio(scaled(ook, sig), fs, 20000 + 4000 * k - 700, 1.0);
  }
  sc.addNoiseInBand(20 * std::log10(sig) - 18, 2500, 5);
  const Run r = runPipeline(sc, kCentre);
  const std::string net = textOf(r, "CW", kCentre - 12000);
  std::printf("    net Morse: [%s]\n", net.c_str());
  CHECK(has(net, "853") && has(net, "RPT"));
  CHECK(textOf(r, "CW", kCentre + 6000, 300).empty());
  for (int k = 0; k < 3; ++k) CHECK(textOf(r, "CW", kCentre + 20000 + 4000 * k, 300).empty());
  for (const auto& d : r.decodes)
    if (d.freqHz - kCentre > 5000)
      std::printf("    unexpected: %s %.0f [%s]\n", d.decoder.c_str(), d.freqHz - kCentre, d.text.c_str());
}

TEST(worker_pool_runs_every_job_once) {
  for (int threads : {0, 1, 3}) {
    WorkerPool pool(threads);
    for (std::size_t n : {std::size_t(0), std::size_t(1), std::size_t(7), std::size_t(500)}) {
      std::vector<std::atomic<int>> hits(n);
      for (auto& h : hits) h = 0;
      for (int round = 0; round < 20; ++round) pool.run(n, [&](std::size_t i) { hits[i]++; });
      bool all = true;
      for (auto& h : hits) all = all && h == 20;
      CHECK(all);
    }
  }
  CHECK(WorkerPool::threadsFor(1) == 0 && WorkerPool::threadsFor(5) == 4 && WorkerPool::threadsFor(0) <= 16);
}

TEST(pipeline_decodes_nothing_in_noise_and_carriers) {
  const double rate = 250000;
  testing::IqScene sc(rate, 30);
  sc.addCarrier(5000, 0.01, 1, 29);
  sc.addCarrier(-9000, 0.003, 2, 9);
  sc.addNoiseInBand(-60, 2500, 3);
  // Centre chosen so that the 7074 kHz FT8 sub-band is decoded too.
  const Run r = runPipeline(sc, 7094000);
  for (const auto& d : r.decodes) std::printf("    unexpected decode %s: %s\n", d.decoder.c_str(), d.text.c_str());
  CHECK(r.decodes.empty());
  CHECK(r.emissions.size() == 2);
}

TEST(decoder_host_plans_ft8_bands_inside_the_bandwidth) {
  Channelizer ch(250000);
  DecoderHost::Config cfg;
  DecoderHost host(ch, cfg);
  host.setCentre(7074000 + 20000);
  const auto bands = host.ftxBands();
  // Within +-0.45 * 250 kHz of 7094 kHz: 7074 (FT8), 7047.5 (FT4) and
  // 7038.6 (WSPR).
  bool ft8 = false, ft4 = false, wspr = false;
  for (const auto& b : bands) {
    if (!b.ft4 && !b.wspr && b.dialHz == 7074000) ft8 = true;
    if (b.ft4 && b.dialHz == 7047500) ft4 = true;
    if (b.wspr && std::fabs(b.dialHz - 7038600) < 1) wspr = true;
  }
  CHECK(ft8 && ft4 && wspr);
  CHECK(bands.size() == 3);
  host.setCentre(9000000);
  CHECK(host.ftxBands().empty());
}

// Emissions left undecoded are counted for good, but not remembered one by
// one for as long as the program runs.
TEST(decoder_host_forgets_the_emissions_it_left) {
  Channelizer ch(250000);
  DecoderHost::Config cfg;
  DecoderHost host(ch, cfg);
  host.setCentre(9000000);
  std::size_t most = 0;
  for (int i = 1; i <= 5000; ++i) {
    host.ignore(static_cast<uint64_t>(i));
    Emission e;
    e.id = static_cast<uint64_t>(i);
    e.startUtc = 1.7e9 + i;
    e.endUtc = e.startUtc + 1;
    e.centreHz = 9000000;
    e.loHz = 8999900;
    e.hiHz = 9000100;
    e.ended = true;
    host.emissionEnded(e);
    most = std::max(most, host.usage().leftKept);
  }
  CHECK(host.usage().ignored == 5000);
  CHECK(most < 100);
}

TEST(decoder_host_candidates_follow_bandwidth) {
  auto has = [](const std::vector<std::string>& v, const char* n) {
    return std::find(v.begin(), v.end(), n) != v.end();
  };
  CHECK(has(DecoderHost::candidatesFor(40), "CW"));
  CHECK(has(DecoderHost::candidatesFor(40), "PSK31"));
  CHECK(has(DecoderHost::candidatesFor(40), "QPSK31"));
  CHECK(!has(DecoderHost::candidatesFor(40), "PSK125"));
  CHECK(has(DecoderHost::candidatesFor(150), "QPSK125"));
  CHECK(has(DecoderHost::candidatesFor(500), "PSK250"));
  CHECK(has(DecoderHost::candidatesFor(500), "QPSK500"));
  CHECK(has(DecoderHost::candidatesFor(1100), "PSK500"));
  // A session is ALE (two audio views) or not: no PSK where ALE starts.
  // (Akula's, the voice detector and the serial-modem recogniser listen to the first view of either kind
  // of session. The radiofax decoder listens to the second view of an ALE
  // session.)
  for (const auto& n : DecoderHost::candidatesFor(1300))
    CHECK(n.rfind("ALE", 0) == 0 || n == "Akula" || n == "FAX" || n == "SSTV" || n == "TIME" || n == "DRM" || n == "Voice" ||
          n == "Serial modem");
  // Voice is the pipeline's to find (VoiceFinder); its old recogniser is for
  // who chooses it.
  CHECK(!has(DecoderHost::candidatesFor(2400), "Voice") && DecoderHost::choosable("Voice") && DecoderHost::choosable("Voice LSB"));
  // Radiofax from 500 to 1900 Hz, HFDL from 1800 Hz.
  CHECK(has(DecoderHost::candidatesFor(900), "FAX") && has(DecoderHost::candidatesFor(1700), "FAX"));
  CHECK(!has(DecoderHost::candidatesFor(400), "FAX") && !has(DecoderHost::candidatesFor(2400), "FAX"));
  // DRM from 1300 Hz up, and alone beyond every other decoder.
  CHECK(has(DecoderHost::candidatesFor(2400), "DRM") && DecoderHost::candidatesFor(9000) == std::vector<std::string>{"DRM"});
  CHECK(has(DecoderHost::candidatesFor(2400), "HFDL") && !has(DecoderHost::candidatesFor(1500), "HFDL"));
  CHECK(DecoderHost::candidatesFor(1300).front() == "ALE 2G");
  CHECK(has(DecoderHost::candidatesFor(1150), "Akula") && has(DecoderHost::candidatesFor(1600), "Akula"));
  CHECK(!has(DecoderHost::candidatesFor(900), "Akula") && !has(DecoderHost::candidatesFor(2500), "Akula"));
  CHECK(has(DecoderHost::candidatesFor(300), "SITOR-B"));
  CHECK(has(DecoderHost::candidatesFor(600), "RTTY 50/450"));
  CHECK(has(DecoderHost::candidatesFor(2400), "ALE 2G"));
  CHECK(has(DecoderHost::candidatesFor(600), "CW"));  // a strong keyed tone measures wide
  CHECK(!has(DecoderHost::candidatesFor(900), "CW"));
  CHECK(DecoderHost::candidatesFor(8000) == std::vector<std::string>{"DRM"});
}

TEST(pipeline_retune_ends_emissions_and_keeps_decoding) {
  // PSK31 at +10 kHz; halfway through, the receiver retunes by 1 kHz, so
  // the signal moves in the IQ to +9 kHz. Text before and after the
  // retune comes out, from two emissions.
  const double rate = 62500;
  testing::IqScene a(rate, 16), b(rate, 16);
  psk::Modulator pm(12000, psk::Mode::Bpsk31, 1000);
  const auto t1 = pm.Transmission("CQ CQ de G4XYZ G4XYZ first part of the over k ");
  psk::Modulator pm2(12000, psk::Mode::Bpsk31, 1000);
  const auto t2 = pm2.Transmission("CQ CQ de G4XYZ G4XYZ second part of the over k ");
  a.addUsbAudio(scaled(t1, 0.003), 12000, 10000 - 1000, 1);
  b.addUsbAudio(scaled(t2, 0.003), 12000, 9000 - 1000, 1);
  a.addNoiseInBand(20 * std::log10(0.003) - 15, 2500, 1);
  b.addNoiseInBand(20 * std::log10(0.003) - 15, 2500, 2);
  const auto ia = a.render(), ib = b.render();

  Pipeline p;
  std::vector<DecodeEvent> d;
  int ended = 0;
  p.setDecodeCallback([&](const DecodeEvent& e) { d.push_back(e); });
  p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission&) { ended += k == Pipeline::EmissionEvent::Ended; });
  p.configure(rate, 7000000, kT0);
  const std::size_t block = 3125;
  for (std::size_t i = 0; i < ia.size() / 2; i += block) p.process(ia.data() + 2 * i, block, kT0 + static_cast<double>(i) / rate);
  p.configure(rate, 7001000, kT0 + 16);
  CHECK(ended == 1);
  for (std::size_t i = 0; i < ib.size() / 2; i += block)
    p.process(ib.data() + 2 * i, block, kT0 + 16 + static_cast<double>(i) / rate);
  p.flush();
  // The signal stays at 7010 kHz RF throughout.
  std::string before, after;
  for (const auto& e : d) {
    CHECK(std::fabs(e.freqHz - 7010000) < 50);
    (e.utc < kT0 + 16 ? before : after) += e.text + " ";
  }
  CHECK(has(before, "first part"));
  CHECK(has(after, "second part"));
}

TEST(pipeline_decodes_psk63_psk125_and_rtty_50_450) {
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 24);
  psk::Modulator p63(12000, psk::Mode::Bpsk63, 1000);
  sc.addUsbAudio(scaled(p63.Transmission("CQ CQ de PA3ABC PA3ABC psk63 test test k "), sig), 12000, 10000 - 1000, 1.0);
  psk::Modulator p125(12000, psk::Mode::Bpsk125, 1000);
  sc.addUsbAudio(scaled(p125.Transmission("CQ CQ de OH2XYZ OH2XYZ psk125 test test test k "), sig), 12000, -10000 - 1000, 1.0);
  navtex::SynthConfig rc;
  rc.sampleRate = 12000;
  rc.centreHz = 1500;
  rc.baud = 50;
  rc.shiftHz = 450;
  rc.phasingSeconds = 1;
  rc.leadSeconds = rc.tailSeconds = 0.5;
  const auto rtty = navtex::synthesizeRtty("WEATHER REPORT GERMAN BIGHT WEST 5 TO 6 SEA STATE 3", rc);
  sc.addUsbAudio(scaled(rtty.samples, sig), 12000, 20000 - 1500, 1.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 11);
  const Run r = runPipeline(sc, 7000000);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - 7000000, d.text.c_str());
  CHECK(has(textOf(r, "PSK63", 7010000), "PA3ABC"));
  CHECK(has(textOf(r, "PSK125", 6990000), "OH2XYZ"));
  CHECK(has(textOf(r, "RTTY 50/450", 7020000, 300), "GERMAN BIGHT"));
}

TEST(pipeline_decodes_qpsk_and_psk250_500) {
  // fldigi's other PSK modes, with its preamble and postamble (32 symbols
  // at 31.25 Bd, as long in time at the faster rates). The QPSK63 station
  // sends in the reverse sense of rotation (fldigi's "Reverse", or the
  // other sideband): the decoder finds it.
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 24);
  auto add = [&](psk::Mode mode, bool reversed, const std::string& text, double offsetHz) {
    psk::Modulator m(12000, mode, 1000, 0.0, reversed);
    const int fldigi = static_cast<int>(std::lround(32 * psk::BaudRate(mode) / 31.25));
    sc.addUsbAudio(scaled(m.Transmission(text, std::max(64, fldigi), std::max(32, fldigi)), sig), 12000, offsetHz - 1000, 1.0);
  };
  add(psk::Mode::Qpsk31, false, "CQ CQ de LZ1ABC LZ1ABC qpsk31 test k ", 8000);
  add(psk::Mode::Qpsk63, true, "CQ CQ de SP5XYZ SP5XYZ qpsk63 reverse test k ", -8000);
  add(psk::Mode::Bpsk250, false, "CQ CQ CQ de G4ABC G4ABC G4ABC psk250 test test test test k ", 16000);
  std::string long500;
  for (int i = 0; i < 4; ++i) long500 += "CQ CQ CQ de DL2XYZ DL2XYZ DL2XYZ qpsk500 test test test ";
  add(psk::Mode::Qpsk500, false, long500 + "k ", -16000);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 12);
  const Run r = runPipeline(sc, 7000000);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - 7000000, d.text.c_str());
  CHECK(has(textOf(r, "QPSK31", 7008000), "LZ1ABC"));
  CHECK(has(textOf(r, "QPSK63", 6992000), "SP5XYZ"));
  CHECK(has(textOf(r, "PSK250", 7016000, 200), "G4ABC"));
  CHECK(has(textOf(r, "QPSK500", 6984000, 300), "DL2XYZ"));
  // Each by its own decoder only.
  for (const auto& d : r.decodes) CHECK(d.decoder == "QPSK31" || d.decoder == "QPSK63" || d.decoder == "PSK250" || d.decoder == "QPSK500");
}

TEST(pipeline_decodes_3g_and_4g_ale) {
  // The NAVTEX plugin's 3G and 4G bursts through the IQ chain: a Deep WALE
  // link setup request, a 3G BW0 call, and a Fast WALE PDU sealed like
  // linking protection seals it (its CRC no longer matches), which must
  // come out as received intact, as sigidwiki's real samples do.
  namespace ale = navtex::ale;
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 12);
  ale::AleChannel ch;
  ch.sampleRate = 12000;
  const ale::WalePdu req = ale::waleLinkSetup(0, false, false, 1, 1, 0x1234, 0x5678, 0x00ff, 0);
  sc.addUsbAudio(scaled(ale::synthWale(true, {req}, ch).samples, sig), 12000, 8000 - 1800, 1.0);
  sc.addUsbAudio(scaled(ale::synthBw0(ale::leCall(12, 2, 5, 3), ch).samples, sig), 12000, -8000 - 1800, 3.0);
  ale::WalePdu sealed = req;
  sealed[10] ^= 0x5a;
  sc.addUsbAudio(scaled(ale::synthWale(false, {sealed}, ch).samples, sig), 12000, 16000 - 1800, 5.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 13);
  const Run r = runPipeline(sc, 7000000);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - 7000000, d.text.c_str());
  CHECK(has(textOf(r, "ALE 4G", 7008000, 300), "LSU_Req  1234 -> 5678"));
  CHECK(has(textOf(r, "ALE 3G", 6992000, 300), "LE_Call"));
  CHECK(has(textOf(r, "ALE 4G", 7016000, 300), "received intact"));
}

TEST(pipeline_keeps_a_markers_morse_speed) {
  // A marker with "decode only with CW" on a station that sends, pauses 18 s
  // (longer than the detector holds a keyed station) and sends again: both
  // read, and the speed its decoder learnt is reported for the marker.
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 60);
  morse::SynthConfig mc;
  mc.sampleRate = 12000;
  mc.toneHz = 1500;
  mc.wpm = 22;
  mc.seed = 8;
  const auto first = morse::synthesize("CQ CQ DE LZ1ABC LZ1ABC K", mc);
  mc.seed = 9;
  const auto second = morse::synthesize("OK1XYZ DE LZ1ABC 5NN TU K", mc);
  const double len = static_cast<double>(first.samples.size()) / 12000;
  sc.addUsbAudio(scaled(first.samples, sig), 12000, 6000 - 1500, 0.5);
  sc.addUsbAudio(scaled(second.samples, sig), 12000, 6000 - 1500, 0.5 + len + 18.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 31);
  Pipeline::Config cfg;
  auto rules = std::make_shared<std::vector<DecodeRule>>();
  rules->push_back({kCentre + 6000 - 1500, kCentre + 6000 + 1500, "CW", "m1", 0});
  cfg.decoders.rules = rules;
  std::vector<std::pair<std::string, double>> speeds;
  cfg.decoders.markerTiming = [&](const std::string& m, double wpm) { speeds.push_back({m, wpm}); };
  const Run r = runPipeline(sc, kCentre, 0.05, cfg);
  const std::string text = textOf(r, "CW", kCentre + 6000, 100);
  std::printf("    %s\n", text.c_str());
  for (const auto& [m, w] : speeds) std::printf("    marker %s: %.1f WPM\n", m.c_str(), w);
  // (The first letter after a pause longer than the detector's hold may be
  // lost: the new emission is reported a moment after the keying resumes.)
  CHECK(has(text, "LZ1ABC LZ1ABC") && has(text, "XYZ DE LZ1ABC 5NN"));
  CHECK(!speeds.empty() && speeds.front().first == "m1" && std::fabs(speeds.front().second - 22) < 4);
}

// A lock on a Morse station (the user's "Lock" on its emission): one decoder
// for good on the lock's frequency. The station sends, is silent for longer
// than any decoder is otherwise kept (kParkSeconds), and comes back with a
// message too short for a new decoder's gate ("R 5NN K"): the lock reads it,
// nothing between, every piece is the lock's, and its speed is reported.
TEST(pipeline_lock_reads_its_station_after_a_long_silence) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  const double pause = 100.0;
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 1500;
  mc.wpm = 22;
  mc.seed = 8;
  const auto first = morse::synthesize("CQ CQ DE LZ1ABC LZ1ABC K", mc);
  mc.seed = 9;
  const auto second = morse::synthesize("R 5NN K", mc);
  const double len1 = static_cast<double>(first.samples.size()) / fs, len2 = static_cast<double>(second.samples.size()) / fs;
  const double back = 1.0 + len1 + pause;
  testing::IqScene sc(rate, 128);  // (a length the scene's transforms take)
  CHECK(back + len2 + 3.0 < 128);
  sc.addUsbAudio(scaled(first.samples, sig), fs, 6000 - 1500, 1.0);
  sc.addUsbAudio(scaled(second.samples, sig), fs, 6000 - 1500, back);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 31);
  auto run = [&](bool locked, std::vector<std::pair<std::string, double>>* speeds) {
    Pipeline::Config cfg;
    if (locked) {
      cfg.decoders.locks = std::make_shared<std::vector<DecodeLock>>(std::vector<DecodeLock>{{"l1", kCentre + 6000, 0, "CW"}});
      cfg.decoders.lockTiming = [speeds](const std::string& l, double wpm) { speeds->push_back({l, wpm}); };
    }
    return runPipeline(sc, kCentre, 0.05, cfg);
  };
  std::vector<std::pair<std::string, double>> speeds;
  const Run r = run(true, &speeds);
  std::string text, between;
  bool allLocked = true, labelled = false;
  for (const auto& d : r.decodes) {
    if (std::fabs(d.freqHz - kCentre - 6000) > 200) continue;
    std::printf("    %.1f s %s [%s] lock %s\n", d.utc - kT0, d.decoder.c_str(), d.text.c_str(), d.lock.c_str());
    allLocked = allLocked && d.decoder == "CW" && d.lock == "l1";
    labelled = labelled || (d.first && d.emissionId != 0);
    text += d.text + " ";
    if (d.utc - kT0 > 1.0 + len1 + 6.0 && d.utc - kT0 < back - 1.0) between += d.text;
  }
  for (const auto& [l, w] : speeds) std::printf("    lock %s: %.1f WPM\n", l.c_str(), w);
  CHECK(has(text, "LZ1ABC LZ1ABC"));
  CHECK(has(text, "5NN"));
  CHECK(between.empty());
  CHECK(allLocked && labelled);
  CHECK(!speeds.empty() && speeds.front().first == "l1" && std::fabs(speeds.front().second - 22) < 4);
  // (Without the lock, a new decoder hears the short message: printed, for
  // comparison.)
  std::printf("    without the lock: [%s]\n", textOf(run(false, nullptr), "CW", kCentre + 6000, 200).c_str());
}

// A lock reads only emissions in its band: a Morse station 400 Hz away gets
// a session of its own and is read there, not by the lock.
TEST(pipeline_lock_leaves_what_is_not_in_its_band) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 1500;
  mc.wpm = 24;
  mc.seed = 3;
  const auto cq = morse::synthesize("CQ CQ DE DL2XYZ DL2XYZ PSE K", mc);
  testing::IqScene sc(rate, 20);
  sc.addUsbAudio(scaled(cq.samples, sig), fs, 6400 - 1500, 1.0);  // 400 Hz above the lock
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 5);
  Pipeline::Config cfg;
  cfg.decoders.locks = std::make_shared<std::vector<DecodeLock>>(std::vector<DecodeLock>{{"l1", kCentre + 6000, 0, "CW"}});
  const Run r = runPipeline(sc, kCentre, 0.05, cfg);
  std::string text;
  bool lockRead = false;
  for (const auto& d : r.decodes) {
    if (std::fabs(d.freqHz - kCentre - 6400) > 100) continue;
    text += d.text + " ";
    lockRead = lockRead || !d.lock.empty();
  }
  std::printf("    [%s]\n", text.c_str());
  CHECK(has(text, "DL2XYZ") && !lockRead);
}

TEST(pipeline_decodes_a_3g_burst_over_a_morse_station) {
  // A 3G BW0 call over a Morse station inside its band (the wiki's real
  // burst lay over a narrower signal): it was absorbed into the carrier's
  // emission for a moment and never decoded. A burst is an emission of its
  // own; the station's emission goes on.
  namespace ale = navtex::ale;
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 32);
  ale::AleChannel ch;
  ch.sampleRate = 12000;
  // A Morse station already read (its decoder won) at the burst's 1500 Hz.
  morse::SynthConfig mc;
  mc.sampleRate = 12000;
  mc.toneHz = 1500;
  mc.amplitude = 0.5;
  mc.wpm = 20;
  mc.seed = 5;
  sc.addUsbAudio(scaled(morse::synthesize("CQ CQ DE LZ1ABC LZ1ABC K CQ CQ DE LZ1ABC LZ1ABC K", mc).samples, sig), 12000, -8000 - 1800, 0.2);
  sc.addUsbAudio(scaled(ale::synthBw0(ale::leCall(12, 2, 5, 3), ch).samples, sig), 12000, -8000 - 1800, 8.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 17);
  const Run r = runPipeline(sc, 7000000);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - 7000000, d.text.c_str());
  CHECK(has(textOf(r, "ALE 3G", 6992000, 300), "LE_Call"));
  CHECK(has(textOf(r, "CW", 6991700, 100), "LZ1ABC"));
}

TEST(pipeline_decodes_ft8_and_ft4_with_the_clock_seconds_off) {
  // A PC without internet has a clock seconds off, and the IQ arrives late:
  // a real recording had every FT8 signal 4.5 s after the slot start by its
  // clock (none decoded before the slots got margins). Here: FT8 4.5 s late
  // and 4 s early, FT4 2.3 s late. Each decoded once, at its real time.
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 50);
  sc.addUsbAudio(scaled(testing::ftxAudio("CQ K1ABC FN42", 1200, false), sig * 0.3), 12000, 14074000 - kCentre, 15 + 0.5 + 4.0);
  sc.addUsbAudio(scaled(testing::ftxAudio("CQ W2XYZ EM10", 1600, false), sig * 0.3), 12000, 14074000 - kCentre, 30 + 0.5 - 4.5);
  sc.addUsbAudio(scaled(testing::ftxAudio("CQ DL1ABC JO62", 1000, true), sig * 0.3), 12000, 14080000 - kCentre, 7.5 + 0.5 + 1.8);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 21);
  const Run r = runPipeline(sc, kCentre);
  auto count = [&](const char* decoder, const char* text, double startS) {
    int n = 0;
    for (const auto& d : r.decodes) {
      if (d.decoder != decoder || d.text != text) continue;
      ++n;
      if (std::fabs(d.utc - (kT0 + startS)) > 0.3) std::printf("    %s at %+.2f s, sent at %.2f s\n", text, d.utc - kT0, startS);
      CHECK(std::fabs(d.utc - (kT0 + startS)) < 0.3);
    }
    return n;
  };
  CHECK(count("FT8", "CQ K1ABC FN42", 19.5) == 1);
  CHECK(count("FT8", "CQ W2XYZ EM10", 26.0) == 1);
  CHECK(count("FT4", "CQ DL1ABC JO62", 9.8) == 1);
}

TEST(ftx_decoder_stops_at_50_messages_per_slot) {
  // A busy band: 60 FT8 signals in one slot. ft8_lib's demo loop, which the
  // decoder follows, used to spin forever on the 51st different message.
  std::vector<float> slot(15 * 12000, 0.0f);
  for (int i = 0; i < 60; ++i) {
    char msg[32];
    std::snprintf(msg, sizeof(msg), "CQ K%dA%c%c FN42", i % 10, 'A' + (i / 10) % 26, 'A' + i % 26);
    const auto a = testing::ftxAudio(msg, 100 + 45.0 * i, false);
    for (std::size_t j = 0; j < a.size(); ++j) slot[6000 + j] += 0.02f * a[j];
  }
  FtxDecoder d(false);
  const auto m = d.decodeSlot(slot.data(), slot.size());
  CHECK(m.size() == 50);
}

TEST(pipeline_decodes_nothing_from_signals_of_other_modes) {
  // Signals of modes no decoder here handles, carrying random data: FSK at
  // several baud rates and shifts, BPSK without Varicode, random keying,
  // 8-FSK and 16-FSK. None may come out as text. (Before the text
  // plausibility gate and onset grouping: 40 to 80 false "CW", "PSK63" and
  // "RTTY" decodes in a scene like this.)
  const double rate = 250000, sig = 0.003;
  testing::IqScene sc(rate, 30);
  uint32_t seed = 7;
  auto rnd = [&] {
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
  };
  double off = -100000;
  const std::pair<double, double> fsks[] = {{50, 1000}, {75, 850}, {100, 170}, {200, 1000}, {45.45, 170}, {50, 450}};
  for (const auto& f : fsks) {
    std::vector<bool> bits(static_cast<std::size_t>(f.first * 24));
    for (std::size_t i = 0; i < bits.size(); ++i) bits[i] = rnd() & 1;
    navtex::SynthConfig c;
    c.sampleRate = 12000;
    c.centreHz = 1500;
    c.baud = f.first;
    c.shiftHz = f.second;
    c.leadSeconds = c.tailSeconds = 0.2;
    sc.addUsbAudio(scaled(navtex::synthesizeBits(bits, c).samples, sig), 12000, off - 1500, 2.0);
    off += 12000;
  }
  for (auto m : {psk::Mode::Bpsk31, psk::Mode::Bpsk63}) {
    psk::Modulator pm(12000, m, 1500);
    std::vector<float> a;
    pm.Idle(32, a);
    for (int i = 0; i < 1500; ++i) pm.Bit(rnd() & 1, a);
    sc.addUsbAudio(scaled(a, sig), 12000, off - 1500, 2.0);
    off += 12000;
  }
  {
    std::vector<float> a(12000 * 24);
    bool on = false;
    std::size_t next = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (i >= next) {
        on = rnd() & 1;
        next = i + 720 * (1 + rnd() % 3);
      }
      a[i] = on ? static_cast<float>(std::sin(2 * kPi * 1500.0 * static_cast<double>(i) / 12000.0)) : 0.0f;
    }
    sc.addUsbAudio(scaled(a, sig), 12000, off - 1500, 2.0);
    off += 12000;
  }
  for (const auto& [baud, spacing, tones] : {std::tuple<double, double, int>{125, 250, 8}, {15.625, 15.625, 16}}) {
    std::vector<float> a(12000 * 24);
    double ph = 0;
    const auto sps = static_cast<std::size_t>(12000 / baud);
    int tone = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (i % sps == 0) tone = static_cast<int>(rnd() % static_cast<uint32_t>(tones));
      ph += 2 * kPi * (1500 - spacing * (tones - 1) / 2 + spacing * tone) / 12000;
      a[i] = static_cast<float>(std::sin(ph));
    }
    sc.addUsbAudio(scaled(a, sig), 12000, off - 1500, 2.0);
    off += 12000;
  }
  sc.addNoiseInBand(20 * std::log10(sig) - 20, 2500, 12);
  const Run r = runPipeline(sc, 7100000);
  // (The telegraphs are named as such, with their rates, and the eight tones of
  // 125 Bd, 250 Hz apart, as ALE's, whose waveform they are: nothing is read.)
  int telegraphs = 0, others = 0;
  for (const auto& d : r.decodes) {
    const double at = d.freqHz - 7100000;
    bool right = false;
    for (std::size_t i = 0; i < std::size(fsks); ++i) {
      char want[32];
      std::snprintf(want, sizeof want, "F1B %.4g Bd", fsks[i].first);
      right = right || (d.decoder == "F1B" && std::fabs(at + 100000 - 12000.0 * static_cast<double>(i)) < 60 && has(d.text, want));
    }
    const bool ale = d.decoder == "ALE 2G" && std::fabs(at + 100000 - 12000.0 * 9) < 60 && has(d.text, "could not be read");
    if (ale) continue;
    right ? ++telegraphs : ++others;
    if (!right) std::printf("    false decode %s at %+.0f Hz: %s\n", d.decoder.c_str(), at, d.text.c_str());
  }
  CHECK(others == 0 && telegraphs >= 5);
  CHECK(r.emissions.size() >= 10);
}

TEST(pipeline_decodes_weak_ale_and_strong_cw) {
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 24);
  // ALE 2G at 6 dB SNR: its 8 tones show as pieces that must be grouped.
  navtex::ale::AleChannel ac;
  ac.sampleRate = 12000;
  ac.leadSeconds = ac.tailSeconds = 0.1;
  const auto ale = navtex::ale::synth2g(navtex::ale::ale2gCall("K1ABC", "W2XYZ", 12), ac);
  sc.addUsbAudio(scaled(ale.samples, sig), 12000, -10000 - 1625, 2.0);
  // CW 30 dB above the ALE: its detected band is wide, its occupied band not.
  morse::SynthConfig mc;
  mc.sampleRate = 12000;
  mc.toneHz = 700;
  mc.wpm = 22;
  const auto cw = morse::synthesize("CQ CQ DE DL1ABC DL1ABC K   TEST 599 73", mc);
  sc.addUsbAudio(scaled(cw.samples, sig * 31.6), 12000, 12000 - 700, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 6, 2500, 21);
  const Run r = runPipeline(sc, 7000000);
  CHECK(has(textOf(r, "ALE 2G", 6990000, 300), "TO K1ABC"));
  // The whole call from its second word on (the first may be lost while
  // the emission is confirmed).
  CHECK(has(textOf(r, "CW", 7012000), "DE DL1ABC"));
}

TEST(pipeline_keeps_long_runs_without_spaces) {
  // Text is published in pieces of up to 64 characters; a piece cut inside
  // a word must not lose the character it was cut at. PSK125 sends ~30
  // characters a second, so 64 pile up before the 3 s flush.
  testing::IqScene sc(62500, 16);
  std::string run;
  for (int i = 0; i < 12; ++i) run += "0123456789";
  psk::Modulator pm(12000, psk::Mode::Bpsk125, 1500);
  const auto a = pm.Transmission("CQ CQ de OH2XYZ OH2XYZ pse k " + run + " de OH2XYZ k ");
  sc.addUsbAudio(scaled(a, 0.003), 12000, 10000 - 1500, 1.0);
  sc.addNoiseInBand(20 * std::log10(0.003) - 20, 2500, 3);
  const Run r = runPipeline(sc, 7000000);
  std::string joined;
  for (const auto& d : r.decodes)
    for (char c : d.text)
      if (c != ' ') joined += c;
  CHECK(has(joined, run));
}

TEST(pipeline_takes_a_noise_rise_at_once) {
  // The noise gets 6 dB stronger from one block to the next (a gain change):
  // no emissions. (Before: about 30 false ones while the floor caught up.)
  const double rate = 250000;
  testing::IqScene quiet(rate, 8), loud(rate, 8);
  quiet.addNoiseInBand(-66, 2500, 1);
  loud.addNoiseInBand(-60, 2500, 2);
  const auto a = quiet.render(), b = loud.render();
  Pipeline p;
  int emissions = 0;
  p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission&) { emissions += k == Pipeline::EmissionEvent::Started; });
  p.configure(rate, 7000000, kT0);
  const std::size_t block = 12500;
  for (std::size_t i = 0; i < a.size() / 2; i += block) p.process(a.data() + 2 * i, block, kT0 + static_cast<double>(i) / rate);
  for (std::size_t i = 0; i < b.size() / 2; i += block)
    p.process(b.data() + 2 * i, block, kT0 + 8 + static_cast<double>(i) / rate);
  p.flush();
  CHECK(emissions == 0);
}

TEST(text_gate_on_real_decodes) {
  // Text decoded from sigidwiki's samples (tools/sigidwiki_bench.py).
  // Morse from real contests and QSOs reads as traffic...
  CHECK(looksLikeTraffic("IQ DK1AX DK1AX TEST RW1A LNT 14 TU DTA1AX SM7GIB * 5NN 15 "));
  CHECK(looksLikeTraffic("CQ OMCQ UA2F UA2F TEST C Q OM6*AAJ E 9A39DD 5NN 1Q 9A3XV Q3XV TEST "));
  CHECK(looksLikeTraffic("CQ TEST DJ0MDR DJ0MDR OK7M @M 5C TOC DL_M SM7GNB TEST "));
  CHECK(looksLikeTraffic("RA8CB RA8CB de RL2D Good morning Victor RST 599 599 name Vladimir "));
  CHECK(looksLikeTraffic("CQ  SARTG  SP2CHY  SP2CHY  CQ  TEST  SP2CHB  SP2CHY  K "));
  CHECK(looksLikeTraffic("HE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 12 "));
  CHECK(looksLikeTraffic("38271 59302 11847 92035 66120 40917 "));  // coded groups
  CHECK(looksLikeTraffic("K7RTA V2BQ4 HZ8XD 5FG2K 0PRT1 AQ9ZM "));  // mixed groups of five
  CHECK(looksLikeTraffic("EA8A TO M 8A TEST HA8A HA8A TEST IA8A HA8A TEST "));  // contest calls, repeated
  // A contest caller's whole exchange: its call twice and the report, run
  // into the serial number (a user's 40 m recording of 2026-11-29); and a
  // run station's CQ, mostly short characters.
  CHECK(looksLikeTraffic("3 N IP9M T IPG IPM IP9M IP9M 5NN15 TN E A "));
  CHECK(looksLikeTraffic("CQ II1X TEST CQ II1X TEST CQ II1X "));
  // "ENN" (5NN made shorter) counts, but is no strong word: noise makes it.
  CHECK(!looksLikeTraffic("ENN E T N A ENN E T TE N "));
  // Naval Morse: a station's five-figure groups in one short emission, and
  // a call-up with its procedure words (a user's recordings of 2026-12-01).
  CHECK(looksLikeTraffic("D599 25785 30547 03674 32261 "));
  CHECK(looksLikeTraffic("VVV RMX RMXRMX DE UCTA5 UCT S QSA ? "));
  CHECK(!looksLikeTraffic("25785 30547 T E "));
  CHECK(!looksLikeTraffic("AKOWGG/RWA O/9M ABNQ3XA,EMFEBNY TRA AGG JK5DANCCY7C5AHA T N "));
  // A call read clean in four words (a user's recording), and what is not.
  CHECK(looksLikeTraffic("CQ F4AIF F4AIF TEST "));
  CHECK(looksLikeTraffic("F4AIF F4AIF TEST "));
  CHECK(!looksLikeTraffic("CQ F4AIF TEST "));
  CHECK(!looksLikeTraffic("F4AIF F4AIF TU "));
  CHECK(!looksLikeTraffic("CQ F4AIF F4AIF XQZT "));
  // Five-figure groups with a misread figure, then the station's short
  // procedure words (a user's 5066 kHz recording): Morse on a keyed tone.
  CHECK(looksLikeKeyedText("4A M02 40862 57046 0TO616 53874 22636 26122 7432WA W M 02IA "));
  CHECK(looksLikeKeyedText("53874 22636 26122 7432WA W M 02IA N Y W KTE R 853 K E E "));
  // Without the groups, such words are what random keying makes.
  CHECK(!looksLikeKeyedText("4A M02 0TO616 7432WA W M 02IA N Y W KTE R 853 K E E "));
  CHECK(!looksLikeKeyedText("53874 22636 7432WA W M 02IA N Y W KTE R 853 K E E "));
  // ... a THROB signal through the Morse decoder does not, though "ET1N"
  // and "OR1N" are shaped like callsigns.
  CHECK(!looksLikeTraffic("NO0EO9<AR>ET1N@O*H5HEYN\"O<HH>INT <HH>ENTTLFZ0ND8TOTNOH;OR1N/TNT ETNO1N45MTTTTOHV "));
  CHECK(!looksLikeTraffic("ET1N OR1N AR TNT INT HH O E T "));
}

TEST(pipeline_decodes_rtty_at_measured_rate_and_shift) {
  // RTTY 75 Bd / 850 Hz and 50 Bd / 85 Hz: no fixed candidate covers them;
  // the measured shift and rate start the right decoders.
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 30);
  auto rtty = [&](double baud, double shift, const char* text) {
    navtex::SynthConfig rc;
    rc.sampleRate = 12000;
    rc.centreHz = 1500;
    rc.baud = baud;
    rc.shiftHz = shift;
    rc.phasingSeconds = 1;
    rc.leadSeconds = rc.tailSeconds = 0.5;
    return scaled(navtex::synthesizeRtty(text, rc).samples, sig);
  };
  sc.addUsbAudio(rtty(75, 850, "CQ CQ DE DL1ABC DL1ABC TEST RTTY 75 BAUD 850 HZ SHIFT CQ CQ DE DL1ABC DL1ABC K "), 12000,
                 15000 - 1500, 1.0);
  sc.addUsbAudio(rtty(50, 85, "CQ CQ DE OH2XYZ OH2XYZ TEST RTTY 50 BAUD 85 HZ SHIFT CQ CQ DE OH2XYZ OH2XYZ K "), 12000,
                 -15000 - 1500, 1.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 12);
  const Run r = runPipeline(sc, 7000000);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - 7000000, d.text.c_str());
  for (const auto& [id, f] : r.features) std::printf("    features %llu: %s\n", static_cast<unsigned long long>(id), f.summary().c_str());
  CHECK(has(textOf(r, "RTTY 75/850", 7015000, 300), "DL1ABC"));
  CHECK(has(textOf(r, "RTTY 50/85", 6985000, 300), "OH2XYZ"));
  int fsk = 0;
  for (const auto& [id, f] : r.features) fsk += f.modulation == "FSK" ? 1 : 0;
  CHECK(fsk >= 2);
}

TEST(pipeline_uses_a_frequency_list) {
  // Two FSK emissions on listed frequencies. On 8414.5 kHz (GMDSS DSC, built
  // in) 100 Bd / 170 Hz that is not NAVTEX: DSC-HF goes first among the
  // modes it is consistent with, marked as listed (without the list,
  // NAVTEX / SITOR-B, the documented one, comes first). On a frequency a
  // user's list gives as "RTTY 75/850", that decoder is in from the start.
  const double rate = 62500, sig = 0.003, centre = 8400000;
  testing::IqScene sc(rate, 30);
  navtex::SynthConfig rc;
  rc.sampleRate = 12000;
  rc.centreHz = 1500;
  rc.baud = 75;
  rc.shiftHz = 850;
  rc.phasingSeconds = 1;
  rc.leadSeconds = rc.tailSeconds = 0.5;
  sc.addUsbAudio(scaled(navtex::synthesizeRtty("CQ CQ DE DL1ABC DL1ABC TEST RTTY 75 BAUD 850 HZ SHIFT CQ CQ DE DL1ABC K ", rc).samples, sig),
                 12000, -12000 - 1500, 1.0);
  // Random 100 Bd / 170 Hz FSK.
  std::vector<float> fsk(12000 * 20);
  uint32_t lfsr = 0xACE1u;
  double ph = 0;
  for (std::size_t i = 0; i < fsk.size(); ++i) {
    if (i % 120 == 0) lfsr = lfsr * 1664525u + 1013904223u;
    ph += 2 * kPi * (1500.0 + ((lfsr >> 16) & 1 ? 85.0 : -85.0)) / 12000.0;
    fsk[i] = static_cast<float>(std::sin(ph));
  }
  sc.addUsbAudio(scaled(fsk, sig), 12000, 14500 - 1500, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 12);
  Pipeline::Config cfg;
  auto list = FrequencyList::builtin();
  CHECK(list->addText("8388.0;Somewhere Meteo RTTY 75/850", "user.csv") == 1);
  cfg.decoders.frequencies = list;
  const Run r = runPipeline(sc, centre, 0.05, cfg);
  CHECK(has(textOf(r, "RTTY 75/850", centre - 12000, 300), "DL1ABC"));
  bool dscFirst = false, rttyListed = false;
  for (const auto& [id, f] : r.features) {
    if (!f.valid) continue;  // (listed only: an emission never measured)
    for (const auto& l : f.listed) rttyListed = rttyListed || (l.source == "user.csv" && l.mode == "RTTY (other rates and shifts)");
    if (!f.listed.empty() && f.listed[0].source == "ITU")
      dscFirst = dscFirst || (!f.consistent.empty() && f.consistent[0].mode == "DSC-HF" && f.consistent[0].listed &&
                              f.json().find("\"listed\":[{\"khz\":8414.500,\"label\":\"GMDSS DSC distress and safety\"") != std::string::npos);
  }
  CHECK(dscFirst);
  CHECK(rttyListed);
  // Without a list: nothing listed, NAVTEX / SITOR-B first as before.
  const Run plain = runPipeline(sc, centre);
  bool navtexFirst = false, anyListed = false;
  for (const auto& [id, f] : plain.features) {
    anyListed = anyListed || !f.listed.empty();
    navtexFirst = navtexFirst || (!f.consistent.empty() && f.consistent[0].mode == "NAVTEX / SITOR-B");
  }
  CHECK(navtexFirst && !anyListed);
}

TEST(pipeline_decodes_dsc) {
  // A DSC test call on 8414.5 kHz: decoded, the emission labelled DSC.
  const double rate = 62500, sig = 0.003, centre = 8400000;
  testing::IqScene sc(rate, 16);
  const std::vector<int> call = {120, 23, 1, 45, 0, 0, 108, 0, 21, 91, 0, 0, 118, 126, 126, 126, 126, 126, 126, 126, 122};
  std::vector<float> a;
  double ph = 0;
  for (bool b : dscSequence(call))
    for (int i = 0; i < 120; ++i) {
      ph += 2 * kPi * (1500.0 + (b ? 85.0 : -85.0)) / 12000.0;
      a.push_back(static_cast<float>(std::sin(ph)));
    }
  sc.addUsbAudio(scaled(a, sig), 12000, 14500 - 1500, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 12);
  const Run r = runPipeline(sc, centre);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - centre, d.text.c_str());
  CHECK(has(textOf(r, "DSC", centre + 14500, 300), "selective call to 230145000, safety from 002191000, test"));
  bool labelled = false;
  for (const auto& [id, label] : r.labels) labelled = labelled || label == "DSC";
  CHECK(labelled);
}

TEST(pipeline_recognises_an_akula_burst) {
  // A burst built like Akula's (reversals, sync group, random words, end
  // group; 500 Bd on a 1000 Hz shift, about 2 s): recognised by its groups.
  // The same keying with random bits throughout: not.
  const double rate = 62500, sig = 0.003, centre = 9200000;
  auto burst = [&](bool groups, uint32_t seed) {
    std::vector<bool> bits;
    for (int i = 0; i < 120; ++i) bits.push_back(i % 2 == 0);
    for (int i = 0; i < 6; ++i) bits.push_back(false);
    std::mt19937 rng(seed);
    if (groups) {
      for (bool b : akulaSync()) bits.push_back(b);
    } else {
      for (int i = 0; i < 36; ++i) bits.push_back(rng() % 2);
    }
    for (int i = 0; i < 150 * 6; ++i) bits.push_back(rng() % 2);
    if (groups) {
      for (bool b : akulaEnd()) bits.push_back(b);
    } else {
      for (int i = 0; i < 30; ++i) bits.push_back(rng() % 2);
    }
    for (int i = 0; i < 12; ++i) bits.push_back(rng() % 2);
    std::vector<float> a;
    double ph = 0;
    for (bool b : bits)
      for (int i = 0; i < 24; ++i) {
        ph += 2 * kPi * (1500.0 + (b ? 500.0 : -500.0)) / 12000.0;
        a.push_back(static_cast<float>(std::sin(ph)));
      }
    return scaled(a, sig);
  };
  testing::IqScene sc(rate, 16);
  sc.addUsbAudio(burst(true, 1), 12000, 12000 - 1500, 2.0);
  sc.addUsbAudio(burst(true, 2), 12000, 12000 - 1500, 6.0);
  sc.addUsbAudio(burst(false, 3), 12000, -12000 - 1500, 4.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 12);
  const Run r = runPipeline(sc, centre);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - centre, d.text.c_str());
  int found = 0;
  for (const auto& d : r.decodes)
    found += d.decoder == "Akula" && std::fabs(d.freqHz - (centre + 12000)) < 400 &&
             has(d.text, "sync and end groups, 155 six-bit words");
  CHECK(found == 2);
  CHECK(textOf(r, "Akula", centre - 12000, 1500).empty());
}

TEST(pipeline_recognises_the_t600_code) {
  // 50 Bd on a 200 Hz shift: once in 7-bit words of four ones (T-600's
  // code), once in random bits. Only the first is recognised.
  const double rate = 62500, sig = 0.003, centre = 9000000;
  auto keyed = [&](bool code, uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<bool> bits;
    while (bits.size() < 50 * 24) {
      if (!code) {
        bits.push_back(rng() & 1);
        continue;
      }
      std::vector<bool> word(7, false);
      for (int k = 0; k < 4;) {
        const std::size_t at = rng() % 7;
        if (!word[at]) word[at] = true, ++k;
      }
      bits.insert(bits.end(), word.begin(), word.end());
    }
    std::vector<float> a;
    double ph = 0;
    for (bool b : bits)
      for (int i = 0; i < 240; ++i) {
        ph += 2 * kPi * (1500.0 + (b ? 100.0 : -100.0)) / 12000.0;
        a.push_back(static_cast<float>(std::sin(ph)));
      }
    return scaled(a, sig);
  };
  testing::IqScene sc(rate, 30);
  sc.addUsbAudio(keyed(true, 1), 12000, 12000 - 1500, 2.0);
  sc.addUsbAudio(keyed(false, 2), 12000, -12000 - 1500, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 12);
  const Run r = runPipeline(sc, centre);
  for (const auto& d : r.decodes) std::printf("    %s %+.0f: %s\n", d.decoder.c_str(), d.freqHz - centre, d.text.c_str());
  CHECK(has(textOf(r, "4:3 code", centre + 12000, 300), "7-bit words of constant weight 4:3"));
  CHECK(textOf(r, "4:3 code", centre - 12000, 300).empty());
}

TEST(sstv_header_is_heard_whenever_it_comes) {
  // The header that names the mode is a single tone for its first 0.6 s: the
  // session begins as a narrow one, and starts over when the picture makes
  // the emission wide. Robot 36 is named by its header only, whatever moment
  // of the detector's frame (128 ms) it falls on.
  const auto part = testing::demoScene()[0];
  for (const std::size_t from : {std::size_t{0}, std::size_t{2604}, std::size_t{5208}}) {
    Pipeline p(Pipeline::Config{});
    int named = 0;
    p.setDecodeCallback([&](const DecodeEvent& d) { named += d.decoder == "SSTV" && d.text.find("Robot 36 (from its header)") != std::string::npos; });
    p.configure(part.sampleRate, part.centreHz, kT0);
    const std::size_t block = 3125, end = from + 8 * 62500;
    for (std::size_t i = from; i < end; i += block) {
      p.process(part.iq.data() + 2 * i, std::min(block, end - i), kT0 + static_cast<double>(i - from) / part.sampleRate);
      p.poll();
    }
    p.flush();
    CHECK(named == 1);
  }
}

TEST(demo_band_is_found_and_decoded) {
  // The demo's two parts through the pipeline: every decoded mode decodes,
  // and the signals built like military systems are recognised or measured.
  // (Decoders by the names their decodes carry.)
  const auto parts = testing::demoScene();
  CHECK(parts.size() == 2);
  std::set<std::string> labels;
  bool framed = false;
  std::vector<std::string> hfdl;
  std::vector<std::shared_ptr<const FaxImage>> pictures;
  for (const auto& part : parts) {
    CHECK(part.sampleRate == 62500 && part.iq.size() > 2 * 40 * 62500);
    CHECK(std::fmod(static_cast<double>(part.iq.size() / 2) / part.sampleRate, 15.0) == 0.0);  // whole FT8 slots
    // With the demo's frequency list, as the program runs it: the HFDL
    // channel it names is decoded all the time.
    Pipeline::Config cfg;
    auto list = FrequencyList::builtin();
    list->addText(testing::demoFrequencyList(), "demo");
    cfg.decoders.frequencies = list;
    Pipeline p(cfg);
    p.setDecodeCallback([&](const DecodeEvent& d) {
      labels.insert(d.decoder);
      if (d.decoder == "HFDL") hfdl.push_back(d.text);
      if (d.image) pictures.push_back(d.image);
    });
    p.setFeaturesCallback([&](uint64_t, const EmissionFeatures& f) { framed = framed || std::fabs(f.frameMs - 106.67) < 1; });
    p.configure(part.sampleRate, part.centreHz, kT0);
    const std::size_t block = 3125;
    for (std::size_t i = 0; i < part.iq.size() / 2; i += block) {
      const std::size_t n = std::min(block, part.iq.size() / 2 - i);
      p.process(part.iq.data() + 2 * i, n, kT0 + static_cast<double>(i) / part.sampleRate);
      p.poll();
    }
    p.flush();
  }
  for (const char* want : {"NAVTEX", "RTTY 45.45/170", "CW", "PSK31", "ALE 2G", "FT8", "FT4", "DSC", "HFDL", "FAX", "SSTV", "Akula", "4:3 code",
                           "STANAG 4285"}) {
    if (!labels.count(want)) std::printf("    missing: %s\n", want);
    CHECK(labels.count(want) == 1);
  }
  CHECK(framed);
  // Both squitters and the log-on, once each.
  CHECK(hfdl.size() == 3);
  bool logon = false;
  for (const auto& t : hfdl) logon = logon || t.find("log-on request, aircraft address 4CA1F3 (1200 bit/s)") != std::string::npos;
  CHECK(logon);
  // The SSTV picture and the fax: one each, the fax's line start found
  // from the phasing lines.
  CHECK(pictures.size() == 2);
  if (pictures.size() == 2) {
    const FaxImage& tv = *pictures[0];
    CHECK(tv.colour && tv.what == "Robot 36" && tv.width == 320 && tv.height == 240);
    // The second colour bar is yellow, the sixth red.
    const uint8_t* yellow = tv.grey.data() + (100 * 320 + 60) * 3;
    const uint8_t* red = tv.grey.data() + (100 * 320 + 220) * 3;
    std::printf("    SSTV bars: yellow %d %d %d, red %d %d %d\n", yellow[0], yellow[1], yellow[2], red[0], red[1], red[2]);
    CHECK(yellow[0] > 180 && yellow[1] > 180 && yellow[2] < 80 && red[0] > 180 && red[1] < 80 && red[2] < 80);
    const FaxImage& im = *pictures[1];
    std::printf("    fax picture %dx%d, %d lpm, phased %d\n", im.width, im.height, im.linesPerMinute, im.phased);
    CHECK(im.width == 1810 && im.height >= 60 && im.linesPerMinute == 120 && im.phased);
  }
  CHECK(testing::demoFrequencyList().find("8390.0 STANAG 4285") != std::string::npos);
}

// More Morse stations than sessions, as on a contest band: the band service
// gives each a Morse decoder of its own beyond maxSessions (the user's 40 m
// recordings of 2026-11-29 had more stations on the air than sessions, and
// a quarter of the strong ones' pieces never got one).
TEST(pipeline_decodes_more_morse_stations_than_sessions) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  const int secs = 40;
  testing::IqScene sc(rate, secs);
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 700;
  mc.wpm = 28;
  const char* calls[] = {"DL1ABC", "OK1XYZ", "HA8QQ", "LZ2KV", "SP9NN", "UR5ZZ"};
  // (Clear of the FT8 and FT4 sub-bands at 14074 and 14080 kHz, which are
  // decoded as such.)
  const double offsets[] = {-24000, -17000, -10000, 6000, 13000, 20000};
  for (int k = 0; k < 6; ++k) {
    const std::string text = std::string("CQ TEST ") + calls[k] + " " + calls[k] + " TEST   CQ TEST " + calls[k] + " " +
                             calls[k] + " TEST   CQ TEST " + calls[k] + " " + calls[k] + " TEST";
    sc.addUsbAudio(scaled(morse::synthesize(text, mc).samples, sig), fs, offsets[k] - 700, 1.0 + 0.3 * k);
  }
  sc.addNoiseInBand(20 * std::log10(sig) - 20, 2500, 7);
  Pipeline::Config cfg;
  cfg.decoders.maxSessions = 2;
  const Run r = runPipeline(sc, kCentre, 0.05, cfg);
  for (int k = 0; k < 6; ++k) {
    const std::string t = textOf(r, "CW", kCentre + offsets[k]);
    std::printf("    %s: [%s]\n", calls[k], t.c_str());
    CHECK(has(t, calls[k]) && has(t, "TEST"));
  }
}

// A station's transmission broken by its pauses into emissions: the first
// too short for its Morse decoder to pass alone ("CQ TEST"), the decoder
// carried on in the next one, where it passes. The first emission gets its
// own text then, as its identification, not only the one it passed in.
TEST(pipeline_labels_every_piece_of_a_morse_station) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  const int secs = 40;
  testing::IqScene sc(rate, secs);
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 700;
  mc.wpm = 25;
  sc.addUsbAudio(scaled(morse::synthesize("CQ TEST", mc).samples, sig), fs, 5000 - 700, 1.0);
  sc.addUsbAudio(scaled(morse::synthesize("DL1ABC DL1ABC TEST DL1ABC 5NN 15 TU DL1ABC TEST", mc).samples, sig), fs, 5000 - 700, 12.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 20, 2500, 9);
  const Run r = runPipeline(sc, kCentre);
  std::map<uint64_t, std::string> byEmission;
  for (const auto& d : r.decodes)
    if (d.decoder == "CW" && std::fabs(d.freqHz - kCentre - 5000) < 100) byEmission[d.emissionId] += d.text + " ";
  for (const auto& [id, t] : byEmission) std::printf("    emission %llu: [%s]\n", static_cast<unsigned long long>(id), t.c_str());
  // Two emissions, each with text: the first holds "CQ TEST".
  CHECK(byEmission.size() >= 2);
  bool first = false;
  for (const auto& [id, t] : byEmission) first = first || (has(t, "CQ") && has(t, "TEST") && !has(t, "DL1ABC"));
  CHECK(first);
  CHECK(has(textOf(r, "CW", kCentre + 5000), "DL1ABC"));
}

// A weak station sending letter groups with Cyrillic letters in them (as on a
// user's recording of 2026-12-14, 5066 kHz): no word in it is known, its
// timing alone says that it is Morse; and its letters of two bytes (UTF-8)
// come out whole.
TEST(pipeline_decodes_weak_letter_groups_by_their_timing) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  testing::IqScene sc(rate, 60);
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 700;
  mc.wpm = 20;
  mc.jitter = 0.06;
  mc.dahRatio = 3.1;
  const std::string sha = "\xD0\xA8", che = "\xD0\xA7", yu = "\xD0\xAE", ya = "\xD0\xAF";
  const std::string sent = "OLEVI FDP" + che + "H " + ya + "RPW" + ya + " N" + sha + "MNF GSMNO P" + che + "EKU ZMZKO TCEQV M" + yu + "KDB " + sha + "AMNR TBKKN QWLCJ";
  sc.addUsbAudio(scaled(morse::synthesize(sent, mc).samples, sig), fs, 5000 - 700, 1.0);
  sc.addNoiseInBand(20 * std::log10(sig) + 2, 2500, 9);  // 2 dB over the signal, in 2500 Hz
  const Run r = runPipeline(sc, kCentre);
  std::string text;
  for (const auto& d : r.decodes)
    if (d.decoder == "CW" && std::fabs(d.freqHz - kCentre - 5000) < 100) text += d.text + " ";
  std::printf("    [%s]\n", text.c_str());
  CHECK(has(text, "OLEVI"));
  CHECK(has(text, ya + "RPW" + ya));
  CHECK(has(text, sha + "AMNR"));
  for (std::size_t i = 0; i < text.size(); ++i)  // every first byte with its second, none alone
    if (static_cast<unsigned char>(text[i]) >= 0x80) {
      CHECK(text[i] == '\xD0' && i + 1 < text.size() && (static_cast<unsigned char>(text[i + 1]) & 0xC0) == 0x80);
      ++i;
    }
}

// Interference near the receiver: a comb of steady lines every 8 kHz (as on
// the user's recordings, 600 Hz off the multiples) is learnt and its lines
// labelled "Interference"; a Morse station between them is decoded, and is
// no line of it.
TEST(pipeline_labels_a_comb_of_interference) {
  const double rate = 62500, sig = 0.003, fs = 12000;
  testing::IqScene sc(rate, 40);
  // kCentre 14080000: lines at 8000 k + 600 Hz within the span.
  std::vector<double> lines;
  for (double f = 8000.0 * std::ceil((kCentre - 26000) / 8000.0) + 600; f < kCentre + 26000; f += 8000.0)
    if (std::fabs(f - kCentre) > 1500) lines.push_back(f);
  for (double f : lines) sc.addCarrier(f - kCentre, sig, 0.0, 40.0);
  morse::SynthConfig mc;
  mc.sampleRate = fs;
  mc.toneHz = 700;
  mc.wpm = 24;
  const double cw = kCentre + 4600;  // midway between two lines (14084.6 kHz)
  sc.addUsbAudio(scaled(morse::synthesize("CQ TEST DL1ABC DL1ABC TEST   CQ TEST DL1ABC DL1ABC TEST   CQ TEST DL1ABC", mc).samples, sig), fs,
                 cw - kCentre - 700, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 25, 2500, 9);
  Pipeline::Config cfg;
  auto model = std::make_shared<InterferenceModel>();
  cfg.decoders.interference = model;
  const Run r = runPipeline(sc, kCentre, 0.05, cfg);
  int labelled = 0;
  for (double f : lines) {
    const bool on = !textOf(r, "Interference", f, 20).empty();
    std::printf("    line %.3f kHz: %s\n", f / 1e3, on ? "interference" : "-");
    labelled += on;
  }
  const auto combs = model->combs();
  for (const auto& c : combs) std::printf("    %s\n", InterferenceModel::describe(c).c_str());
  CHECK(combs.size() == 1 && static_cast<std::size_t>(labelled) == lines.size());
  const std::string t = textOf(r, "CW", cw);
  std::printf("    Morse: [%s]\n", t.c_str());
  CHECK(has(t, "DL1ABC") && textOf(r, "Interference", cw, 100).empty());
}

TEST(pipeline_names_an_am_station) {
  // A broadcaster (carrier and speech on both sides): one emission, named
  // AM with its carrier; neither sideband is taken for SSB voice.
  const double rate = 62500;
  testing::IqScene sc(rate, 30);
  sc.addNoiseInBand(-60, 3000, 5);
  const auto speech = testing::speechLikeAudio(28, 3);
  const double sp = std::sqrt(testing::meanPower(speech));
  sc.addCarrier(10000, 0.02, 0.5, 30);
  sc.addDsbAudio(speech, 12000, 10000, 1.0, 0.006 / sp);
  const Run r = runPipeline(sc, kCentre);
  const double carrier = kCentre + 10000;
  const std::string am = textOf(r, "AM", carrier, 50);
  std::printf("    AM: [%s]\n", am.c_str());
  CHECK(has(am, "AM broadcast") && has(am, "14090.00 kHz"));
  bool named = false;
  for (const auto& [id, e] : r.emissions) {
    if (e.carrierHz > 0 && r.labels.at(id) == "AM") named = true;
    // (Voice only in what ended before the station was found.)
    if (r.labels.at(id) == "Voice") CHECK(e.endUtc < kT0 + 12);
  }
  CHECK(named);
}
