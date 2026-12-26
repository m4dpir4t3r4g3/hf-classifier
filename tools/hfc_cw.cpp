// hfc_cw: the Morse decoders on audio, to compare them.
//
//   hfc_cw FILE.wav [--old|--new|--both] [--tone HZ] [--span HZ] [--wpm N]
//     reads a WAV (the audio a session gives a decoder: 12 kHz, the
//     emission at 1500 Hz, as recordings/...py writes it) and prints what
//     each decoder reads, with the time of each line;
//   hfc_cw --bench [--quick] [--seeds N]
//   hfc_cw --qso [SEEDS]   (QSO turns: two stations at different speeds)
//   hfc_cw --net [SEEDS]   (a net: a weak main station, strong answers in
//     between, read as a lock reads it)
//   hfc_cw --weak [SEEDS]  (weak stations through fading in which the phase
//     wanders too, as on HF: a minute of five-letter groups each)
//     synthetic Morse (decoders/morse's generator) of known text at known
//     signal-to-noise ratios (in 2500 Hz, as CW Skimmer's figures are),
//     speeds, fading and hand-sent timing; prints the character error rate
//     of each decoder.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "hfc/cw.hpp"
#include "morse/decoder.hpp"
#include "morse/morse_table.hpp"
#include "morse/synth.hpp"
#include "wav.hpp"

namespace {

struct OldSink : morse::DecoderSink {
  std::string text;
  std::vector<std::pair<double, std::string>> lines;
  std::string line;
  double lineStart = -1;
  void onCharacter(const morse::DecodedChar& c) override {
    text += c.text;
    if (lineStart < 0) lineStart = c.time;
    line += c.text;
    if (line.size() >= 70 && c.text[0] == ' ') flushLine();
  }
  void flushLine() {
    if (!line.empty()) lines.push_back({lineStart, line});
    line.clear();
    lineStart = -1;
  }
};

std::string runOld(const std::vector<float>& a, double rate, double tone, double span,
                   std::vector<std::pair<double, std::string>>* lines = nullptr) {
  morse::DecoderConfig c;
  c.sampleRate = rate;
  c.minToneHz = tone - span;
  c.maxToneHz = tone + span;
  c.fixedToneHz = tone;
  morse::MorseDecoder dec(c);
  OldSink s;
  dec.setSink(&s);
  for (std::size_t i = 0; i < a.size(); i += 1200) dec.process(a.data() + i, std::min<std::size_t>(1200, a.size() - i));
  dec.flush();
  s.flushLine();
  if (lines) *lines = s.lines;
  return s.text;
}

double gPreset = 0;  // --wpm: the speed the decoder starts with

// A bench's audio kept for a closer look: HFC_CW_SAVE names the folder.
void keep(const std::string& name, const std::vector<float>& a, double rate) {
  const char* dir = std::getenv("HFC_CW_SAVE");
  if (!dir) return;
  std::FILE* f = std::fopen((std::string(dir) + "/" + name + ".wav").c_str(), "wb");
  if (!f) return;
  float top = 1e-9f;
  for (float v : a) top = std::max(top, std::fabs(v));
  const std::uint32_t r = static_cast<std::uint32_t>(rate), bytes = static_cast<std::uint32_t>(a.size() * 2), riff = bytes + 36, sixteen = 16, rb = r * 2;
  const std::uint16_t one = 1, two = 2, bits = 16;
  std::fwrite("RIFF", 1, 4, f), std::fwrite(&riff, 4, 1, f), std::fwrite("WAVEfmt ", 1, 8, f), std::fwrite(&sixteen, 4, 1, f);
  std::fwrite(&one, 2, 1, f), std::fwrite(&one, 2, 1, f), std::fwrite(&r, 4, 1, f), std::fwrite(&rb, 4, 1, f);
  std::fwrite(&two, 2, 1, f), std::fwrite(&bits, 2, 1, f), std::fwrite("data", 1, 4, f), std::fwrite(&bytes, 4, 1, f);
  for (float v : a) {
    const std::int16_t q = static_cast<std::int16_t>(std::lround(v / top * 32000.0f));
    std::fwrite(&q, 2, 1, f);
  }
  std::fclose(f);
}

std::string runNew(const std::vector<float>& a, double rate, double tone, double span,
                   std::vector<std::pair<double, std::string>>* lines = nullptr, hfc::CwStatus* st = nullptr, double preset = 0) {
  hfc::CwConfig c;
  c.sampleRate = rate;
  c.toneHz = tone;
  c.searchHz = span;
  hfc::CwDecoder dec(c);
  if (preset > 0 || gPreset > 0) dec.presetSpeed(preset > 0 ? preset : gPreset);
  std::string text, line;
  double lineStart = -1;
  auto drain = [&] {
    for (const auto& ch : dec.take()) {
      if (std::getenv("HFC_CW_TRACE"))
        std::printf("  [%6.2f s, stream %6.2f] '%s' conf %.2f wpm %.1f\n", ch.time, dec.streamSeconds(), ch.text.c_str(),
                    ch.confidence, ch.wpm);
      text += ch.text;
      if (lineStart < 0) lineStart = ch.time;
      line += ch.text;
      if (line.size() >= 70 && ch.text == " ") {
        if (lines) lines->push_back({lineStart, line});
        line.clear();
        lineStart = -1;
      }
    }
  };
  for (std::size_t i = 0; i < a.size(); i += 1200) {
    dec.process(a.data() + i, std::min<std::size_t>(1200, a.size() - i));
    drain();
  }
  dec.flush();
  drain();
  if (lines && !line.empty()) lines->push_back({lineStart, line});
  if (st) *st = dec.status();
  return text;
}

// Edit distance between the decoded text and the sent text, both reduced
// to Morse tokens with single spaces, over the sent text's length.
double cer(const std::string& got, const std::string& sent, bool spaces) {
  auto norm = [&](const std::string& s) {
    std::vector<std::string> v;
    for (const auto& t : morse::tokenize(s))
      if (spaces || t.text != " ") v.push_back(t.text);
    return v;
  };
  const auto a = norm(got), b = norm(sent);
  std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<int>(j);
  for (std::size_t i = 1; i <= a.size(); ++i) {
    cur[0] = static_cast<int>(i);
    for (std::size_t j = 1; j <= b.size(); ++j)
      cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
    std::swap(prev, cur);
  }
  return b.empty() ? 0.0 : static_cast<double>(prev[b.size()]) / static_cast<double>(b.size());
}

const char* kTexts[] = {
    "CQ CQ CQ DE DL1ABC DL1ABC PSE K",
    "R TNX FER CALL UR RST 579 579 NAME IS HANS HANS QTH NR MUNICH HW CPY? BK",
    "TEST RN4HAB RN4HAB TU 5NN 026 TU UA3XAG 5NN 137",
    "VVV VVV DE RJH45 QTC 5 43524 01135 98473 88463 35641 AR",
    "THE QUICK BROWN FOX JUMPS OVER THE LAZY DOG 1234567890",
    "GM OM TNX FB RPT ES QSO 73 ES GL SK",
};

struct Condition {
  const char* name;
  double wpm, snr, qsb, jitter, dahRatio, farnsworth;
};

int bench(bool quick, int seeds, bool newOnly) {
  std::vector<Condition> conds;
  const double snrs[] = {-12, -10, -8, -6, -3, 0, 5};
  for (double snr : snrs) {
    conds.push_back({"clean 20", 20, snr, 0, 0, 3, 0});
    if (!quick) {
      conds.push_back({"clean 32", 32, snr, 0, 0, 3, 0});
      conds.push_back({"qsb 20", 20, snr + 6, 12, 0, 3, 0});  // peak SNR; the troughs 12 dB lower
      conds.push_back({"hand 18", 18, snr, 0, 0.15, 3.4, 0});
      conds.push_back({"slow 12", 12, snr, 0, 0.05, 3, 0});
      conds.push_back({"fast 40", 40, snr, 0, 0, 3, 0});
    }
  }
  // Every (condition, seed, text) on all cores.
  struct Job {
    int cond, seed, text;
    double eo = 0, en = 0, eos = 0, ens = 0;
  };
  std::vector<Job> jobs;
  const int nTexts = static_cast<int>(sizeof kTexts / sizeof kTexts[0]);
  for (int c = 0; c < static_cast<int>(conds.size()); ++c)
    for (int seed = 1; seed <= seeds; ++seed)
      for (int t = 0; t < nTexts; ++t) jobs.push_back({c, seed, t});
  std::atomic<std::size_t> next{0};
  auto worker = [&] {
    for (std::size_t j; (j = next++) < jobs.size();) {
      Job& job = jobs[j];
      const Condition& c = conds[static_cast<std::size_t>(job.cond)];
      const char* text = kTexts[job.text];
      const int k = job.seed * 100 + job.text;
      morse::SynthConfig s;
      s.sampleRate = 12000;
      s.wpm = c.wpm;
      s.toneHz = 1500 + 7 * ((job.seed * 13 + job.text) % 5 - 2);  // a few hertz off the centre
      s.snrDb = c.snr;
      s.qsbDepthDb = c.qsb;
      s.qsbHz = 0.25;
      s.jitter = c.jitter;
      s.dahRatio = c.dahRatio;
      s.farnsworthWpm = c.farnsworth;
      s.passbandLowHz = 900;
      s.passbandHighHz = 2100;
      s.leadSeconds = 2.0;
      s.tailSeconds = 1.0;
      s.seed = static_cast<std::uint32_t>(k * 7 + job.cond);
      const auto r = morse::synthesize(text, s);
      const std::string w = runNew(r.samples, 12000, 1500, 60);
      job.en = std::min(1.0, cer(w, text, false));
      job.ens = std::min(1.0, cer(w, text, true));
      if (std::getenv("HFC_CW_BAD") && job.en > 0.15 && c.snr >= std::atof(std::getenv("HFC_CW_BAD")))
        std::fprintf(stderr, "BAD %s snr %.0f seed %d text %d (synth %g %g %g %g %g %u): %.0f%%\n   got: %s\n", c.name, c.snr,
                     job.seed, job.text, c.wpm, c.snr, c.qsb, c.jitter, c.dahRatio, s.seed, 100 * job.en, w.c_str());
      if (!newOnly) {
        const std::string o = runOld(r.samples, 12000, 1500, 150);
        job.eo = std::min(1.0, cer(o, text, false));
        job.eos = std::min(1.0, cer(o, text, true));
      }
    }
  };
  std::vector<std::thread> pool;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  for (unsigned i = 0; i < threads; ++i) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  std::printf("%-10s %5s  %8s %8s   %8s %8s\n", "condition", "snr", "old", "new", "old-sp", "new-sp");
  double sumOld = 0, sumNew = 0;
  for (int ci = 0; ci < static_cast<int>(conds.size()); ++ci) {
    double eo = 0, en = 0, eos = 0, ens = 0;
    int k = 0;
    for (const Job& j : jobs)
      if (j.cond == ci) eo += j.eo, en += j.en, eos += j.eos, ens += j.ens, ++k;
    eo /= k, en /= k, eos /= k, ens /= k;
    const Condition& c = conds[static_cast<std::size_t>(ci)];
    std::printf("%-10s %5.0f  %7.1f%% %7.1f%%   %7.1f%% %7.1f%%\n", c.name, c.snr, 100 * eo, 100 * en, 100 * eos, 100 * ens);
    sumOld += eo, sumNew += en;
  }
  std::printf("mean       %5s  %7.1f%% %7.1f%%\n", "", 100 * sumOld / conds.size(), 100 * sumNew / conds.size());
  return 0;
}

// QSO turns: one station, a pause of 1.5 s, another at another speed on the
// same frequency (as in a contest: a fast CQ, a slower answer, or the other
// way round). Characters wrong over both texts, per speed pair and SNR.
int qsoBench(int seeds) {
  struct Pair {
    double a, b;
  } pairs[] = {{30, 15}, {15, 30}, {36, 18}, {18, 36}, {25, 25}};
  const double snrs[] = {-6, -3, 0, 5};
  const char* first = "CQ TEST DL1ABC DL1ABC TEST";
  const char* second = "OK1XYZ 5NN 015 TU";
  struct Job {
    int pair, snr, seed;
    double err = 0;
  };
  std::vector<Job> jobs;
  for (int p = 0; p < 5; ++p)
    for (int s = 0; s < 4; ++s)
      for (int seed = 1; seed <= seeds; ++seed) jobs.push_back({p, s, seed});
  std::atomic<std::size_t> next{0};
  auto worker = [&] {
    for (std::size_t j; (j = next++) < jobs.size();) {
      Job& job = jobs[j];
      morse::SynthConfig s;
      s.sampleRate = 12000;
      s.toneHz = 1500;
      s.snrDb = snrs[job.snr];
      s.passbandLowHz = 900;
      s.passbandHighHz = 2100;
      s.leadSeconds = 2.0;
      s.tailSeconds = 0.75;
      s.wpm = pairs[job.pair].a;
      s.seed = static_cast<std::uint32_t>(job.seed * 31 + job.pair * 7 + job.snr);
      auto a = morse::synthesize(first, s).samples;
      s.wpm = pairs[job.pair].b;
      s.leadSeconds = 0.75;
      s.tailSeconds = 1.0;
      s.toneHz = 1500 + 15;  // the other station a little off
      s.seed += 1000;
      const auto b = morse::synthesize(second, s).samples;
      a.insert(a.end(), b.begin(), b.end());
      char nm[64];
      std::snprintf(nm, sizeof nm, "qso_%g_%g_%g_%d", pairs[job.pair].a, pairs[job.pair].b, snrs[job.snr], job.seed);
      keep(nm, a, 12000);
      const std::string w = runNew(a, 12000, 1500, 60);
      job.err = std::min(1.0, cer(w, std::string(first) + " " + second, false));
      if (std::getenv("HFC_CW_QSO")) std::fprintf(stderr, "%g>%g %+g seed %d: %s\n", pairs[job.pair].a, pairs[job.pair].b, snrs[job.snr], job.seed, w.c_str());
    }
  };
  std::vector<std::thread> pool;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  for (unsigned i = 0; i < threads; ++i) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  double all = 0;
  for (int p = 0; p < 5; ++p) {
    std::printf("%2.0f > %2.0f WPM:", pairs[p].a, pairs[p].b);
    for (int s = 0; s < 4; ++s) {
      double e = 0;
      int k = 0;
      for (const Job& j : jobs)
        if (j.pair == p && j.snr == s) e += j.err, ++k;
      std::printf("  %+3.0f dB %5.1f%%", snrs[s], 100 * e / k);
      all += e / k;
    }
    std::printf("\n");
  }
  std::printf("mean %.1f%%\n", 100 * all / 20);
  return 0;
}

// Through a fading path: the strength and the phase wander together, as the
// sum of many paths a little apart in Doppler (a Gaussian spectrum of
// `dopplerHz`, sd) do; `steady`: the share of the power that does not.
// `tone`'s quarter period is two samples at 12 kHz (1500 Hz).
// `jumps`: a sender whose phase starts anywhere at each mark (its oscillator
// itself is keyed).
std::vector<float> faded(const std::vector<float>& a, double rate, double dopplerHz, double steady, unsigned seed, bool jumps = false) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0, 1);
  std::uniform_real_distribution<double> u(0, 2 * 3.14159265358979);
  constexpr int kPaths = 24;
  double f[kPaths], ph[kPaths];
  for (int i = 0; i < kPaths; ++i) f[i] = dopplerHz * g(rng), ph[i] = u(rng);
  const double ph0 = u(rng);
  std::vector<float> out(a.size(), 0.0f);
  std::complex<double> h, own(1, 0);
  std::size_t quiet = 0;
  for (std::size_t n = 2; n < a.size(); ++n) {
    quiet = std::fabs(a[n]) < 1e-6f ? quiet + 1 : 0;
    if (jumps && quiet == 40) own = std::polar(1.0, u(rng));
    if (n % 24 == 2) {  // every 2 ms
      const double t = static_cast<double>(n) / rate;
      h = 0;
      for (int i = 0; i < kPaths; ++i) h += std::polar(1.0, 2 * 3.14159265358979 * f[i] * t + ph[i]);
      h *= std::sqrt((1 - steady) / kPaths);
      h += std::polar(std::sqrt(steady), ph0);
      h *= own;
    }
    out[n] = static_cast<float>(a[n] * h.real() - a[n - 2] * h.imag());
  }
  return out;
}

// Weak stations: five-letter groups for about a minute at an average SNR (in
// 2500 Hz) through fading. Characters wrong, per speed, fading and SNR.
int weakBench(int seeds) {
  struct Path {
    const char* name;
    double doppler, steady;
    bool jumps = false;
  } paths[] = {{"slow", 0.1, 0}, {"medium", 0.35, 0}, {"partly steady", 0.35, 0.5}, {"fast", 1.0, 0}, {"jumping phase", 0.1, 0.5, true}};
  constexpr int kPathsTried = 5;
  const double wpms[] = {14, 20, 28};
  const double snrs[] = {-12, -9, -6, -3, 0};
  struct Job {
    int path, wpm, snr, seed;
    double err = 0;
  };
  std::vector<Job> jobs;
  for (int p = 0; p < kPathsTried; ++p)
    for (int w = 0; w < 3; ++w)
      for (int s = 0; s < 5; ++s)
        for (int seed = 1; seed <= seeds; ++seed) jobs.push_back({p, w, s, seed});
  std::atomic<std::size_t> next{0};
  auto worker = [&] {
    for (std::size_t j; (j = next++) < jobs.size();) {
      Job& job = jobs[j];
      std::mt19937 rng(static_cast<unsigned>(job.seed * 1000 + job.path * 100 + job.wpm * 10 + job.snr));
      std::string text = "VVV DE ";
      const int groups = static_cast<int>(wpms[job.wpm] * 0.65);
      for (int i = 0; i < groups; ++i) {
        for (int k = 0; k < 5; ++k) text += static_cast<char>('A' + rng() % 26);
        text += ' ';
      }
      text += "AR";
      morse::SynthConfig s;
      s.sampleRate = 12000;
      s.wpm = wpms[job.wpm];
      s.jitter = 0.07;
      s.dahRatio = 3.1;
      s.toneHz = 1500 + static_cast<double>(rng() % 13) - 6;
      s.leadSeconds = 2.0;
      s.tailSeconds = 1.0;
      s.seed = static_cast<std::uint32_t>(rng());
      std::vector<float> a = faded(morse::synthesize(text, s).samples, 12000, paths[job.path].doppler, paths[job.path].steady, static_cast<unsigned>(rng()), paths[job.path].jumps);
      const double noise = std::sqrt(s.amplitude * s.amplitude / 2 / std::pow(10.0, snrs[job.snr] / 10.0) * 6000.0 / 2500.0);
      std::normal_distribution<double> g(0, 1);
      for (float& v : a) v += static_cast<float>(noise * g(rng));
      static const bool known = std::getenv("HFC_CW_KNOWN") != nullptr;  // (the speed given: what the rest costs)
      if (const char* one = std::getenv("HFC_CW_ONE")) {  // "path wpm snr seed": this one only, with its keying on stdout
        int p = 0, w = 0, n = 0, q = 0;
        std::sscanf(one, "%d %d %d %d", &p, &w, &n, &q);
        if (p != job.path || w != job.wpm || n != job.snr || q != job.seed) continue;
        std::printf("sent %s\n", text.c_str());
        const auto clean = morse::synthesize(text, s).samples;
        for (std::size_t i = 0; i + 60 <= clean.size(); i += 60) {  // every 5 ms
          float m = 0;
          for (std::size_t k = i; k < i + 60; ++k) m = std::max(m, std::fabs(clean[k]));
          std::printf("K %zu %.2f\n", i / 60, m);
        }
      }
      char nm[64];
      std::snprintf(nm, sizeof nm, "weak_%d_%d_%d_%d", job.path, job.wpm, job.snr, job.seed);
      keep(nm, a, 12000);
      const std::string got = runNew(a, 12000, 1500, 60, nullptr, nullptr, known ? wpms[job.wpm] : 0);
      job.err = std::min(1.0, cer(got, text, false));
      if (const char* show = std::getenv("HFC_CW_WEAK"); show && job.err > std::atof(show))
        std::fprintf(stderr, "%s %g WPM %g dB seed %d: %.0f%%\n  sent %s\n  got  %s\n", paths[job.path].name, wpms[job.wpm], snrs[job.snr], job.seed,
                     100 * job.err, text.c_str(), got.c_str());
    }
  };
  std::vector<std::thread> pool;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  for (unsigned i = 0; i < threads; ++i) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  double all = 0;
  double bySnr[5] = {};
  for (int p = 0; p < kPathsTried; ++p)
    for (int w = 0; w < 3; ++w) {
      std::printf("%-13s fading %2.0f WPM:", paths[p].name, wpms[w]);
      for (int s = 0; s < 5; ++s) {
        double e = 0;
        int k = 0;
        for (const Job& j : jobs)
          if (j.path == p && j.wpm == w && j.snr == s) e += j.err, ++k;
        std::printf("  %+3.0f dB %5.1f%%", snrs[s], 100 * e / k);
        if (paths[p].jumps) continue;  // (shown, not in the mean)
        all += e / k;
        bySnr[s] += e / k / 12;
      }
      std::printf("\n");
    }
  std::printf("mean %.1f%%  (", 100 * all / 60);
  for (int s = 0; s < 5; ++s) std::printf("%s%+.0f dB %.1f%%", s ? ", " : "", snrs[s], 100 * bySnr[s]);
  std::printf(")\n");
  return 0;
}

// Edit distance between decoded and sent text (Morse tokens, spaces left
// out), and the sent text's length in tokens.
std::pair<double, double> edits(const std::string& got, const std::string& sent) {
  double n = 0;
  for (const auto& t : morse::tokenize(sent))
    if (t.text != " ") n += 1;
  return {n > 0 ? cer(got, sent, false) * n : 0.0, n};
}

// A Morse net on one frequency, read as a lock reads it (as on 5066 kHz on
// 2026-12-14): a weak main station sends lines of five-character groups with
// pauses of 1 to 3 s between them, and after each of its turns two
// correspondents answer one by one ("QLPA R 376 K"), each stronger than the
// main station, a little faster, on its own fading path and up to 10 Hz off
// its tone (HFC_NET_SAMETONE: all on one tone, as on 5066 kHz). The audio is
// fed as a lock feeds its decoder, from 0.5 s before a transmission, in two
// ways: held through pauses of up to 15 s (the detector holds a Morse
// emission so long, and the lock stays open), and closed 1.5 s after each
// transmission (then pause()). Characters wrong in the main station's later
// turns (each after two answers) and in the answers; and in the main
// station's same turns with the answers left out, to see what reading the
// answers costs. HFC_CW_NET: the texts; HFC_NET_ONE "SNR LOUD SEED" (the
// first two as indices): that job alone, its decoder's state every second.
int netBench(int seeds) {
  const double snrs[] = {-9, -6, -3};
  const double louder[] = {8, 18};  // the answers over the main station, dB
  const double holds[] = {15.0, 1.5};
  struct Score {
    double mainE = 0, mainN = 0, aloneE = 0, aloneN = 0, ansE = 0, ansN = 0;
  };
  struct Job {
    int snr, loud, seed;
    Score by[2];  // per hold
  };
  std::vector<Job> jobs;
  for (int s = 0; s < 3; ++s)
    for (int l = 0; l < 2; ++l)
      for (int seed = 1; seed <= seeds; ++seed) jobs.push_back({s, l, seed, {}});
  constexpr double kRate = 12000, kLead = 0.5;
  struct Tx {
    std::size_t a, b;  // samples
    std::string text;
    bool main;
    int turn;
  };
  static const bool show = std::getenv("HFC_CW_NET") != nullptr, sameTone = std::getenv("HFC_NET_SAMETONE") != nullptr;
  std::atomic<std::size_t> next{0};
  auto worker = [&] {
    for (std::size_t j; (j = next++) < jobs.size();) {
      Job& job = jobs[j];
      bool one = false;
      if (const char* o = std::getenv("HFC_NET_ONE")) {
        int s1 = 0, l1 = 0, q1 = 0;
        std::sscanf(o, "%d %d %d", &s1, &l1, &q1);
        if (s1 != job.snr || l1 != job.loud || q1 != job.seed) continue;
        one = true;
      }
      std::mt19937 rng(static_cast<unsigned>(job.seed * 977 + job.snr * 31 + job.loud * 7));
      std::uniform_real_distribution<double> u(0, 1);
      auto letters = [&](int n) {
        static const char kSet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        std::string g;
        for (int k = 0; k < n; ++k) g += kSet[rng() % 36];
        return g;
      };
      std::vector<float> sigMain, sigAns;
      std::vector<Tx> txs;
      constexpr double kAmp = 0.5;
      auto place = [&](const std::string& text, double wpm, double tone, double gain, double doppler, double steady,
                       double startS, bool isMain, int turn) {
        morse::SynthConfig s;
        s.sampleRate = kRate;
        s.wpm = wpm;
        s.jitter = 0.07;
        s.dahRatio = 3.1;
        s.toneHz = tone;
        s.amplitude = kAmp;
        s.leadSeconds = 0.02;
        s.tailSeconds = 0.02;
        s.seed = static_cast<std::uint32_t>(rng());
        const std::vector<float> a =
            faded(morse::synthesize(text, s).samples, kRate, doppler, steady, static_cast<unsigned>(rng()));
        const auto at = static_cast<std::size_t>(startS * kRate);
        std::vector<float>& sig = isMain ? sigMain : sigAns;
        if (sig.size() < at + a.size()) sig.resize(at + a.size(), 0.0f);
        for (std::size_t i = 0; i < a.size(); ++i) sig[at + i] += static_cast<float>(gain * a[i]);
        txs.push_back({at, at + a.size(), text, isMain, turn});
        return startS + static_cast<double>(a.size()) / kRate;
      };
      const double mainTone = 1500 + 10 * u(rng) - 5;
      double t = 2.0;
      for (int turn = 0; turn < 3; ++turn) {
        for (int line = 0; line < 3; ++line) {
          std::string text;
          const int groups = 1 + static_cast<int>(rng() % 3);
          for (int g = 0; g < groups; ++g) text += (g ? " " : "") + letters(5);
          t = place(text, 20, mainTone, 1.0, 0.35, 0.5, t, true, turn);
          t += 1.0 + 2.0 * u(rng);
        }
        if (turn == 2) break;
        t += 2.0 + 4.0 * u(rng);
        for (int k = 0; k < 2; ++k) {
          const double gain = std::pow(10.0, (louder[job.loud] + 6 * u(rng) - 3) / 20.0);
          const double wpm = 21 + 4 * u(rng), tone = mainTone + 20 * u(rng) - 10;
          t = place(letters(4) + " R 376 K", wpm, sameTone ? mainTone : tone, gain, 0.1, 0.7, t, false, turn);
          t += 2.0 + 4.0 * u(rng);
        }
      }
      const std::size_t n = static_cast<std::size_t>((t + 2.0) * kRate);
      sigMain.resize(n, 0.0f);
      sigAns.resize(n, 0.0f);
      std::vector<float> noise(n);
      {
        const double sd = std::sqrt(kAmp * kAmp / 2 / std::pow(10.0, snrs[job.snr] / 10.0) * 6000.0 / 2500.0);
        std::normal_distribution<double> g(0, sd);
        for (float& v : noise) v = static_cast<float>(g(rng));
      }
      auto run = [&](double holdS, bool withAnswers, double& mainE, double& mainN, double& ansE, double& ansN) {
        std::vector<float> a(n);
        for (std::size_t i = 0; i < n; ++i) a[i] = sigMain[i] + (withAnswers ? sigAns[i] : 0.0f) + noise[i];
        std::vector<const Tx*> on;
        for (const Tx& x : txs)
          if (x.main || withAnswers) on.push_back(&x);
        hfc::CwConfig c;
        c.sampleRate = kRate;
        c.toneHz = 1500;
        c.searchHz = 150;  // a lock's, 300 Hz wide
        hfc::CwDecoder dec(c);
        const auto lead = static_cast<std::size_t>(kLead * kRate), hold = static_cast<std::size_t>(holdS * kRate);
        for (std::size_t i = 0; i < on.size();) {
          std::size_t k = i;
          while (k + 1 < on.size() && on[k + 1]->a - on[k]->b <= hold) ++k;
          const std::size_t from = on[i]->a > lead ? on[i]->a - lead : 0, to = std::min(n, on[k]->b + hold);
          const double streamStart = dec.streamSeconds();
          for (std::size_t p = from; p < to; p += 1200) {
            dec.process(a.data() + p, std::min<std::size_t>(1200, to - p));
            if (one && (p / 1200) % 10 == 0) {
              const hfc::CwStatus st = dec.status();
              std::fprintf(stderr, "  hold %4.1f %s t %6.1f: tone %7.1f wpm %5.1f snr %5.1f signal %d morse %5.1f\n", holdS,
                           withAnswers ? "net  " : "alone", static_cast<double>(p) / kRate, st.toneHz, st.wpm, st.snrDb, st.signal ? 1 : 0,
                           st.morse);
            }
          }
          dec.pause();
          // Each character to the transmission it ends in (or the last one
          // begun before its end).
          std::vector<std::string> got(k - i + 1);
          for (const auto& ch : dec.take()) {
            const double at = static_cast<double>(from) / kRate + (ch.time - streamStart);
            std::size_t q = i;
            while (q < k && static_cast<double>(on[q + 1]->a) / kRate <= at) ++q;
            got[q - i] += ch.text;
          }
          for (std::size_t q = i; q <= k; ++q) {
            const Tx& x = *on[q];
            const auto [e, len] = edits(got[q - i], x.text);
            if (x.main && x.turn > 0) mainE += e, mainN += len;
            if (!x.main) ansE += e, ansN += len;
            if (show)
              std::fprintf(stderr, "%+g dB +%g seed %d hold %4.1f %s %s turn %d: %4.0f%%  sent %s\n%*s got  %s\n", snrs[job.snr],
                           louder[job.loud], job.seed, holdS, withAnswers ? "net  " : "alone", x.main ? "main" : "ans ", x.turn,
                           len > 0 ? 100 * e / len : 0.0, x.text.c_str(), 54, "", got[q - i].c_str());
          }
          i = k + 1;
        }
      };
      for (int h = 0; h < 2; ++h) {
        Score& sc = job.by[h];
        run(holds[h], true, sc.mainE, sc.mainN, sc.ansE, sc.ansN);
        double none = 0, none2 = 0;
        run(holds[h], false, sc.aloneE, sc.aloneN, none, none2);
      }
    }
  };
  std::vector<std::thread> pool;
  const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
  for (unsigned i = 0; i < threads; ++i) pool.emplace_back(worker);
  for (auto& t : pool) t.join();
  std::printf("characters wrong%s       lock held through pauses        lock closed after each\n", sameTone ? " (one tone)" : "");
  std::printf("main SNR  answers    main alone  after answers  answers    main alone  after answers  answers\n");
  double mean[2][3] = {};
  for (int s = 0; s < 3; ++s)
    for (int l = 0; l < 2; ++l) {
      std::printf("%+5.0f dB  %+3.0f dB ", snrs[s], louder[l]);
      for (int h = 0; h < 2; ++h) {
        Score t;
        for (const Job& j : jobs)
          if (j.snr == s && j.loud == l) {
            const Score& x = j.by[h];
            t.aloneE += x.aloneE, t.aloneN += x.aloneN, t.mainE += x.mainE, t.mainN += x.mainN, t.ansE += x.ansE, t.ansN += x.ansN;
          }
        const double r[3] = {t.aloneE / t.aloneN, t.mainE / t.mainN, t.ansE / t.ansN};
        std::printf("  %11.1f%% %13.1f%% %7.1f%%", 100 * r[0], 100 * r[1], 100 * r[2]);
        for (int k = 0; k < 3; ++k) mean[h][k] += r[k] / 6;
      }
      std::printf("\n");
    }
  std::printf("mean              ");
  for (int h = 0; h < 2; ++h) std::printf("  %11.1f%% %13.1f%% %7.1f%%", 100 * mean[h][0], 100 * mean[h][1], 100 * mean[h][2]);
  std::printf("\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "usage: hfc_cw FILE.wav [--old|--new|--both] [--tone HZ] [--span HZ] [--wpm N (the speed to start with)]\n"
                 "       hfc_cw --bench [--quick] [--seeds N]\n"
                 "       hfc_cw --qso [SEEDS]\n"
                 "       hfc_cw --weak [SEEDS]\n"
                 "       hfc_cw --net [SEEDS]\n");
    return 2;
  }
  if (!std::strcmp(argv[1], "--synth")) {
    // hfc_cw --synth WPM SNR [QSB JITTER DAHRATIO SEED TEXT]
    morse::SynthConfig s;
    s.sampleRate = 12000;
    s.wpm = argc > 2 ? std::atof(argv[2]) : 20;
    s.snrDb = argc > 3 ? std::atof(argv[3]) : 0;
    s.qsbDepthDb = argc > 4 ? std::atof(argv[4]) : 0;
    s.qsbHz = 0.25;
    s.jitter = argc > 5 ? std::atof(argv[5]) : 0;
    s.dahRatio = argc > 6 ? std::atof(argv[6]) : 3;
    s.seed = argc > 7 ? static_cast<std::uint32_t>(std::atoi(argv[7])) : 1;
    const std::string text = argc > 8 ? argv[8] : kTexts[1];
    s.toneHz = 1500;
    s.passbandLowHz = 900;
    s.passbandHighHz = 2100;
    s.leadSeconds = 2.0;
    s.tailSeconds = 1.0;
    const auto r = morse::synthesize(text, s);
    const std::string o = runOld(r.samples, 12000, 1500, 150);
    hfc::CwStatus st;
    const std::string w = runNew(r.samples, 12000, 1500, 60, nullptr, &st);
    std::printf("sent: %s\nold:  %s  (%.1f%%)\nnew:  %s  (%.1f%%)\n", text.c_str(), o.c_str(), 100 * cer(o, text, true),
                w.c_str(), 100 * cer(w, text, true));
    std::printf("new: tone %.1f%s, %.1f WPM, snr %.1f dB, timing fit %.2f\n", st.toneHz, st.fsk ? " FSK" : "", st.wpm,
                st.snrDb, st.timingFit);
    return 0;
  }
  if (!std::strcmp(argv[1], "--weak")) return weakBench(argc > 2 ? std::atoi(argv[2]) : 4);
  if (!std::strcmp(argv[1], "--qso")) return qsoBench(argc > 2 ? std::atoi(argv[2]) : 3);
  if (!std::strcmp(argv[1], "--net")) return netBench(argc > 2 ? std::atoi(argv[2]) : 6);
  if (!std::strcmp(argv[1], "--bench")) {
    bool quick = false, newOnly = false;
    int seeds = 1;
    for (int i = 2; i < argc; ++i) {
      if (!std::strcmp(argv[i], "--quick")) quick = true;
      else if (!std::strcmp(argv[i], "--new-only")) newOnly = true;
      else if (!std::strcmp(argv[i], "--seeds") && i + 1 < argc) seeds = std::atoi(argv[++i]);
    }
    return bench(quick, seeds, newOnly);
  }
  double tone = 1500, span = 150;
  bool old = false, neu = true;
  for (int i = 2; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--tone") && i + 1 < argc) tone = std::atof(argv[++i]);
    else if (!std::strcmp(argv[i], "--wpm") && i + 1 < argc) gPreset = std::atof(argv[++i]);
    else if (!std::strcmp(argv[i], "--span") && i + 1 < argc) span = std::atof(argv[++i]);
    else if (!std::strcmp(argv[i], "--old")) old = true, neu = false;
    else if (!std::strcmp(argv[i], "--new")) old = false, neu = true;
    else if (!std::strcmp(argv[i], "--both")) old = neu = true;
  }
  std::vector<float> audio;
  double rate = 0;
  std::string error;
  if (!hfc::testing::readWav(argv[1], audio, rate, error)) {
    std::fprintf(stderr, "%s: %s\n", argv[1], error.c_str());
    return 1;
  }
  if (old) {
    std::vector<std::pair<double, std::string>> lines;
    runOld(audio, rate, tone, span, &lines);
    std::printf("old:\n");
    for (const auto& [t, l] : lines) std::printf("%7.1f  %s\n", t, l.c_str());
  }
  if (neu) {
    std::vector<std::pair<double, std::string>> lines;
    hfc::CwStatus st;
    runNew(audio, rate, tone, std::min(span, 100.0), &lines, &st);
    std::printf("new:\n");
    for (const auto& [t, l] : lines) std::printf("%7.1f  %s\n", t, l.c_str());
    std::printf("tone %.1f Hz%s, %.1f WPM, snr %.1f dB, timing fit %.2f, Morse %.0f (%.2f a mark)%s\n", st.toneHz,
                st.fsk ? (st.ownToneIsSpace ? " (FSK, own tone key-up)" : " (FSK)") : "", st.wpm, st.snrDb, st.timingFit, st.morse, st.perMark, st.bothMarks ? "" : " (one kind of mark only)");
  }
  return 0;
}
