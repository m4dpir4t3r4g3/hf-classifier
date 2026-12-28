#include "hfc/transcriber.hpp"
#include "hfc/voice_clean.hpp"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef HFC_HAVE_WHISPER
#include "ggml-backend.h"
#include "whisper.h"
#endif

namespace hfc {

namespace {

constexpr double kRate = 16000;      // whisper's
constexpr std::size_t kFrame = 320;  // 20 ms
constexpr double kPi = 3.14159265358979323846;

// Phrases whisper writes on noise and silence: the closing lines of the
// subtitles it was trained on. Matched anywhere in a line, case as written.
const char* const kHallucinations[] = {
    "Продолжение следует", "Субтитры", "субтитр", "DimaTorzok", "Спасибо за просмотр", "Подписывайтесь на канал",
    "Абонирайте се", "Благодаря за гледането", "Thanks for watching", "Thank you for watching", "Please subscribe",
    "Amara.org", "Subtitles by", "Дякую за перегляд", "Untertitel", "Sous-titres",
};

std::string trim(const std::string& s) {
  std::size_t a = 0, b = s.size();
  while (a < b && static_cast<unsigned char>(s[a]) <= ' ') ++a;
  while (b > a && static_cast<unsigned char>(s[b - 1]) <= ' ') --b;
  return s.substr(a, b - a);
}

// Low-pass (windowed sinc) then linear interpolation to 16 kHz.
class Resampler {
 public:
  void reset(double rate) {
    rate_ = rate;
    step_ = rate / kRate;
    const double fc = std::min(7000.0, rate * 0.45) / rate;
    const int taps = 63;
    h_.assign(taps, 0.0f);
    double sum = 0;
    for (int i = 0; i < taps; ++i) {
      const double m = i - (taps - 1) / 2.0;
      const double sinc = m == 0 ? 2 * fc : std::sin(2 * kPi * fc * m) / (kPi * m);
      const double w = 0.42 - 0.5 * std::cos(2 * kPi * i / (taps - 1)) + 0.08 * std::cos(4 * kPi * i / (taps - 1));
      h_[static_cast<std::size_t>(i)] = static_cast<float>(sinc * w);
      sum += sinc * w;
    }
    for (float& v : h_) v = static_cast<float>(v / sum);
    hist_.assign(h_.size(), 0.0f);
    filt_.clear();
    pos_ = 0;
  }
  double rate() const { return rate_; }
  // Appends the 16 kHz samples that `x` completes to `out`.
  void process(const float* x, std::size_t n, std::vector<float>& out) {
    const std::size_t taps = h_.size();
    for (std::size_t i = 0; i < n; ++i) {
      hist_.erase(hist_.begin());
      hist_.push_back(x[i]);
      if (step_ <= 1.0) {  // (no filter needed going up)
        filt_.push_back(hist_[taps / 2]);
      } else {
        float acc = 0;
        for (std::size_t k = 0; k < taps; ++k) acc += h_[k] * hist_[k];
        filt_.push_back(acc);
      }
    }
    while (pos_ + 1 < static_cast<double>(filt_.size())) {
      const auto i0 = static_cast<std::size_t>(pos_);
      const double fr = pos_ - static_cast<double>(i0);
      out.push_back(static_cast<float>(filt_[i0] * (1 - fr) + filt_[i0 + 1] * fr));
      pos_ += step_;
    }
    const auto drop = std::min(filt_.size(), static_cast<std::size_t>(pos_));
    filt_.erase(filt_.begin(), filt_.begin() + static_cast<std::ptrdiff_t>(drop));
    pos_ -= static_cast<double>(drop);
  }

 private:
  double rate_ = 0, step_ = 1, pos_ = 0;
  std::vector<float> h_, hist_;
  std::deque<float> filt_;
};

struct Segment {
  std::vector<float> audio;
  double utc = 0;
};

}  // namespace

bool transcriptLooksInvented(const std::string& raw) {
  const std::string t = trim(raw);
  if (t.empty()) return true;
  // Only a remark in brackets, parentheses or asterisks, or music signs.
  const char open = t.front(), close = t.back();
  if ((open == '[' && close == ']') || (open == '(' && close == ')') || (open == '*' && close == '*')) return true;
  bool letters = false;
  for (unsigned char c : t)
    if (c >= 0x80 || std::isalnum(c)) letters = true;
  if (!letters) return true;
  if (t.find("\xE2\x99\xAA") != std::string::npos || t.find("\xE2\x99\xAB") != std::string::npos) return true;  // ♪ ♫
  for (const char* h : kHallucinations)
    if (t.find(h) != std::string::npos) return true;
  return false;
}

struct Transcriber::Impl {
  // Set by start(), read by the worker.
  TranscriberConfig cfg;
  LineFn onLine;
  StateFn onState;
  std::string vadPath;

  mutable std::mutex m;
  std::condition_variable cv;
  std::deque<Segment> queue;
  bool running = false, stopping = false, busy = false;
  std::atomic<bool> abort{false};
  std::string state = "off", language;
  std::string fixedLanguage;          // "auto": the language agreed on
  std::map<std::string, int> votes;   // "auto": stretches with speech per language
  double dropped = 0;
  std::thread worker;

  // The cutting (addAudio's caller; under `cutMu`).
  std::mutex cutMu;
  Resampler rs;
  std::unique_ptr<VoiceCleaner> cleaner = std::make_unique<VoiceCleaner>(kRate);
  std::vector<float> raw;       // 16 kHz before cleaning
  std::vector<float> pending;   // 16 kHz, not yet a whole frame
  double pendingUtc = 0;        // of pending[0]
  Segment seg;                  // the current stretch
  std::vector<float> frameDb;   // the last 5 s of frame levels, for the noise floor
  std::size_t speechFrames = 0, quietRun = 0;
  std::vector<std::string> recent;  // the last lines (worker)

  void setState(const std::string& s) {
    StateFn fn;
    {
      std::lock_guard<std::mutex> l(m);
      if (state == s) return;
      state = s;
      fn = onState;
      cv.notify_all();
    }
    if (fn) fn(s);
  }

  void enqueue(Segment s) {
    std::lock_guard<std::mutex> l(m);
    if (!running || stopping) return;
    while (cfg.dropWhenBehind && static_cast<int>(queue.size()) >= kQueue) {
      dropped += static_cast<double>(queue.front().audio.size()) / kRate;
      queue.pop_front();
    }
    queue.push_back(std::move(s));
    cv.notify_all();
  }

  // The current stretch ends `keepTail` samples before its end; that tail
  // starts the next one.
  void endSegment(std::size_t keepTail) {
    keepTail = std::min(keepTail, seg.audio.size());
    Segment next;
    next.audio.assign(seg.audio.end() - static_cast<std::ptrdiff_t>(keepTail), seg.audio.end());
    next.utc = seg.utc + static_cast<double>(seg.audio.size() - keepTail) / kRate;
    seg.audio.resize(seg.audio.size() - keepTail);
    if (static_cast<double>(speechFrames * kFrame) / kRate >= kMinSpeechSeconds) enqueue(std::move(seg));
    seg = std::move(next);
    speechFrames = 0;
    quietRun = 0;
  }

  void frame(const float* x, double utc) {
    double e = 1e-12;
    for (std::size_t i = 0; i < kFrame; ++i) e += static_cast<double>(x[i]) * x[i];
    const float db = static_cast<float>(10 * std::log10(e / kFrame));
    frameDb.push_back(db);
    if (frameDb.size() > 250) frameDb.erase(frameDb.begin());
    std::vector<float> s = frameDb;
    const auto k = s.size() / 5;
    std::nth_element(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(k), s.end());
    const float floor = s[k];
    // A frame 6 dB over the noise between words is speech; the level is
    // only told apart once there is a second of history.
    const bool speech = frameDb.size() >= 50 && db > floor + 6;
    if (seg.audio.empty()) seg.utc = utc;
    seg.audio.insert(seg.audio.end(), x, x + kFrame);
    if (speech) {
      ++speechFrames;
      quietRun = 0;
    } else {
      ++quietRun;
    }
    const std::size_t pad = static_cast<std::size_t>(0.3 * kRate);
    const double len = static_cast<double>(seg.audio.size()) / kRate;
    if (speechFrames == 0) {
      // No speech yet: keep only the last 0.3 s, to start just before it.
      if (seg.audio.size() > 2 * pad) {
        const auto cutN = seg.audio.size() - pad;
        seg.audio.erase(seg.audio.begin(), seg.audio.begin() + static_cast<std::ptrdiff_t>(cutN));
        seg.utc += static_cast<double>(cutN) / kRate;
      }
      return;
    }
    // A pause of 0.8 s ends a stretch of kMinSegmentSeconds or more (whisper
    // encodes 30 s whatever the length: fewer, longer stretches cost less),
    // and a pause of 3 s any stretch (the end of an over).
    if ((quietRun >= 40 && len >= kMinSegmentSeconds) || quietRun >= 150) {
      // The stretch ends 0.3 s into the pause.
      endSegment(quietRun * kFrame - pad);
      return;
    }
    if (len >= kMaxSegmentSeconds) {
      // Too long: cut at the quietest 100 ms of the last 5 s.
      const std::size_t win = static_cast<std::size_t>(0.1 * kRate), span = static_cast<std::size_t>(5 * kRate);
      const std::size_t from = seg.audio.size() - span;
      std::size_t best = seg.audio.size();
      double bestE = 1e300;
      for (std::size_t i = from; i + win <= seg.audio.size(); i += kFrame) {
        double ee = 0;
        for (std::size_t j = i; j < i + win; ++j) ee += static_cast<double>(seg.audio[j]) * seg.audio[j];
        if (ee < bestE) {
          bestE = ee;
          best = i + win / 2;
        }
      }
      endSegment(seg.audio.size() - best);
    }
  }

  void addAudio(const float* x, std::size_t n, double rate, double utc) {
    std::lock_guard<std::mutex> l(cutMu);
    if (rs.rate() != rate) {
      rs.reset(rate);
      pending.clear();
    }
    if (pending.empty()) pendingUtc = utc;
    if (cfg.clean) {
      raw.clear();
      rs.process(x, n, raw);
      cleaner->process(raw.data(), raw.size(), pending);
    } else {
      rs.process(x, n, pending);
    }
    std::size_t at = 0;
    while (pending.size() - at >= kFrame) {
      frame(pending.data() + at, pendingUtc + static_cast<double>(at) / kRate);
      at += kFrame;
    }
    pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(at));
    pendingUtc += static_cast<double>(at) / kRate;
  }

  void resetCutting() {
    std::lock_guard<std::mutex> l(cutMu);
    rs = Resampler();
    cleaner = std::make_unique<VoiceCleaner>(kRate);
    pending.clear();
    seg = Segment();
    frameDb.clear();
    speechFrames = quietRun = 0;
  }

  void cutNow() {
    std::lock_guard<std::mutex> l(cutMu);
    if (!pending.empty()) {
      pending.resize(kFrame, 0.0f);
      frame(pending.data(), pendingUtc);
      pending.clear();
    }
    if (speechFrames > 0) endSegment(0);
    else seg = Segment();
  }

#ifdef HFC_HAVE_WHISPER
  static bool aborted(void* user) { return static_cast<Impl*>(user)->abort.load(); }

  void transcribe(whisper_context* ctx, const Segment& s) {
    // Beam search (5) when nothing waits: better on weak and distorted
    // speech; greedy when whisper is behind, to keep up.
    bool idle;
    {
      std::lock_guard<std::mutex> l(m);
      idle = queue.empty();
    }
    whisper_full_params p = whisper_full_default_params(idle ? WHISPER_SAMPLING_BEAM_SEARCH : WHISPER_SAMPLING_GREEDY);
    if (idle) p.beam_search.beam_size = 5;
    p.n_threads = cfg.threads;
    p.no_context = true;  // each stretch on its own: no runaway repetition of earlier text
    // (Not single_segment: one pass per stretch would be cheaper, but whisper
    // then repeats itself within the line, and its repeats can no longer be
    // dropped line by line.)
    p.single_segment = false;
    p.no_timestamps = false;
    p.print_progress = p.print_realtime = p.print_special = p.print_timestamps = false;
    // "auto": whisper detects the language of each stretch, until three
    // stretches with speech agree (and hold three quarters of the votes):
    // then that one (a short or noisy stretch is often taken for another
    // language, its words then invented in it).
    const std::string use = cfg.language.empty() || cfg.language == "auto" ? (fixedLanguage.empty() ? "auto" : fixedLanguage) : cfg.language;
    p.language = use.c_str();
    p.detect_language = false;
    p.suppress_blank = true;
    p.suppress_nst = true;
    p.no_speech_thold = 0.6f;
    p.greedy.best_of = 5;  // on the temperature fallback
    p.abort_callback = &Impl::aborted;
    p.abort_callback_user_data = this;
    if (cfg.speechFilter && !vadPath.empty()) {
      p.vad = true;
      p.vad_model_path = vadPath.c_str();
    }
    if (whisper_full(ctx, p, s.audio.data(), static_cast<int>(s.audio.size())) != 0) return;
    const char* lang = whisper_lang_str(whisper_full_lang_id(ctx));
    {
      std::lock_guard<std::mutex> l(m);
      language = lang ? lang : "";
    }
    const int n = whisper_full_n_segments(ctx);
    int kept = 0;
    for (int i = 0; i < n; ++i) {
      const std::string text = trim(whisper_full_get_segment_text(ctx, i));
      const float noSpeech = whisper_full_get_segment_no_speech_prob(ctx, i);
      if (noSpeech > 0.6f || transcriptLooksInvented(text)) continue;
      ++kept;
      if (std::find(recent.begin(), recent.end(), text) != recent.end()) continue;
      recent.push_back(text);
      if (recent.size() > 3) recent.erase(recent.begin());
      TranscriptLine line;
      const double t0 = static_cast<double>(whisper_full_get_segment_t0(ctx, i)) / 100.0;
      const double t1 = static_cast<double>(whisper_full_get_segment_t1(ctx, i)) / 100.0;
      line.utc = s.utc + t0;
      line.seconds = std::max(0.0, t1 - t0);
      line.text = text;
      line.language = lang ? lang : "";
      line.quality = 1.0 - noSpeech;
      if (onLine) onLine(line);
    }
    if (use == "auto" && kept > 0 && lang) {
      const int v = ++votes[lang];
      int total = 0;
      for (const auto& [code, count] : votes) total += count;
      if (v >= 3 && v * 4 >= total * 3) {
        std::lock_guard<std::mutex> l(m);
        fixedLanguage = lang;
      }
    }
  }

  static void quietLog(ggml_log_level level, const char* text, void*) {
    if (level == GGML_LOG_LEVEL_ERROR) std::fputs(text, stderr);
  }
#endif

  void run() {
#ifdef HFC_HAVE_WHISPER
    static std::once_flag backends;
    std::call_once(backends, [] {
      whisper_log_set(&Impl::quietLog, nullptr);
      ggml_log_set(&Impl::quietLog, nullptr);
      ggml_backend_load_all();  // the ggml-cpu-*.dll best for this processor
    });
    setState("loading");
    whisper_context_params cp = whisper_context_default_params();
    cp.use_gpu = false;
    cp.flash_attn = true;
    whisper_context* ctx = whisper_init_from_file_with_params(cfg.modelPath.c_str(), cp);
    if (!ctx) {
      setState("error:model_failed");
      std::lock_guard<std::mutex> l(m);
      running = false;
      queue.clear();
      return;
    }
    setState("listening");
    for (;;) {
      Segment s;
      {
        std::unique_lock<std::mutex> l(m);
        cv.wait(l, [&] { return stopping || !queue.empty(); });
        if (queue.empty() || abort) break;
        s = std::move(queue.front());
        queue.pop_front();
        busy = true;
      }
      setState("transcribing");
      transcribe(ctx, s);
      bool idle;
      {
        std::lock_guard<std::mutex> l(m);
        busy = false;
        idle = queue.empty();
        cv.notify_all();
      }
      if (idle) setState("listening");
    }
    whisper_free(ctx);
#endif
    {
      std::lock_guard<std::mutex> l(m);
      running = false;
      busy = false;
      queue.clear();
      cv.notify_all();
    }
    setState("off");
  }
};

Transcriber::Transcriber() : impl_(std::make_unique<Impl>()) {}

Transcriber::~Transcriber() { stop(true); }

bool Transcriber::available() {
#ifdef HFC_HAVE_WHISPER
  return true;
#else
  return false;
#endif
}

int Transcriber::defaultThreads() {
  int cores = 0;
#ifdef _WIN32
  DWORD len = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len);
  std::vector<unsigned char> buf(len);
  if (len && GetLogicalProcessorInformationEx(RelationProcessorCore,
                                              reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data()), &len)) {
    // Each entry is a physical core; the fastest kind has the highest
    // efficiency class (all 0 on a processor of one kind).
    int best = -1;
    for (DWORD off = 0; off < len;) {
      auto* e = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buf.data() + off);
      const int cls = e->Processor.EfficiencyClass;
      if (cls > best) {
        best = cls;
        cores = 0;
      }
      if (cls == best) ++cores;
      off += e->Size;
    }
  }
#endif
  if (cores <= 0) cores = std::max(1u, std::thread::hardware_concurrency() / 2);
  return cores >= 4 ? cores - 1 : cores;
}

std::string Transcriber::findModel(const std::string& folder) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const fs::path dir = fs::u8path(folder);
  for (const char* name : {"ggml-small-q8_0.bin", "ggml-small.bin", "ggml-base-q8_0.bin", "ggml-base.bin"}) {
    if (fs::is_regular_file(dir / name, ec)) return (dir / name).u8string();
  }
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string n = it->path().filename().u8string();
    if (n.rfind("ggml-", 0) == 0 && it->path().extension() == ".bin" && n.find("silero") == std::string::npos &&
        n.find("vad") == std::string::npos)
      return it->path().u8string();
  }
  return "";
}

bool Transcriber::start(const TranscriberConfig& cfg, LineFn onLine, StateFn onState, std::string* error) {
  stop(true);
  auto fail = [&](const char* why) {
    if (error) *error = why;
    return false;
  };
  if (!available()) return fail("not_built");
  namespace fs = std::filesystem;
  std::error_code ec;
  if (cfg.modelPath.empty() || !fs::is_regular_file(fs::u8path(cfg.modelPath), ec)) return fail("model_not_found");
  Impl& d = *impl_;
  d.cfg = cfg;
  if (d.cfg.threads <= 0) d.cfg.threads = defaultThreads();
  if (d.cfg.language.empty()) d.cfg.language = "auto";
  d.onLine = std::move(onLine);
  d.onState = std::move(onState);
  d.vadPath.clear();
  const fs::path dir = fs::u8path(cfg.modelPath).parent_path();
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string n = it->path().filename().u8string();
    if (n.rfind("ggml-silero", 0) == 0 && it->path().extension() == ".bin") d.vadPath = it->path().u8string();
  }
  d.resetCutting();
  d.recent.clear();
  {
    std::lock_guard<std::mutex> l(d.m);
    d.running = true;
    d.state = "loading";
    d.stopping = false;
    d.abort = false;
    d.dropped = 0;
    d.language.clear();
    d.fixedLanguage.clear();
    d.votes.clear();
    d.queue.clear();
  }
  d.worker = std::thread([&d] { d.run(); });
  return true;
}

void Transcriber::stop(bool discard) {
  Impl& d = *impl_;
  if (!d.worker.joinable()) return;
  if (!discard) d.cutNow();
  {
    std::lock_guard<std::mutex> l(d.m);
    d.stopping = true;
    if (discard) {
      d.abort = true;
      d.queue.clear();
    }
    d.cv.notify_all();
  }
  d.worker.join();
}

void Transcriber::abort() {
  Impl& d = *impl_;
  std::lock_guard<std::mutex> l(d.m);
  d.stopping = true;
  d.abort = true;
  d.queue.clear();
  d.cv.notify_all();
}

bool Transcriber::running() const {
  std::lock_guard<std::mutex> l(impl_->m);
  return impl_->running;
}

void Transcriber::addAudio(const float* x, std::size_t n, double rate, double utc) {
  {
    std::lock_guard<std::mutex> l(impl_->m);
    if (!impl_->running || impl_->stopping) return;
  }
  impl_->addAudio(x, n, rate, utc);
}

void Transcriber::cut() { impl_->cutNow(); }

void Transcriber::drain() {
  Impl& d = *impl_;
  std::unique_lock<std::mutex> l(d.m);
  d.cv.wait(l, [&] { return !d.running || (d.queue.empty() && !d.busy && d.state != "loading" && d.state != "off"); });
}

Transcriber::Status Transcriber::status() const {
  const Impl& d = *impl_;
  std::lock_guard<std::mutex> l(d.m);
  Status s;
  s.state = d.state;
  s.queued = static_cast<int>(d.queue.size()) + (d.busy ? 1 : 0);
  s.droppedSeconds = d.dropped;
  s.language = d.language.empty() ? d.cfg.language : d.language;
  s.languageFixed = !d.fixedLanguage.empty();
  s.model = std::filesystem::u8path(d.cfg.modelPath).filename().u8string();
  s.threads = d.cfg.threads;
  return s;
}

}  // namespace hfc
