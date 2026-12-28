#include "auto_recorder.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#include "hfc/json.hpp"

namespace hfc {

namespace {

constexpr std::size_t kMaxRingBytes = 256u << 20;

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim(std::string s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
  std::size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  return s.substr(a);
}

// `word` in `text`, not as part of a longer word.
bool hasWord(const std::string& text, const std::string& word) {
  if (word.empty()) return false;
  auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
  for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1))
    if ((at == 0 || !alnum(text[at - 1])) && (at + word.size() >= text.size() || !alnum(text[at + word.size()])))
      return true;
  return false;
}

// The pieces of "a, b; c".
std::vector<std::string> pieces(const std::string& text) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : text + ",") {
    if (c == ',' || c == ';') {
      cur = trim(cur);
      if (!cur.empty()) out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  return out;
}

// Only what is safe in a file name (a space becomes '-').
std::string fileWord(const std::string& s) {
  std::string out;
  for (char c : s) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') out += c;
    else if ((c == ' ' || c == '/' || c == '.') && !out.empty() && out.back() != '-') out += '-';
  }
  while (!out.empty() && out.back() == '-') out.pop_back();
  return out.empty() ? "emission" : out.substr(0, 40);
}

// 2026-11-27T13-28-31
std::string fileStamp(double utc) {
  std::string s = isoUtc(utc).substr(0, 19);
  for (char& c : s)
    if (c == ':') c = '-';
  return s;
}

std::string fixed(double v, int decimals) {
  char b[64];
  std::snprintf(b, sizeof b, "%.*f", decimals, v);
  return b;
}

uint64_t sizeOf(const std::string& path) {
  std::error_code ec;
  const auto n = std::filesystem::file_size(std::filesystem::u8path(path), ec);
  return ec ? 0 : static_cast<uint64_t>(n);
}

void removeRecording(const std::string& base) {
  std::error_code ec;
  std::filesystem::remove(std::filesystem::u8path(base + ".sigmf-data"), ec);
  std::filesystem::remove(std::filesystem::u8path(base + ".sigmf-meta"), ec);
}

}  // namespace

bool parseAutoRecordWords(const std::string& text, std::vector<std::string>* words) {
  std::vector<std::string> out;
  for (const auto& p : pieces(text)) {
    if (p.size() > 40) return false;
    bool dup = false;
    for (const auto& w : out) dup = dup || lower(w) == lower(p);
    if (!dup) out.push_back(p);
  }
  if (out.size() > 32) return false;
  if (words) *words = out;
  return true;
}

bool parseAutoRecordRanges(const std::string& text, std::vector<std::pair<double, double>>* rangesHz) {
  std::vector<std::pair<double, double>> out;
  for (const auto& p : pieces(text)) {
    // "7000-7300": the dash after the first number (a number may not be
    // negative here).
    const std::size_t dash = p.find('-', 1);
    if (dash == std::string::npos) return false;
    const std::string a = trim(p.substr(0, dash)), b = trim(p.substr(dash + 1));
    char* end = nullptr;
    const double lo = std::strtod(a.c_str(), &end);
    if (a.empty() || *end) return false;
    const double hi = std::strtod(b.c_str(), &end);
    if (b.empty() || *end) return false;
    if (!(lo >= 0 && hi > lo && hi <= 2e6)) return false;  // kHz, up to 2 GHz
    out.emplace_back(lo * 1000.0, hi * 1000.0);
  }
  if (out.size() > 32) return false;
  if (rangesHz) *rangesHz = out;
  return true;
}

// ------------------------------------------------------------- shared ----

void AutoRecordShared::configure(const AutoRecordRules& rules, const std::string& folder) {
  // The folder's automatic recordings (the names begin with the time: in
  // order of the name is oldest first); leftovers of a crash deleted, once.
  std::map<std::string, uint64_t> sizes;
  bool clean;
  {
    std::lock_guard<std::mutex> l(mu_);
    clean = !folder.empty() && folder != cleaned_;
    if (clean) cleaned_ = folder;
    ++reading_;
  }
  if (!folder.empty()) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(std::filesystem::u8path(folder), ec), end; !ec && it != end; it.increment(ec)) {
      const std::string name = it->path().filename().u8string();
      if (name.rfind("partial_", 0) == 0) {
        std::error_code ec2;
        if (clean) std::filesystem::remove(it->path(), ec2);
        continue;
      }
      for (const char* ext : {".sigmf-data", ".sigmf-meta"}) {
        const std::string e = ext;
        if (name.size() > e.size() && name.compare(name.size() - e.size(), e.size(), e) == 0) {
          const std::string base = it->path().u8string();
          sizes[base.substr(0, base.size() - e.size())] += sizeOf(base);
        }
      }
    }
  }
  std::lock_guard<std::mutex> l(mu_);
  rules_ = rules;
  folder_ = folder;
  ++generation_;
  // (The reading may have missed them, or met them half renamed.)
  for (const auto& f : keptMeanwhile_) sizes[f.base] = f.bytes;
  for (const auto& b : goneMeanwhile_) sizes.erase(b);
  if (--reading_ == 0) {
    keptMeanwhile_.clear();
    goneMeanwhile_.clear();
  }
  files_.clear();
  usedBytes_ = 0;
  for (const auto& [base, bytes] : sizes) {
    files_.push_back({base, bytes});
    usedBytes_ += bytes;
  }
  error_.clear();
}

AutoRecordRules AutoRecordShared::rules(uint64_t* generation) const {
  std::lock_guard<std::mutex> l(mu_);
  if (generation) *generation = generation_;
  return rules_;
}

std::string AutoRecordShared::folder() const {
  std::lock_guard<std::mutex> l(mu_);
  return folder_;
}

bool AutoRecordShared::fullLocked() const {
  return !rules_.deleteOldest && rules_.maxMegabytes > 0 && static_cast<double>(usedBytes_) >= rules_.maxMegabytes * 1e6;
}

bool AutoRecordShared::roomLocked(double utc, std::string* why) const {
  seen_ = std::max(seen_, utc);
  int hour = 0;
  for (double t : keptAt_)
    if (std::fabs(utc - t) < 3600.0) ++hour;
  if (rules_.perHour > 0 && hour >= rules_.perHour) {
    if (why) *why = "per_hour";
    return false;
  }
  if (fullLocked()) {
    if (why) *why = "full";
    return false;
  }
  return true;
}

bool AutoRecordShared::mayStart(double utc, std::string* why) const {
  std::lock_guard<std::mutex> l(mu_);
  return roomLocked(utc, why);
}

bool AutoRecordShared::admit(double utc, std::string* why) {
  std::lock_guard<std::mutex> l(mu_);
  if (!roomLocked(utc, why)) return false;
  keptAt_.push_back(utc);
  while (!keptAt_.empty() && (keptAt_.size() > 2000 || utc - keptAt_.front() > 3600.0)) keptAt_.pop_front();
  return true;
}

void AutoRecordShared::unadmit(double utc) {
  std::lock_guard<std::mutex> l(mu_);
  for (auto it = keptAt_.rbegin(); it != keptAt_.rend(); ++it)
    if (*it == utc) {
      keptAt_.erase(std::next(it).base());
      break;
    }
}

void AutoRecordShared::began() {
  std::lock_guard<std::mutex> l(mu_);
  ++running_;
}

void AutoRecordShared::ended(bool kept, const std::string& base, uint64_t bytes, double utc, double hz, double widthHz,
                             double seconds, const std::string& what) {
  std::vector<std::string> remove;
  {
    std::lock_guard<std::mutex> l(mu_);
    running_ = std::max(0, running_ - 1);
    seen_ = std::max(seen_, utc);
    if (!kept) {
      ++dropped_;
      return;
    }
    ++kept_;
    recent_.push_back({hz, widthHz, utc});
    const double span = std::max(60.0, rules_.againMinutes * 60.0);
    while (!recent_.empty() && (recent_.size() > 2000 || utc - recent_.front().utc > span)) recent_.pop_front();
    // Already there if configure() read the folder just before this.
    const auto same = std::find_if(files_.rbegin(), files_.rend(), [&](const File& f) { return f.base == base; });
    if (same != files_.rend()) {
      usedBytes_ -= std::min(usedBytes_, same->bytes);
      same->bytes = bytes;
    } else {
      files_.push_back({base, bytes});
    }
    usedBytes_ += bytes;
    if (reading_) keptMeanwhile_.push_back({base, bytes});
    lastFile_ = std::filesystem::u8path(base).filename().u8string();
    lastWhat_ = what;
    lastHz_ = hz;
    lastSeconds_ = seconds;
    error_.clear();
    // Room made: the oldest automatic recordings go, never the newest.
    if (rules_.deleteOldest && rules_.maxMegabytes > 0) {
      const auto cap = static_cast<uint64_t>(rules_.maxMegabytes * 1e6);
      while (usedBytes_ > cap && files_.size() > 1) {
        remove.push_back(files_.front().base);
        usedBytes_ -= std::min(usedBytes_, files_.front().bytes);
        files_.pop_front();
        if (reading_) goneMeanwhile_.push_back(remove.back());
      }
    }
  }
  for (const auto& b : remove) removeRecording(b);
}

void AutoRecordShared::failed(const std::string& why) {
  std::lock_guard<std::mutex> l(mu_);
  error_ = why;
}

bool AutoRecordShared::recentlyRecorded(double hz, double widthHz, double utc) const {
  std::lock_guard<std::mutex> l(mu_);
  const double span = rules_.againMinutes * 60.0;
  if (span <= 0) return false;
  for (const auto& r : recent_)
    if (std::fabs(utc - r.utc) < span && std::fabs(hz - r.hz) <= std::max(500.0, (widthHz + r.widthHz) / 2.0))
      return true;
  return false;
}

std::string AutoRecordShared::json() const {
  std::lock_guard<std::mutex> l(mu_);
  int hour = 0;
  for (double t : keptAt_)
    if (std::fabs(seen_ - t) < 3600.0) ++hour;
  std::string out = std::string("{\"on\":") + (rules_.on ? "true" : "false") + ",\"folder\":" + jsonQuote(folder_) +
                    ",\"whole_band\":" + (rules_.wholeBand ? "true" : "false") + ",\"kept_hour\":" + std::to_string(hour) +
                    ",\"per_hour\":" + std::to_string(rules_.perHour) +
                    ",\"used_mb\":" + fixed(static_cast<double>(usedBytes_) / 1e6, 1) +
                    ",\"max_mb\":" + fixed(rules_.maxMegabytes, 0) + ",\"full\":" + (fullLocked() ? "true" : "false") +
                    ",\"kept\":" + std::to_string(kept_) + ",\"dropped\":" + std::to_string(dropped_) +
                    ",\"running\":" + std::to_string(running_) + ",\"error\":" + jsonQuote(error_);
  if (!lastFile_.empty())
    out += ",\"last\":{\"file\":" + jsonQuote(lastFile_) + ",\"what\":" + jsonQuote(lastWhat_) +
           ",\"hz\":" + fixed(lastHz_, 0) + ",\"seconds\":" + fixed(lastSeconds_, 1) + "}";
  return out + "}";
}

// ----------------------------------------------------------- recorder ----

struct AutoRecorder::Part {
  double startUtc = 0, lastUtc = 0, hz = 0, bwHz = 0;
  float snr = -1000;
  bool carrier = false, ended = false;
};

struct AutoRecorder::Watch {
  Part part;
  std::set<std::string> names;
  std::string firstDecoder;
  bool decoded = false;
  bool recorded = false;  // a recording has it
  bool skip = false;      // never to be recorded (outside the ranges, a digital sub-band)
};

struct AutoRecorder::Rec {
  uint64_t serial = 0;
  bool band = false;                // the whole band (else one emission's channel)
  std::map<uint64_t, Part> parts;   // the emissions it has
  std::set<std::string> names;      // what the decoders, the measurements and the model call them
  std::string firstDecoder;
  bool decoded = false, subBand = false;
  int tap = 0;                      // the channel (narrow)
  double hz = 0;                    // the channel's centre; the band's: the first emission's
  double rate = 0, centreHz = 0;    // of the samples written
  SigmfWriter writer;
  std::string base;                 // partial_*, renamed when kept
  double firstUtc = -1, lastUtc = 0;  // signal time of the first sample and just after the last
  double endAt = 0;                 // signal time it ends (0: an emission is on the air)
  bool done = false;
};

AutoRecorder::AutoRecorder(int rx, AutoRecordShared& shared, std::function<void()> changed)
    : rx_(rx), shared_(shared), changed_(std::move(changed)) {}

AutoRecorder::~AutoRecorder() {
  // What is still open is not judged now (no pipeline, no rules): deleted.
  for (auto& r : recs_) {
    if (r->done) continue;
    std::string err;
    r->writer.close(&err);
    removeRecording(r->base);
    shared_.ended(false, "", 0, now_, r->hz, 0, 0, "");
  }
}

void AutoRecorder::loadRules(Pipeline* p) {
  uint64_t gen = 0;
  const AutoRecordRules rules = shared_.rules(&gen);
  if (gen == generation_) return;
  if (generation_ != ~0ull) finishAll(p);  // judged under the rules they began with
  generation_ = gen;
  rules_ = rules;
  folder_ = shared_.folder();
  doneIds_.clear();
  for (auto& [id, w] : watch_) w->skip = false;
  if (!rules_.on) watch_.clear();
  if (!rules_.on || !rules_.wholeBand) {
    ring_.clear();
    ringBytes_ = 0;
  }
}

bool AutoRecorder::inRange(double hz) const {
  if (rules_.rangesHz.empty()) return true;
  for (const auto& [lo, hi] : rules_.rangesHz)
    if (hz >= lo && hz <= hi) return true;
  return false;
}

// FT8/FT4/WSPR traffic is recorded only when asked for by name.
bool AutoRecorder::subBandWanted() const {
  for (const auto& w : rules_.match) {
    const std::string l = lower(w);
    if (l == "ft8" || l == "ft4" || l == "wspr") return true;
  }
  return false;
}

bool AutoRecorder::nearRunning(double hz) const {
  for (const auto& r : recs_)
    if (!r->done && !r->band && std::fabs(r->hz - hz) < 1000.0) return true;
  return false;
}

AutoRecorder::Rec* AutoRecorder::recFor(uint64_t id) {
  for (auto& r : recs_)
    if (!r->done && r->parts.count(id)) return r.get();
  return nullptr;
}

void AutoRecorder::merge(Rec& r, uint64_t id, const Watch& w) {
  Part& p = r.parts[id];
  const bool ended = p.ended, carrier = p.carrier || w.part.carrier;
  p = w.part;
  p.ended = ended;
  p.carrier = carrier;
  r.names.insert(w.names.begin(), w.names.end());
  r.decoded = r.decoded || w.decoded;
  if (r.firstDecoder.empty()) r.firstDecoder = w.firstDecoder;
}

std::string AutoRecorder::partialBase(double hz, double utc) {
  const std::string name = "partial_" + std::to_string(rx_) + "_" + std::to_string(serial_) + "_" + fileStamp(utc) + "_" +
                           fixed(hz / 1000.0, 1) + "kHz";
  return (std::filesystem::u8path(folder_) / std::filesystem::u8path(name)).u8string();
}

void AutoRecorder::emission(Pipeline& p, Pipeline::EmissionEvent k, const Emission& e, const std::string& label) {
  if (!rules_.on) return;
  auto& slot = watch_[e.id];
  if (!slot) slot = std::make_unique<Watch>();
  Watch& w = *slot;
  if (w.part.startUtc == 0) w.part.startUtc = e.startUtc;
  w.part.lastUtc = std::max(w.part.lastUtc, e.endUtc);
  w.part.hz = e.centreHz;
  w.part.bwHz = e.bandwidthHz();
  w.part.snr = std::max(w.part.snr, e.peakSnrDb);
  if (!label.empty()) {
    w.names.insert(label);
    w.decoded = true;
    if (w.firstDecoder.empty()) w.firstDecoder = label;
  }
  Rec* r = recFor(e.id);
  if (!r && k == Pipeline::EmissionEvent::Started) {
    // A recording finishing here takes it over: it came back.
    for (auto& q : recs_) {
      if (q->done || q->endAt <= 0) continue;
      bool near = false;
      for (const auto& [id, part] : q->parts)
        near = near || std::fabs(part.hz - e.centreHz) <= std::max(150.0, e.bandwidthHz() / 2.0 + 50.0);
      if (near && (q->band || std::fabs(q->hz - e.centreHz) + e.bandwidthHz() / 2.0 < kNarrowWidthHz / 2.0)) {
        r = q.get();
        r->endAt = 0;
        break;
      }
    }
  }
  if (r) {
    merge(*r, e.id, w);
    w.recorded = true;
    if (k == Pipeline::EmissionEvent::Ended) {
      r->parts[e.id].ended = true;
      bool all = true;
      double last = 0;
      for (const auto& [id, part] : r->parts) {
        all = all && part.ended;
        last = std::max(last, part.lastUtc);
      }
      if (all) r->endAt = last + kTailSeconds;
    }
  } else if (k == Pipeline::EmissionEvent::Started && !rules_.wholeBand) {
    tryNarrow(p, e.id);
  }
  if (k == Pipeline::EmissionEvent::Ended) {
    watch_.erase(e.id);
    doneIds_.erase(e.id);
  }
}

void AutoRecorder::features(uint64_t id, const EmissionFeatures& f) {
  if (!rules_.on) return;
  std::set<std::string> names;
  if (!f.modulation.empty()) names.insert(f.modulation);
  if (f.predictedSure && !f.predicted.empty()) names.insert(f.predicted);
  for (std::size_t i = 0; i < f.consistent.size() && i < 3; ++i) names.insert(f.consistent[i].mode);
  const bool carrier = f.modulation == "carrier";
  auto it = watch_.find(id);
  if (it != watch_.end()) {
    it->second->names.insert(names.begin(), names.end());
    it->second->part.carrier = carrier;
  }
  if (Rec* r = recFor(id)) {
    r->names.insert(names.begin(), names.end());
    r->parts[id].carrier = carrier;
  }
}

void AutoRecorder::decoded(uint64_t id, const std::string& decoder, double freqHz) {
  if (!rules_.on || decoder.empty()) return;
  auto mark = [&decoder](std::set<std::string>& names, bool& decodedFlag, std::string& first) {
    names.insert(decoder);
    decodedFlag = true;
    if (first.empty()) first = decoder;
  };
  if (id) {
    auto it = watch_.find(id);
    if (it != watch_.end()) mark(it->second->names, it->second->decoded, it->second->firstDecoder);
  }
  for (auto& r : recs_) {
    if (r->done) continue;
    double width = 0;
    for (const auto& [pid, part] : r->parts) width = std::max(width, part.bwHz);
    const bool here = r->parts.count(id) ||
                      (freqHz > 0 && !r->band && std::fabs(freqHz - r->hz) <= std::max(100.0, width / 2.0 + 50.0));
    if (here) mark(r->names, r->decoded, r->firstDecoder);
  }
}

void AutoRecorder::tryNarrow(Pipeline& p, uint64_t id) {
  auto it = watch_.find(id);
  if (it == watch_.end() || folder_.empty()) return;
  Watch& w = *it->second;
  if (w.skip || w.recorded || doneIds_.count(id)) return;
  const double hz = w.part.hz, bw = w.part.bwHz;
  const bool subBand = p.inDigitalSubBand(hz);
  if (!inRange(hz) || (subBand && !subBandWanted())) {
    w.skip = true;
    return;
  }
  // Far wider than wanted: not yet (the first estimates of the width vary).
  if (rules_.maxBandwidthHz > 0 && bw > 2.0 * rules_.maxBandwidthHz + 500.0) return;
  // A line of interference near the receiver, measured here before, on a
  // comb of them: not recorded. It would be deleted once labelled, or kept
  // as unknown when it ends before that, and would hold one of the
  // kMaxNarrow places meanwhile (100 of the user's 547 automatic recordings
  // of 2026-12-01 were such lines). Asked again every second: it may widen.
  if (bw <= 150 && p.knownInterference(hz, bw, w.part.startUtc)) return;
  int narrow = 0;
  for (const auto& r : recs_)
    if (!r->done && !r->band) ++narrow;
  if (narrow >= kMaxNarrow || nearRunning(hz)) return;
  if (shared_.recentlyRecorded(hz, bw, now_)) return;
  std::string why;
  if (!shared_.mayStart(now_, &why)) return;
  const double rate = p.channelRate();
  if (!(rate > 0)) return;
  auto rec = std::make_unique<Rec>();
  rec->serial = ++serial_;
  rec->hz = hz;
  rec->rate = rate;
  rec->centreHz = hz;
  rec->subBand = subBand;
  rec->base = partialBase(hz, w.part.startUtc);
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::u8path(folder_), ec);
  SigmfWriter::Global g;
  g.sampleRate = rate;
  g.hardware = hardware_;
  g.recorder = "hf_classifier (automatic recording)";
  g.description = "automatic recording: the 10 kHz around an emission at " + fixed(hz / 1000.0, 3) + " kHz";
  g.datatype = "cf32_le";
  std::string err;
  if (!rec->writer.open(rec->base, g, &err)) {
    shared_.failed("cannot_write");
    return;
  }
  merge(*rec, id, w);
  w.recorded = true;
  shared_.began();
  Rec* r = rec.get();
  recs_.push_back(std::move(rec));
  const uint64_t serial = r->serial;
  // The replay (the moments before the detection) arrives at once, then
  // every block's part.
  r->tap = p.addTap(hz, kNarrowWidthHz, kReplaySeconds,
                    [this, serial](const cfloat* s, std::size_t n, double utc) { onTap(serial, s, n, utc); });
  if (!r->tap) finish(*r, "no_tap");
  publish();
}

void AutoRecorder::onTap(uint64_t serial, const cfloat* s, std::size_t n, double utc) {
  Rec* r = nullptr;
  for (auto& q : recs_)
    if (q->serial == serial) r = q.get();
  if (!r || r->done) return;
  if (n == 0) {
    r->tap = 0;  // gone with the pipeline's channel
    finish(*r, "ended");
    return;
  }
  // A new capture segment after a gap in the IQ.
  const bool fresh = r->firstUtc < 0 || std::fabs(utc - r->lastUtc) > 2.0 / r->rate + 0.001;
  if (!r->writer.write(s, n, fresh, r->hz, utc)) {
    shared_.failed("cannot_write");
    finish(*r, "cannot_write");
    return;
  }
  if (r->firstUtc < 0) r->firstUtc = utc;
  r->lastUtc = utc + static_cast<double>(n) / r->rate;
  if (r->endAt > 0 && r->lastUtc >= r->endAt) finish(*r, "ended");
  else if (r->lastUtc - r->firstUtc >= rules_.maxSeconds) finish(*r, "longest");
}

void AutoRecorder::writeBand(Rec& r, const Block& b) {
  const std::size_t pairs = b.iq.size() / 2;
  const bool fresh = r.firstUtc < 0 || b.centreHz != r.centreHz || std::fabs(b.utc - r.lastUtc) > 2.0 / r.rate + 0.001;
  if (!r.writer.write(b.iq.data(), pairs, fresh, b.centreHz, b.utc)) {
    shared_.failed("cannot_write");
    finish(r, "cannot_write");
    return;
  }
  if (r.firstUtc < 0) r.firstUtc = b.utc;
  r.lastUtc = b.utc + static_cast<double>(pairs) / r.rate;
  r.centreHz = b.centreHz;
}

void AutoRecorder::tryBand(Pipeline& p, double rate) {
  if (folder_.empty() || ring_.empty()) return;
  for (auto& [id, wp] : watch_) {
    Watch& w = *wp;
    if (w.skip || w.recorded || doneIds_.count(id)) continue;
    const bool subBand = p.inDigitalSubBand(w.part.hz);
    if (!inRange(w.part.hz) || (subBand && !subBandWanted())) {
      w.skip = true;
      continue;
    }
    // A known line of interference (tryNarrow): no whole band for it.
    if (w.part.bwHz <= 150 && p.knownInterference(w.part.hz, w.part.bwHz, w.part.startUtc)) continue;
    // On the air long enough and fitting so far (judged again at the end).
    Rec cand;
    cand.parts[id] = w.part;
    cand.names = w.names;
    cand.decoded = w.decoded;
    cand.subBand = subBand;
    std::string what;
    if (!judge(cand, &what)) continue;
    if (shared_.recentlyRecorded(w.part.hz, w.part.bwHz, now_)) continue;
    std::string why;
    if (!shared_.mayStart(now_, &why)) return;
    auto rec = std::make_unique<Rec>();
    rec->serial = ++serial_;
    rec->band = true;
    rec->hz = w.part.hz;
    rec->rate = rate;
    rec->subBand = subBand;
    rec->base = partialBase(w.part.hz, w.part.startUtc);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(folder_), ec);
    SigmfWriter::Global g;
    g.sampleRate = rate;
    g.hardware = hardware_;
    g.recorder = "hf_classifier (automatic recording)";
    g.description = "automatic recording of the whole band, for an emission at " + fixed(w.part.hz / 1000.0, 3) + " kHz";
    std::string err;
    if (!rec->writer.open(rec->base, g, &err)) {
      shared_.failed("cannot_write");
      return;
    }
    merge(*rec, id, w);
    w.recorded = true;
    shared_.began();
    Rec* r = rec.get();
    recs_.push_back(std::move(rec));
    // From kPreRollSeconds before the emission's start, as far as the
    // buffer goes (the newest block included).
    const double from = w.part.startUtc - kPreRollSeconds;
    for (const Block& b : ring_) {
      if (r->done) break;
      if (b.rate != rate || b.utc + static_cast<double>(b.iq.size() / 2) / b.rate < from) continue;
      writeBand(*r, b);
    }
    publish();
    return;
  }
}

void AutoRecorder::block(Pipeline& p, const int16_t* iq, std::size_t pairs, double rate, double centreHz, double utc,
                         bool manual, const std::string& hardware) {
  if (!(rate > 0)) return;
  if (hardware != hardware_) hardware_ = hardware;
  now_ = utc + static_cast<double>(pairs) / rate;
  loadRules(&p);
  if (!rules_.on) {
    sweep(&p);
    return;
  }
  if (rules_.wholeBand) {
    Block b;
    b.iq.assign(iq, iq + 2 * pairs);
    b.rate = rate;
    b.centreHz = centreHz;
    b.utc = utc;
    ringBytes_ += b.iq.size() * sizeof(int16_t);
    ring_.push_back(std::move(b));
    const double keep = rules_.minSeconds + kPreRollSeconds + 1.0;
    while (ring_.size() > 1 && (ringBytes_ > kMaxRingBytes || ring_.front().utc < now_ - keep)) {
      ringBytes_ -= ring_.front().iq.size() * sizeof(int16_t);
      ring_.pop_front();
    }
    Rec* band = nullptr;
    for (auto& r : recs_)
      if (!r->done && r->band) band = r.get();
    if (band) {
      if (manual) finish(*band, "manual");
      else if (rate != band->rate) finish(*band, "rate_changed");
      else {
        writeBand(*band, ring_.back());
        if (!band->done && band->endAt > 0 && band->lastUtc >= band->endAt) finish(*band, "ended");
        else if (!band->done && band->lastUtc - band->firstUtc >= rules_.maxSeconds) finish(*band, "longest");
      }
    } else if (!manual) {
      tryBand(p, rate);
    }
  } else if (now_ - lastRetry_ >= 1.0 || now_ < lastRetry_) {
    // Emissions that could not start (limits, every slot busy) may now.
    lastRetry_ = now_;
    std::vector<uint64_t> ids;
    for (const auto& [id, w] : watch_)
      if (!w->recorded && !w->skip) ids.push_back(id);
    for (uint64_t id : ids) tryNarrow(p, id);
  }
  sweep(&p);
}

void AutoRecorder::finishAll(Pipeline* p) {
  for (auto& r : recs_)
    if (!r->done) finish(*r, "stopped");
  sweep(p);
}

bool AutoRecorder::judge(const Rec& r, std::string* what) const {
  if (r.parts.empty()) return false;
  double start = 1e300, last = -1e300, bw = 0;
  float snr = -1000;
  bool carrier = true;
  for (const auto& [id, p] : r.parts) {
    start = std::min(start, p.startUtc);
    last = std::max(last, p.lastUtc);
    bw = std::max(bw, p.bwHz);
    snr = std::max(snr, p.snr);
    carrier = carrier && p.carrier;
  }
  if (last - start < rules_.minSeconds) return false;
  if (snr < rules_.minSnrDb) return false;
  if (rules_.minBandwidthHz > 0 && bw < rules_.minBandwidthHz) return false;
  if (rules_.maxBandwidthHz > 0 && bw > rules_.maxBandwidthHz) return false;
  const std::string m = matched(r.names);
  if (!m.empty()) {
    *what = m;
    return true;
  }
  if (rules_.unknown && !r.decoded && !carrier && !r.subBand) {
    *what = "unknown";
    return true;
  }
  // "Everything" is every station, not the lines of the interference model
  // (a match word naming "Interference" still records them).
  if (rules_.everything && r.firstDecoder != "Interference") {
    *what = !r.firstDecoder.empty() ? r.firstDecoder : "emission";
    return true;
  }
  return false;
}

std::string AutoRecorder::matched(const std::set<std::string>& names) const {
  for (const auto& word : rules_.match) {
    const std::string w = lower(word);
    for (const auto& n : names) {
      const std::string l = lower(n);
      if (l == w || hasWord(l, w)) return word;
    }
  }
  return "";
}

void AutoRecorder::finish(Rec& r, const char* why) {
  if (r.done) return;
  r.done = true;
  // Still on the air (the longest recording, new rules): not again.
  for (const auto& [id, part] : r.parts)
    if (!part.ended) doneIds_.insert(id);
  std::string what;
  const uint64_t samples = r.writer.samplesWritten();
  bool keep = samples > 0 && judge(r, &what);
  // Within the limits (the hour's number, the megabytes): counted now.
  std::string refused;
  const bool admitted = keep && shared_.admit(now_, &refused);
  keep = keep && admitted;
  const double seconds = r.rate > 0 ? static_cast<double>(samples) / r.rate : 0;
  double bw = 0, start = 1e300, last = 0;
  float snr = -1000;
  for (const auto& [id, part] : r.parts) {
    bw = std::max(bw, part.bwHz);
    snr = std::max(snr, part.snr);
    start = std::min(start, part.startUtc);
    last = std::max(last, part.lastUtc);
  }
  if (keep) {
    std::string names;
    for (const auto& n : r.names) names += (names.empty() ? "" : ", ") + n;
    r.writer.annotate(0, samples, what,
                      "automatic recording (" + std::string(why) + "); on the air " + fixed(last - start, 1) + " s, " +
                          fixed(bw, 0) + " Hz wide, peak SNR " + fixed(snr, 1) + " dB" +
                          (names.empty() ? std::string() : "; called: " + names));
  }
  std::string err;
  const bool closed = r.writer.close(&err);
  std::string finalBase;
  uint64_t bytes = 0;
  bool kept = false;
  if (keep && closed) {
    const std::string stem = fileStamp(r.firstUtc > 0 ? r.firstUtc : start) + "_" + fileWord(what) + "_" + fixed(r.hz / 1000.0, 1) + "kHz";
    const auto dir = std::filesystem::u8path(folder_);
    finalBase = (dir / std::filesystem::u8path(stem)).u8string();
    std::error_code ec;
    for (int k = 2; k < 100 && (std::filesystem::exists(std::filesystem::u8path(finalBase + ".sigmf-data"), ec) ||
                                std::filesystem::exists(std::filesystem::u8path(finalBase + ".sigmf-meta"), ec));
         ++k)
      finalBase = (dir / std::filesystem::u8path(stem + "-" + std::to_string(k))).u8string();
    std::error_code e1, e2;
    std::filesystem::rename(std::filesystem::u8path(r.base + ".sigmf-data"), std::filesystem::u8path(finalBase + ".sigmf-data"), e1);
    if (!e1)
      std::filesystem::rename(std::filesystem::u8path(r.base + ".sigmf-meta"), std::filesystem::u8path(finalBase + ".sigmf-meta"), e2);
    kept = !e1 && !e2;
    if (kept) bytes = sizeOf(finalBase + ".sigmf-data") + sizeOf(finalBase + ".sigmf-meta");
    else removeRecording(finalBase);
  }
  if (!kept) removeRecording(r.base);
  if (admitted && !kept) shared_.unadmit(now_);
  if (!closed || (keep && !kept)) shared_.failed("cannot_write");
  shared_.ended(kept, finalBase, bytes, now_, r.hz, bw, seconds, what);
  publish();
}

void AutoRecorder::sweep(Pipeline* p) {
  for (auto it = recs_.begin(); it != recs_.end();) {
    if (!(*it)->done) {
      ++it;
      continue;
    }
    if ((*it)->tap && p) p->removeTap((*it)->tap);
    it = recs_.erase(it);
  }
  updateInfo();
}

// The recordings running and their seconds, for the UI.
void AutoRecorder::updateInfo() {
  std::string json = "[";
  int n = 0;
  for (const auto& r : recs_) {
    if (r->done) continue;
    std::string what = matched(r->names);
    if (what.empty()) what = r->firstDecoder;
    json += std::string(n++ ? "," : "") + "{\"rx\":" + std::to_string(rx_) + ",\"hz\":" + fixed(r->hz, 0) +
            ",\"seconds\":" + fixed(r->firstUtc < 0 ? 0.0 : r->lastUtc - r->firstUtc, 1) +
            ",\"band\":" + (r->band ? "true" : "false") + ",\"what\":" + jsonQuote(what) + "}";
  }
  json += "]";
  std::lock_guard<std::mutex> l(infoMu_);
  runningJson_ = json;
  runningCount_ = n;
}

void AutoRecorder::publish() {
  updateInfo();
  if (changed_) changed_();
}

std::string AutoRecorder::runningJson() const {
  std::lock_guard<std::mutex> l(infoMu_);
  return runningJson_;
}

int AutoRecorder::running() const {
  std::lock_guard<std::mutex> l(infoMu_);
  return runningCount_;
}

}  // namespace hfc
