// Automatic recording (app/auto_recorder.hpp): what is kept and what is
// deleted, the files, the limits, the whole band, and playing a recording of
// one emission back through the program.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "auto_recorder.hpp"
#include "classifier_app.hpp"
#include "hfc/interference.hpp"
#include "hfc/pipeline.hpp"
#include "hfc/sigmf.hpp"
#include "iq_scene.hpp"
#include "morse/synth.hpp"
#include "settings.hpp"
#include "test_framework.hpp"

using namespace hfc;
namespace fs = std::filesystem;

namespace {

constexpr double kUtc0 = 1700000000.0;
constexpr double kCentre = 8400000.0;

bool contains(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

std::vector<float> scaled(std::vector<float> a, double rms) {
  const double p = testing::meanPower(a);
  for (auto& v : a) v *= static_cast<float>(rms / std::sqrt(p));
  return a;
}

// Something no decoder reads: 4 tones 120 Hz apart (1200 to 1560 Hz of the
// audio), 37.5 Bd, random symbols, continuous phase.
std::vector<float> oddFsk(double seconds, uint32_t seed) {
  const double fs = 12000.0;
  std::vector<float> a(static_cast<std::size_t>(seconds * fs));
  const std::size_t perSymbol = 320;
  double phase = 0;
  uint32_t x = seed;
  int symbol = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (i % perSymbol == 0) {
      x = x * 1664525u + 1013904223u;
      symbol = static_cast<int>((x >> 24) & 3u);
    }
    phase += 2.0 * 3.14159265358979 * (1200.0 + 120.0 * symbol) / fs;
    a[i] = static_cast<float>(std::sin(phase));
  }
  return a;
}

// Narrow and no decoder's: 2 tones 40 Hz apart (1500 and 1540 Hz of the
// audio), 10 Bd, random symbols, continuous phase.
std::vector<float> narrowFsk(double seconds, uint32_t seed) {
  const double fs = 12000.0;
  std::vector<float> a(static_cast<std::size_t>(seconds * fs));
  double phase = 0;
  uint32_t x = seed;
  int symbol = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (i % 1200 == 0) {
      x = x * 1664525u + 1013904223u;
      symbol = static_cast<int>((x >> 24) & 1u);
    }
    phase += 2.0 * 3.14159265358979 * (1500.0 + 40.0 * symbol) / fs;
    a[i] = static_cast<float>(std::sin(phase));
  }
  return a;
}

std::vector<float> morseAudio(const std::string& text) {
  morse::SynthConfig mc;
  mc.sampleRate = 12000;
  mc.toneHz = 700;
  mc.wpm = 22;
  return morse::synthesize(text, mc).samples;
}

struct Files {
  std::vector<std::string> metas;
  int partial = 0;
};

Files listFiles(const fs::path& dir) {
  Files f;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    if (name.rfind("partial_", 0) == 0) ++f.partial;
    else if (it->path().extension() == ".sigmf-meta") f.metas.push_back(it->path().u8string());
  }
  return f;
}

// The scene fed to receiver 0 in blocks of 0.1 s, its time from `utc0`.
void feedScene(ClassifierApp& app, const std::vector<int16_t>& iq, double rate, double utc0) {
  const auto block = static_cast<std::size_t>(rate / 10);
  for (std::size_t i = 0; 2 * i < iq.size(); i += block) {
    const std::size_t n = std::min(block, iq.size() / 2 - i);
    IqInput in;
    in.iq.assign(iq.begin() + static_cast<std::ptrdiff_t>(2 * i), iq.begin() + static_cast<std::ptrdiff_t>(2 * (i + n)));
    in.sampleRate = rate;
    in.centreHz = kCentre;
    in.utc = utc0 + static_cast<double>(i) / rate;
    app.feed(0, std::move(in));
    app.drain();
  }
}

// (A name of its own for each process: tests run side by side.)
fs::path freshFolder(const char* name) {
  const fs::path dir = fs::temp_directory_path() / (std::string(name) + std::to_string(std::random_device{}()));
  fs::remove_all(dir);
  fs::create_directories(dir);
  return dir;
}

bool startApp(ClassifierApp& app) {
  ClassifierApp::Config cfg;
  cfg.dbPath = ":memory:";
  cfg.httpPort = 0;
  std::string err;
  return app.start(cfg, "test", &err);
}

}  // namespace

TEST(auto_record_rules_parse_and_settings_check_them) {
  std::vector<std::pair<double, double>> r;
  CHECK(parseAutoRecordRanges("7000-7300, 14070 - 14100.5; 3500-3800", &r) && r.size() == 3);
  if (r.size() == 3) CHECK(r[0].first == 7000000 && r[0].second == 7300000 && r[1].second == 14100500);
  CHECK(parseAutoRecordRanges("", &r) && r.empty());
  CHECK(!parseAutoRecordRanges("7300-7000", nullptr) && !parseAutoRecordRanges("abc", nullptr) &&
        !parseAutoRecordRanges("7000", nullptr) && !parseAutoRecordRanges("-5-10", nullptr));
  std::vector<std::string> w;
  CHECK(parseAutoRecordWords("ALE, PSK; STANAG 4285, ale", &w) && w.size() == 3);
  CHECK(!parseAutoRecordWords(std::string(41, 'x'), nullptr));
  Settings s;
  std::string code;
  CHECK(!applySettingsFields({{"auto_ranges", "x"}}, s, &code) && code == "bad_auto_ranges");
  CHECK(!applySettingsFields({{"auto_max_seconds", "5"}}, s, &code) && code == "bad_auto_number");
  CHECK(applySettingsFields({{"auto_record", "true"}, {"auto_match", "CW, ALE"}, {"auto_per_hour", "5"}}, s, &code));
  CHECK(s.autoRecord && s.autoMatch == "CW, ALE" && s.autoPerHour == 5);
  const std::string json = settingsJson(s);
  CHECK(contains(json, "\"auto_record\":true") && contains(json, "\"auto_match\":\"CW, ALE\"") &&
        contains(json, "\"auto_per_hour\":5"));
}

// The defaults: what no decoder reads, at least 5 s on the air and 10 dB.
TEST(auto_record_keeps_what_fits_and_deletes_the_rest) {
  const fs::path dir = freshFolder("hfc_auto_");
  // A crash's leftover: deleted when the rules are first set.
  const fs::path leftover = dir / "partial_0_7_2026-01-01T00-00-00_1.0kHz.sigmf-data";
  std::ofstream(leftover) << "x";
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 20);
  sc.addUsbAudio(scaled(oddFsk(12, 1), sig), 12000, 10000 - 1380, 2.0);   // 12 s: kept
  sc.addUsbAudio(scaled(oddFsk(2, 2), sig), 12000, -12000 - 1380, 4.0);   // 2 s: too short
  sc.addCarrier(-20000, sig * 1.4, 3.0, 15.0);                              // a plain carrier
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 7);
  const auto iq = sc.render();

  ClassifierApp app;
  CHECK(startApp(app));
  AutoRecordRules rules;
  rules.on = true;
  app.setAutoRecord(rules, dir.u8string());
  CHECK(!fs::exists(leftover));
  app.setReceiver(0, "Test", false);
  feedScene(app, iq, rate, kUtc0);
  app.flushReceivers();
  app.drain();

  const Files f = listFiles(dir);
  CHECK(f.partial == 0);
  CHECK(f.metas.size() == 1);
  if (f.metas.size() == 1) {
    CHECK(contains(f.metas[0], "_unknown_84"));
    SigmfReader rd;
    std::string err;
    CHECK(rd.open(f.metas[0], &err));
    CHECK(rd.datatype() == "cf32_le" && std::fabs(rd.sampleRate() - 12000) < 1e-6);
    CHECK(!rd.captures().empty() && std::fabs(rd.captures()[0].centerHz - (kCentre + 10000)) < 150);
    // From before it was detected to 3 s after its end.
    const double seconds = static_cast<double>(rd.samples()) / 12000.0;
    CHECK(seconds > 12.5 && seconds < 17.0);
    CHECK(!rd.captures().empty() && rd.captures()[0].utc < kUtc0 + 2.2);
    // Played back through the program (12 kS/s): the emission, in the middle.
    Pipeline p;
    int found = 0;
    p.setEmissionCallback([&](Pipeline::EmissionEvent k, const Emission& e) {
      if (k == Pipeline::EmissionEvent::Ended && std::fabs(e.centreHz - (kCentre + 10000)) < 300 && e.endUtc - e.startUtc > 8)
        ++found;
    });
    CHECK(!rd.captures().empty() && p.configure(rd.sampleRate(), rd.captures()[0].centerHz, rd.captures()[0].utc));
    std::vector<int16_t> buf(2 * 1200);
    SigmfReader::Capture cap;
    double utc = 0;
    for (std::size_t n; (n = rd.read(buf.data(), 1200, cap, utc)) > 0;) p.process(buf.data(), n, utc);
    p.flush();
    CHECK(found == 1);
  }
  const std::string st = app.autoRecordJson();
  CHECK(contains(st, "\"type\":\"autorecord\"") && contains(st, "\"kept\":1") && contains(st, "\"running\":0") &&
        !contains(st, "\"dropped\":0") && contains(st, "\"now\":[]"));
  app.stop();
  fs::remove_all(dir);
}

// New rules while recordings end: each file kept is counted, and once.
TEST(auto_record_counts_files_kept_while_the_rules_change) {
  const fs::path dir = freshFolder("hfc_auto_");
  AutoRecordShared shared;
  AutoRecordRules rules;
  rules.on = true;
  rules.maxMegabytes = 1000;
  rules.perHour = 0;
  // Files already there make the folder's reading long enough to meet.
  for (int i = 0; i < 300; ++i) std::ofstream(dir / ("2025_" + std::to_string(i) + ".sigmf-data")) << "x";
  shared.configure(rules, dir.u8string());
  int kept = 0, wrong = 0;
  for (int round = 0; round < 60; ++round) {
    std::thread ends([&] {
      for (int i = 0; i < 8; ++i, ++kept) {
        const std::string base = (dir / ("2026_" + std::to_string(kept))).u8string();
        { std::ofstream f(fs::u8path(base + ".sigmf-data"), std::ios::binary); f << std::string(100000, 'x'); }
        shared.began();
        shared.ended(true, base, 100000, 1000.0 + kept, 7e6, 100, 1, "x");
      }
    });
    shared.configure(rules, dir.u8string());
    ends.join();
    char used[40];
    std::snprintf(used, sizeof(used), "\"used_mb\":%.1f,", kept * 0.1);
    if (!contains(shared.json(), used)) ++wrong;
  }
  if (wrong) std::printf("%d of 60 counts wrong\n", wrong);
  CHECK(wrong == 0);
  fs::remove_all(dir);
}

// By name only (a decoder's), and no more than so many an hour.
TEST(auto_record_matches_names_and_keeps_to_the_hour) {
  const fs::path dir = freshFolder("hfc_auto_");
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 30);
  sc.addUsbAudio(scaled(morseAudio("CQ CQ DE DL1ABC DL1ABC K   TEST 599 73"), sig), 12000, 12000 - 700, 2.0);
  sc.addUsbAudio(scaled(oddFsk(12, 3), sig), 12000, -10000 - 1380, 2.0);  // not asked for
  sc.addUsbAudio(scaled(morseAudio("CQ CQ DE OK1XYZ OK1XYZ K   TEST 579 73"), sig), 12000, -20000 - 700, 16.0);  // over the hour's 1
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 9);
  const auto iq = sc.render();

  ClassifierApp app;
  CHECK(startApp(app));
  AutoRecordRules rules;
  rules.on = true;
  rules.unknown = false;
  rules.match = {"cw"};
  rules.perHour = 1;
  app.setAutoRecord(rules, dir.u8string());
  app.setReceiver(0, "Test", false);
  feedScene(app, iq, rate, kUtc0);
  app.flushReceivers();
  app.drain();

  const Files f = listFiles(dir);
  CHECK(f.partial == 0 && f.metas.size() == 1);
  if (f.metas.size() == 1) {
    CHECK(contains(f.metas[0], "_cw_8412."));
    std::ifstream in(f.metas[0]);
    const std::string meta((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(contains(meta, "\"core:label\": \"cw\"") && contains(meta, "called: CW"));
  }
  CHECK(contains(app.autoRecordJson(), "\"kept\":1"));
  app.stop();
  fs::remove_all(dir);
}

// The whole band: from 2 s before the emission's start; not the same
// frequency again soon; the oldest deleted to make room.
TEST(auto_record_whole_band_again_and_room) {
  const fs::path dir = freshFolder("hfc_auto_");
  const double rate = 62500, sig = 0.003;
  testing::IqScene sc(rate, 20);
  sc.addUsbAudio(scaled(oddFsk(10, 4), sig), 12000, 10000 - 1380, 4.0);  // 4 s to 14 s
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 11);
  const auto iq = sc.render();

  ClassifierApp app;
  CHECK(startApp(app));
  AutoRecordRules rules;
  rules.on = true;
  rules.wholeBand = true;
  app.setAutoRecord(rules, dir.u8string());
  app.setReceiver(0, "Test", false);
  feedScene(app, iq, rate, kUtc0);
  app.drain();

  Files f = listFiles(dir);
  CHECK(f.partial == 0 && f.metas.size() == 1);
  std::string first;
  if (f.metas.size() == 1) {
    first = f.metas[0];
    SigmfReader rd;
    std::string err;
    CHECK(rd.open(first, &err));
    CHECK(rd.datatype() == "ci16_le" && rd.sampleRate() == rate);
    CHECK(!rd.captures().empty() && rd.captures()[0].centerHz == kCentre);
    if (!rd.captures().empty()) CHECK(rd.captures()[0].utc <= kUtc0 + 2.2 && rd.captures()[0].utc >= kUtc0 + 1.5);
    const double seconds = static_cast<double>(rd.samples()) / rate;
    CHECK(seconds > 14 && seconds < 16.5);  // 2 s before, 10 s on the air, 3 s after
  }
  // Again, 20 s later: the same frequency is not recorded again so soon.
  feedScene(app, iq, rate, kUtc0 + 20);
  app.drain();
  f = listFiles(dir);
  CHECK(f.metas.size() == 1);
  // Allowed again, and room for one recording only: the new one is kept,
  // the old one deleted.
  rules.againMinutes = 0;
  rules.maxMegabytes = 1;
  rules.deleteOldest = true;
  app.setAutoRecord(rules, dir.u8string());
  feedScene(app, iq, rate, kUtc0 + 40);
  app.flushReceivers();
  app.drain();
  f = listFiles(dir);
  CHECK(f.metas.size() == 1 && f.partial == 0);
  if (f.metas.size() == 1) CHECK(f.metas[0] != first);
  CHECK(!fs::exists(first));
  app.stop();
  fs::remove_all(dir);
}

// A line of interference the model knows (measured there before, on a comb
// of them): not recorded; the same kind of signal off the comb is.
TEST(auto_record_leaves_known_interference_alone) {
  const fs::path dir = freshFolder("hfc_auto_");
  // The comb, learnt an hour before: lines at 8000 k + 600 Hz across the span.
  auto model = std::make_shared<InterferenceModel>();
  for (int k = 1047; k <= 1053; ++k) model->observeLine(8000.0 * k + 600, kUtc0 - 3600);
  CHECK(model->combs().size() == 1);
  const double rate = 62500, sig = 0.003, onComb = 8000.0 * 1051 + 600;
  testing::IqScene sc(rate, 20);
  sc.addUsbAudio(scaled(narrowFsk(12, 1), sig), 12000, onComb - kCentre - 1520, 2.0);
  sc.addUsbAudio(scaled(narrowFsk(12, 2), sig), 12000, -13000 - 1520, 2.0);
  sc.addNoiseInBand(20 * std::log10(sig) - 15, 2500, 7);
  const auto iq = sc.render();

  ClassifierApp app;
  ClassifierApp::Config cfg;
  cfg.dbPath = ":memory:";
  cfg.httpPort = 0;
  cfg.pipeline.decoders.interference = model;
  std::string err;
  CHECK(app.start(cfg, "test", &err));
  AutoRecordRules rules;
  rules.on = true;
  app.setAutoRecord(rules, dir.u8string());
  app.setReceiver(0, "Test", false);
  feedScene(app, iq, rate, kUtc0);
  app.flushReceivers();
  app.drain();
  const Files f = listFiles(dir);
  for (const auto& m : f.metas) std::printf("    kept %s\n", fs::u8path(m).filename().u8string().c_str());
  CHECK(f.partial == 0 && f.metas.size() == 1);
  if (f.metas.size() == 1) CHECK(contains(f.metas[0], "_unknown_8387."));
  app.stop();
  fs::remove_all(dir);
}
