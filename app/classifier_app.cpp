#include "classifier_app.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "hfc/traffic_log.hpp"
#include "hfc/fine_history.hpp"
#include "hfc/http_get.hpp"
#include "hfc/sigmf.hpp"
#include "hfc/utf8.hpp"

namespace hfc {

namespace {

std::string num(double v, int decimals) {
  if (!std::isfinite(v)) return "null";
  char b[64];
  std::snprintf(b, sizeof(b), "%.*f", decimals, v);
  return b;
}

double unixNowSeconds() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

double param(const HttpRequest& q, const char* name, double fallback) {
  auto it = q.query.find(name);
  if (it == q.query.end() || it->second.empty()) return fallback;
  const double iso = parseIsoUtc(it->second);
  if (iso > 0) return iso;
  char* end = nullptr;
  const double v = std::strtod(it->second.c_str(), &end);
  // (strtod takes "nan" and "inf" too: no limit would hold them.)
  return end && *end == '\0' && std::isfinite(v) ? v : fallback;
}

Query queryOf(const HttpRequest& r) {
  Query q;
  q.fromUtc = param(r, "from", 0);
  q.toUtc = param(r, "to", 1e300);
  q.minHz = param(r, "min_khz", 0) * 1000.0;
  q.maxHz = param(r, "max_khz", 1e297) * 1000.0;
  auto it = r.query.find("label");
  if (it != r.query.end()) q.label = it->second;
  it = r.query.find("text");
  if (it != r.query.end()) q.text = it->second;
  it = r.query.find("also");
  if (it != r.query.end()) q.also = it->second;
  q.decodedOnly = param(r, "decoded", 0) > 0;
  q.limit = static_cast<int>(std::clamp(param(r, "limit", 1000), 1.0, 100000.0));
  return q;
}

HttpResponse json(std::string body) {
  HttpResponse r;
  r.contentType = "application/json";
  r.body = std::move(body);
  return r;
}


// A file of `folder` the browser asks for by name: plain names ending in `ext`
// only, regular files, and not unreasonably large.
HttpResponse servedFile(const std::string& folder, const std::string& name, const std::string& ext,
                        const char* contentType) {
  bool fine = !folder.empty() && name.size() > ext.size() && name.size() < 100 && name[0] != '.' &&
              name.compare(name.size() - ext.size(), ext.size(), ext) == 0;
  for (char c : name) fine = fine && (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-');
  if (!fine || name.find("..") != std::string::npos) return HttpResponse::notFound();
  const auto path = std::filesystem::u8path(folder) / name;
  std::error_code ec;
  const auto size = std::filesystem::is_regular_file(path, ec) ? std::filesystem::file_size(path, ec) : 0;
  if (ec || size == 0 || size > (std::uintmax_t(64) << 20)) return HttpResponse::notFound();
  std::ifstream in(path, std::ios::binary);
  if (!in) return HttpResponse::notFound();
  HttpResponse r;
  r.contentType = contentType;
  r.body.resize(static_cast<std::size_t>(size));
  if (!in.read(&r.body[0], static_cast<std::streamsize>(size))) return HttpResponse::notFound();
  return r;
}

}  // namespace

std::string emissionJson(int rx, const char* event, const Emission& e, const std::string& label,
                         const std::string& features) {
  return std::string("{\"type\":\"emission\",\"event\":\"") + event + "\",\"rx\":" + std::to_string(rx) +
         ",\"id\":" + std::to_string(e.id) + ",\"start\":" + num(e.startUtc, 3) + ",\"end\":" + num(e.endUtc, 3) +
         ",\"lo\":" + num(e.loHz, 1) + ",\"hi\":" + num(e.hiHz, 1) + ",\"centre\":" + num(e.centreHz, 1) +
         ",\"occ_lo\":" + num(e.occLoHz, 1) + ",\"occ_hi\":" + num(e.occHiHz, 1) +
         ",\"snr\":" + num(e.meanSnrDb, 1) + ",\"peak\":" + num(e.peakSnrDb, 1) + ",\"duty\":" + num(e.duty, 2) +
         ",\"drift\":" + num(e.driftHzPerSecond, 3) + ",\"label\":" + jsonQuote(label) +
         (e.mergedInto ? ",\"merged_into\":" + std::to_string(e.mergedInto) : std::string()) +
         (features.empty() ? std::string() : ",\"features\":" + features) + "}";
}

std::string decodeJson(int rx, const DecodeEvent& d) {
  return std::string("{\"type\":\"decode\",\"rx\":") + std::to_string(rx) + ",\"id\":" + std::to_string(d.emissionId) +
         ",\"utc\":" + num(d.utc, 3) + ",\"decoder\":" + jsonQuote(d.decoder) + ",\"freq\":" + num(d.freqHz, 1) +
         ",\"quality\":" + num(d.quality, 2) + ",\"first\":" + (d.first ? "true" : "false") +
         (d.lock.empty() ? std::string() : ",\"lock\":" + jsonQuote(d.lock)) + ",\"text\":" + jsonQuote(d.text) + "}";
}

std::vector<uint8_t> waterfallMessage(int rx, const WaterfallRow& row) {
  const std::size_t n = row.db.size();
  std::vector<uint8_t> m(4 + 1 + 2 + 24 + n);
  std::memcpy(m.data(), "WF01", 4);
  m[4] = static_cast<uint8_t>(rx);
  m[5] = static_cast<uint8_t>(n & 0xFF);
  m[6] = static_cast<uint8_t>(n >> 8);
  auto putDouble = [&](std::size_t at, double v) {
    uint64_t bits;
    std::memcpy(&bits, &v, 8);
    for (int i = 0; i < 8; ++i) m[at + static_cast<std::size_t>(i)] = static_cast<uint8_t>(bits >> (8 * i));
  };
  putDouble(7, row.utc);
  putDouble(15, row.lowHz);
  putDouble(23, row.highHz);
  std::vector<float> f = row.floorDb;
  float ref = 0;
  if (!f.empty()) {
    std::nth_element(f.begin(), f.begin() + static_cast<std::ptrdiff_t>(f.size() / 2), f.end());
    ref = f[f.size() / 2];
  }
  for (std::size_t i = 0; i < n; ++i) {
    const double v = 40.0 + 4.0 * (row.db[i] - ref);
    m[31 + i] = static_cast<uint8_t>(std::clamp(std::lround(v), 0L, 255L));
  }
  return m;
}

struct ClassifierApp::Receiver {
  int rx = 0;
  std::string name;
  bool controllable = false;
  std::unique_ptr<Pipeline> pipeline;
  std::thread thread;
  std::mutex m;
  std::condition_variable cv, idle;
  std::deque<IqInput> q;
  double queuedSeconds = 0;
  double droppedSeconds = 0;  // of IQ dropped because processing fell behind, under m
  bool busy = false, stop = false, flush = false;
  double rate = 0, centre = 0;
  FineHistory fine;  // for the window's close view (/api/zoom)
  // Emissions now active, with their label and features, for browsers that connect.
  struct Active {
    Emission e;
    std::string label, features;
  };
  std::map<uint64_t, Active> active;
  // A new frequency list, taken over by the receiver's thread.
  std::shared_ptr<const FrequencyList> newList;  // under m
  // A new decoder policy and emissions to leave (under m).
  std::unique_ptr<DecoderHost::Config> newPolicy;
  std::vector<uint64_t> ignore;
  // The usage report: the account at the last report, when it was made,
  // and its JSON (under recMu).
  DecoderHost::Usage lastUsage;
  double lastIq = 0;
  double busySeconds = 0, lastBusy = 0;  // wall time spent processing blocks (receiver thread only)
  std::chrono::steady_clock::time_point lastUsageAt = std::chrono::steady_clock::now();
  std::map<uint64_t, double> lastSessionCpu;
  std::string usageJson;
  // Where the processing went since the start, and the seconds of IQ (under recMu).
  std::map<std::string, double> totals;
  double totalsIq = 0;
  // The recording asked for (under m), and the one running (the receiver's
  // thread writes; the numbers for the UI under recMu).
  struct RecordRequest {
    bool start = false, stop = false;
    double seconds = 0, markHz = 0;
    std::string task, note, base;
  } recReq;
  SigmfWriter writer;
  mutable std::mutex recMu;
  bool recording = false;
  double recSeconds = 0, recWanted = 0, recMarkHz = 0, recLastSent = 0;
  std::string recTask, recFile, recEnded;  // recEnded: why the last one stopped
  // Automatic recording (the receiver's thread only).
  std::unique_ptr<AutoRecorder> autoRec;
};

ClassifierApp::ClassifierApp() = default;
ClassifierApp::~ClassifierApp() { stop(); }

bool ClassifierApp::start(const Config& cfg, const std::string& source, std::string* error) {
  cfg_ = cfg;
  source_ = source;
  if (!store_.open(cfg.dbPath, error)) return false;
  logUsedMb_ = store_.usedBytes() / 1e6;
  store_.beginSession(std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(),
                      source, 0, 0);
  session_ = store_.session();
  cfg_.pipeline.decoders.markerTiming = [this](const std::string& marker, double wpm) { onMarkerSpeed(marker, wpm); };
  cfg_.pipeline.decoders.lockTiming = [this](const std::string& lock, double wpm) { onLockSpeed(lock, wpm); };
  web_.handle("/", [](const HttpRequest&) {
    HttpResponse r;
    r.contentType = "text/html; charset=utf-8";
    r.body = uiPage();
    return r;
  });
  web_.handle("/icon.png", [](const HttpRequest&) {
    HttpResponse r;
    r.contentType = "image/png";
    r.body = uiIcon();
    return r;
  });
  web_.handle("/api/status", [this](const HttpRequest&) { return json(statusJson()); });
  web_.handle("/api/emissions", [this](const HttpRequest& q) { return apiEmissions(q); });
  web_.handle("/api/decodes", [this](const HttpRequest& q) { return apiDecodes(q); });
  web_.handle("/api/marker_history", [this](const HttpRequest& q) { return apiMarkerHistory(q); });
  web_.handle("/api/radio_log", [this](const HttpRequest& q) { return apiRadioLog(q); });
  web_.handle("/api/zoom", [this](const HttpRequest& q) { return apiZoom(q); });
  web_.handle("/export.csv", [this](const HttpRequest& q) { return apiExport(q, ExportAs::Csv); });
  web_.handle("/export.json", [this](const HttpRequest& q) { return apiExport(q, ExportAs::Json); });
  web_.handle("/api/export", [this](const HttpRequest& q) { return apiExport(q, ExportAs::Rows); });
  web_.handle("/pictures/", [this](const HttpRequest& q) {
    std::string folder;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      folder = picturesFolder_;
    }
    return servedFile(folder, q.path.substr(std::min<std::size_t>(q.path.size(), 10)), ".png", "image/png");
  });
  web_.handle("/api/markers", [this](const HttpRequest& q) { return apiMarkers(q); });
  web_.handle("/api/databases", [this](const HttpRequest&) { return json(databasesJson()); });
  web_.handle("/api/tasks", [this](const HttpRequest&) { return json(tasksJson()); });
  web_.handle("/api/my_markers", [this](const HttpRequest&) { return json(myMarkersJson()); });
  web_.handle("/api/windows", [this](const HttpRequest&) { return json(windowsJson()); });
  web_.handle("/api/locks", [this](const HttpRequest&) { return json(locksJson()); });
  web_.handle("/api/usage", [this](const HttpRequest&) { return json(usageJson()); });
  web_.handle("/reports/", [this](const HttpRequest& q) {
    std::string folder;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      folder = reportsFolder_;
    }
    const std::string name = q.path.substr(std::min<std::size_t>(q.path.size(), 9));
    HttpResponse r = servedFile(folder, name, ".zip", "application/zip");
    if (r.status == 200) r.extraHeaders = "Content-Disposition: attachment; filename=\"" + name + "\"\r\n";
    return r;
  });
  {
    std::lock_guard<std::mutex> l(sideMu_);
    if (!frequencies_) frequencies_ = cfg.pipeline.decoders.frequencies;
  }
  web_.websocket("/ws", [this](int c) { onWsOpen(c); }, [this](int c, const std::string& t) { onWsMessage(c, t); });
  if (!web_.start(cfg.httpAddress, cfg.httpPort, error)) {
    store_.close();
    return false;
  }
  stopping_ = false;
  started_ = true;
  reloadRules();  // the user's windows, before the first receiver
  return true;
}

void ClassifierApp::stop() {
  if (!started_) return;
  started_ = false;
  // What a command may be waiting for is given up; then no more commands: one
  // taken after the threads below were waited for would start them again.
  stopping_ = true;
  transcriber_.abort();
  web_.stop();
  transcribeRx_ = -1;
  {
    std::lock_guard<std::mutex> l(transcribeMu_);
    if (transcribeStop_.joinable()) transcribeStop_.join();
    transcriber_.stop(true);
  }
  if (downloadThread_.joinable()) downloadThread_.join();
  if (diagnosticsThread_.joinable()) diagnosticsThread_.join();
  {
    std::lock_guard<std::mutex> l(rxMu_);
    for (auto& [id, r] : rx_) {
      {
        std::lock_guard<std::mutex> lk(r->m);
        r->stop = true;
      }
      r->cv.notify_all();
    }
  }
  for (auto& [id, r] : rx_)
    if (r->thread.joinable()) r->thread.join();
  std::lock_guard<std::mutex> l(storeMu_);
  store_.endSession(std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
  store_.close();
}

void ClassifierApp::setReceiver(int rx, const std::string& name, bool controllable) {
  {
    std::lock_guard<std::mutex> l(rxMu_);
    addReceiverLocked(rx, name, controllable);
  }
  web_.broadcastText(statusJson());
}

void ClassifierApp::addReceiverLocked(int rx, const std::string& name, bool controllable) {
  auto& r = rx_[rx];
  if (!r) {
    r = std::make_unique<Receiver>();
    r->rx = rx;
    r->pipeline = std::make_unique<Pipeline>(cfg_.pipeline);
    r->autoRec = std::make_unique<AutoRecorder>(rx, autoShared_, [this] { broadcastAutoRecord(); });
    Receiver* rp = r.get();
    rp->pipeline->setEmissionCallback([this, rp](Pipeline::EmissionEvent k, const Emission& e) { onEmission(*rp, k, e); });
    rp->pipeline->setDecodeCallback([this, rp](const DecodeEvent& d) { onDecode(*rp, d); });
    rp->pipeline->setFeaturesCallback([this, rp](uint64_t id, const EmissionFeatures& f) { onFeatures(*rp, id, f); });
    rp->pipeline->setWaterfallCallback([this, rp](const WaterfallRow& row) { onWaterfall(*rp, row); });
    rp->pipeline->setFineCallback([this, rp](const std::vector<float>& db, const std::vector<float>& floorDb, double lowHz, double binHz, double utc) {
      if (web_.clients()) rp->fine.add(db, floorDb, lowHz, binHz, utc);
    });
    rp->thread = std::thread([this, rp] { run(*rp); });
  }
  r->name = name;
  r->controllable = controllable;
}

void ClassifierApp::feed(int rx, IqInput block) {
  Receiver* r;
  {
    std::lock_guard<std::mutex> l(rxMu_);
    auto it = rx_.find(rx);
    if (it == rx_.end()) return;
    r = it->second.get();
  }
  if (block.sampleRate <= 0 || block.iq.empty()) return;
  const double secs = static_cast<double>(block.iq.size() / 2) / block.sampleRate;
  {
    std::lock_guard<std::mutex> l(r->m);
    if (r->queuedSeconds + secs > cfg_.maxQueueSeconds) {
      dropped_ += block.iq.size() / 2;
      r->droppedSeconds += secs;
      return;
    }
    r->queuedSeconds += secs;
    r->q.push_back(std::move(block));
  }
  r->cv.notify_all();
}

void ClassifierApp::drain() {
  std::vector<Receiver*> rs;
  {
    std::lock_guard<std::mutex> l(rxMu_);
    for (auto& [id, r] : rx_) rs.push_back(r.get());
  }
  for (Receiver* r : rs) {
    std::unique_lock<std::mutex> l(r->m);
    r->idle.wait(l, [&] { return (r->q.empty() && !r->busy && !r->flush) || r->stop; });
  }
}

void ClassifierApp::flushReceivers() {
  {
    std::lock_guard<std::mutex> l(rxMu_);
    for (auto& [id, r] : rx_) {
      {
        std::lock_guard<std::mutex> lk(r->m);
        r->flush = true;
      }
      r->cv.notify_all();
    }
  }
  drain();
}

void ClassifierApp::run(Receiver& r) {
  std::unique_lock<std::mutex> l(r.m);
  for (;;) {
    r.cv.wait_for(l, std::chrono::milliseconds(250), [&] { return r.stop || r.flush || !r.q.empty(); });
    if (r.stop) break;
    if (r.q.empty() && !r.flush) {
      // Idle: deliver FT8/FT4 results that finished in the meantime.
      l.unlock();
      r.pipeline->poll();
      reportUsage(r);
      l.lock();
      continue;
    }
    if (!r.q.empty()) {
      IqInput b = std::move(r.q.front());
      r.q.pop_front();
      r.queuedSeconds = std::max(0.0, r.queuedSeconds - static_cast<double>(b.iq.size() / 2) / b.sampleRate);
      r.busy = true;
      const auto blockStart = std::chrono::steady_clock::now();
      std::shared_ptr<const FrequencyList> list = std::move(r.newList);
      r.newList.reset();
      std::unique_ptr<DecoderHost::Config> policy = std::move(r.newPolicy);
      std::vector<uint64_t> ignore;
      ignore.swap(r.ignore);
      Receiver::RecordRequest req = std::move(r.recReq);
      r.recReq = {};
      l.unlock();
      std::string name;
      {
        std::lock_guard<std::mutex> lr(rxMu_);  // setReceiver() changes it on a new connection
        name = r.name;
      }
      if (list) r.pipeline->setFrequencies(list);
      if (policy) r.pipeline->setDecoderPolicy(*policy);
      for (uint64_t id : ignore) r.pipeline->ignore(id);
      if (req.stop) stopRecording(r, "stopped");
      if (req.start && !r.writer.isOpen()) {
        SigmfWriter::Global g;
        g.sampleRate = b.sampleRate;
        g.hardware = name;
        g.recorder = "hf_classifier";
        g.description = "task: " + req.task + (req.note.empty() ? "" : "; " + req.note);
        std::string err;
        std::lock_guard<std::mutex> lr(r.recMu);
        if (r.writer.open(req.base, g, &err)) {
          r.recording = true;
          r.recSeconds = 0;
          r.recWanted = req.seconds;
          r.recMarkHz = req.markHz;
          r.recTask = req.task;
          r.recFile = req.base + ".sigmf-data";
          r.recEnded.clear();
          r.recLastSent = -1;
        } else {
          r.recEnded = "cannot_write";
        }
      }
      if (r.writer.isOpen() && b.sampleRate != r.rate && r.rate > 0) stopRecording(r, "rate_changed");
      // A recording is of one centre frequency: retuned, it ends.
      if (r.writer.isOpen() && b.centreHz != r.centre && r.centre > 0) stopRecording(r, "retuned");
      recordBlock(r, b);
      if (b.sampleRate != r.rate || b.centreHz != r.centre) {
        {
          std::lock_guard<std::mutex> lr(rxMu_);  // statusJson() reads them
          r.rate = b.sampleRate;
          r.centre = b.centreHz;
        }
        r.pipeline->configure(b.sampleRate, b.centreHz, b.utc);
        if (r.rx == 0) {
          std::lock_guard<std::mutex> ls(storeMu_);
          store_.setSessionTuning(b.sampleRate, b.centreHz);
        }
        web_.broadcastText(statusJson());
      }
      r.pipeline->process(b.iq.data(), b.iq.size() / 2, b.utc);
      r.pipeline->poll();
      r.autoRec->block(*r.pipeline, b.iq.data(), b.iq.size() / 2, b.sampleRate, b.centreHz, b.utc, r.writer.isOpen(), name);
      r.busySeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - blockStart).count();
      reportUsage(r);
      l.lock();
      r.busy = false;
    } else {
      r.busy = true;
      l.unlock();
      r.pipeline->flush();
      r.autoRec->finishAll(r.pipeline.get());
      {
        double iq = 0;
        const DecoderHost::Usage u = r.pipeline->usage(&iq);
        std::lock_guard<std::mutex> lr(r.recMu);
        r.totals = u.seconds;
        r.totalsIq = iq;
      }
      l.lock();
      r.busy = false;
      r.flush = false;
    }
    if (r.q.empty() && !r.flush) r.idle.notify_all();
  }
  l.unlock();
  stopRecording(r, "stopped");
  r.pipeline->flush();
  r.autoRec->finishAll(r.pipeline.get());
  r.idle.notify_all();
}

// ------------------------------------------------------------ recording ----

void ClassifierApp::recordBlock(Receiver& r, const IqInput& b) {
  if (!r.writer.isOpen()) return;
  const bool first = r.writer.samplesWritten() == 0;
  const bool ok = r.writer.write(b.iq.data(), b.iq.size() / 2, first || b.centreHz != r.centre, b.centreHz, b.utc);
  bool send = false, done = false;
  {
    std::lock_guard<std::mutex> l(r.recMu);
    r.recSeconds = static_cast<double>(r.writer.samplesWritten()) / b.sampleRate;
    done = !ok || r.recSeconds >= r.recWanted;
    send = r.recSeconds - r.recLastSent >= 1.0;
    if (send) r.recLastSent = r.recSeconds;
  }
  if (done) stopRecording(r, ok ? "done" : "cannot_write");
  else if (send) web_.broadcastText(recordingJson(r));
}

void ClassifierApp::stopRecording(Receiver& r, const char* why) {
  if (!r.writer.isOpen()) return;
  // The frequency the recording was made for, over all of it.
  if (r.recMarkHz > 0) r.writer.annotate(0, r.writer.samplesWritten(), r.recTask, "wanted near " + num(r.recMarkHz, 0) + " Hz");
  std::string err;
  const bool ok = r.writer.close(&err);
  {
    std::lock_guard<std::mutex> l(r.recMu);
    r.recording = false;
    r.recEnded = ok ? why : "cannot_write";
  }
  web_.broadcastText(recordingJson(r));
}

std::string ClassifierApp::processingSummary() const {
  std::string out;
  std::lock_guard<std::mutex> l(rxMu_);
  for (const auto& [id, r] : rx_) {
    std::vector<std::pair<std::string, double>> items;
    double total = 0, iq = 0;
    {
      std::lock_guard<std::mutex> lr(r->recMu);
      for (const auto& [name, sec] : r->totals)
        if (sec > 0) {
          items.emplace_back(name, sec);
          total += sec;
        }
      iq = r->totalsIq;
    }
    if (!(iq > 0)) continue;
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    out += "receiver " + std::to_string(id + 1) + ": " + num(total, 1) + " s of processing for " + num(iq, 1) +
           " s of IQ (" + num(100.0 * total / iq, 1) + " %):";
    for (std::size_t i = 0; i < items.size() && i < 8; ++i)
      out += std::string(i ? "," : "") + " " + items[i].first + " " + num(items[i].second, 1) + " s";
    out += "\n";
  }
  return out;
}

void ClassifierApp::setAutoRecord(const AutoRecordRules& rules, const std::string& folder) {
  {
    std::lock_guard<std::mutex> l(sideMu_);
    autoFolder_ = folder;
  }
  AutoRecordRules r = rules;
  if (folder.empty()) r.on = false;
  autoShared_.configure(r, folder);
  broadcastAutoRecord();
}

std::string ClassifierApp::autoRecordJson() const {
  std::string now;
  {
    std::lock_guard<std::mutex> l(rxMu_);
    for (const auto& [id, r] : rx_) {
      const std::string list = r->autoRec->runningJson();  // "[...]"
      if (list.size() > 2) now += (now.empty() ? "" : ",") + list.substr(1, list.size() - 2);
    }
  }
  std::string s = autoShared_.json();  // "{...}"
  return "{\"type\":\"autorecord\"," + s.substr(1, s.size() - 2) + ",\"now\":[" + now + "]}";
}

void ClassifierApp::broadcastAutoRecord() {
  if (started_) web_.broadcastText(autoRecordJson());
}

std::string ClassifierApp::recordingJson(const Receiver& r) const {
  std::lock_guard<std::mutex> l(r.recMu);
  return std::string("{\"type\":\"recording\",\"rx\":") + std::to_string(r.rx) + ",\"active\":" +
         (r.recording ? "true" : "false") + ",\"seconds\":" + num(r.recSeconds, 1) + ",\"of\":" + num(r.recWanted, 0) +
         ",\"task\":" + jsonQuote(r.recTask) + ",\"file\":" + jsonQuote(r.recFile) + ",\"ended\":" +
         jsonQuote(r.recEnded) + "}";
}

namespace {

// Only what is safe in a file name.
std::string fileWord(const std::string& s) {
  std::string out;
  for (char c : s)
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') out += c;
  return out.empty() ? "recording" : out.substr(0, 40);
}

}  // namespace

std::string ClassifierApp::record(int rx, const std::vector<JsonField>& a) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    if (recordingsFolder_.empty() || !recordingAllowed_) return "not_available";
    folder = recordingsFolder_;
  }
  Receiver* r;
  {
    std::lock_guard<std::mutex> l(rxMu_);
    auto it = rx_.find(rx);
    if (it == rx_.end()) return "no_receiver";
    r = it->second.get();
  }
  if (jsonField(a, "stop") == "true" || jsonField(a, "stop") == "1") {
    std::lock_guard<std::mutex> l(r->m);
    r->recReq.stop = true;
    return "";
  }
  double rate, centre;
  {
    std::lock_guard<std::mutex> l(rxMu_);
    rate = r->rate;
    centre = r->centre;
  }
  if (!(rate > 0)) return "no_signal";
  {
    std::lock_guard<std::mutex> l(r->recMu);
    if (r->recording) return "already_recording";
  }
  double seconds = std::atof(jsonField(a, "seconds").c_str());
  if (!(seconds >= 5)) seconds = 120;
  // At most 2 GB a recording (4 bytes a sample pair).
  seconds = std::min({seconds, 3600.0, 2e9 / (rate * 4)});
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
  const double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
  std::string stamp = isoUtc(now).substr(0, 19);  // 2026-11-14T15:01:02
  for (char& c : stamp)
    if (c == ':') c = '-';
  const std::string task = fileWord(jsonField(a, "task"));
  const double mark = std::atof(jsonField(a, "freq").c_str());
  std::lock_guard<std::mutex> l(r->m);
  r->recReq.start = true;
  r->recReq.stop = false;
  r->recReq.seconds = seconds;
  r->recReq.markHz = mark;
  r->recReq.task = task;
  r->recReq.note = utf8Cut(jsonField(a, "note"), 200);
  r->recReq.base = (std::filesystem::u8path(folder) /
                    (stamp + "_" + task + "_" + num((mark > 0 ? mark : centre) / 1000.0, 1) + "kHz"))
                       .u8string();
  return "";
}

// ------------------------------------------------------------- usage ----

void ClassifierApp::setInterference(std::shared_ptr<InterferenceModel> model, const std::string& path) {
  std::lock_guard<std::mutex> l(sideMu_);
  interference_ = std::move(model);
  interferencePath_ = path;
}

void ClassifierApp::setLogRetention(int keepDays, int maxMegabytes) {
  std::lock_guard<std::mutex> l(sideMu_);
  logKeepDays_ = std::max(0, keepDays);
  logMaxMb_ = std::max(0, maxMegabytes);
  logTrimmed_ = {};  // at the next report
}

void ClassifierApp::reportUsage(Receiver& r) {
  const auto now = std::chrono::steady_clock::now();
  const double wall = std::chrono::duration<double>(now - r.lastUsageAt).count();
  if (wall < 2.0) return;
  {
    // The interference near the receiver, kept every five minutes (and at
    // the end, by the runner).
    std::lock_guard<std::mutex> l(sideMu_);
    if (interference_ && !interferencePath_.empty() && now - interferenceSaved_ > std::chrono::minutes(5)) {
      interferenceSaved_ = now;
      interference_->expire(static_cast<double>(std::time(nullptr)));
      if (!interference_->save(interferencePath_)) std::fprintf(stderr, "interference: cannot write %s\n", interferencePath_.c_str());
    }
  }
  {
    // The log: its size noted, and kept as the user wants (Store::trim),
    // once a minute, or every 2 s while it is behind (a few thousand rows a
    // time, so that writes wait little). (Not under sideMu_ while the store
    // works.)
    constexpr int kBudget = 5000;
    bool due = false;
    int keep = 0, maxMb = 0;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      if (now - logTrimmed_ > (logBehind_ ? std::chrono::seconds(2) : std::chrono::seconds(60))) {
        logTrimmed_ = now;
        due = true;
        keep = logKeepDays_, maxMb = logMaxMb_;
        const double utc = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        if (!clockWatch_.trusted(utc, std::chrono::duration<double>(now.time_since_epoch()).count())) keep = 0;
      }
    }
    if (due) {
      bool behind = false;
      {
        std::lock_guard<std::mutex> l(storeMu_);
        const double utc = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        const int deleted = store_.trim(utc, keep, maxMb * 1e6, kBudget);
        const double used = store_.usedBytes();
        logUsedMb_ = used / 1e6;
        behind = deleted >= kBudget || (maxMb > 0 && used > maxMb * 1e6);
      }
      std::lock_guard<std::mutex> l(sideMu_);
      logBehind_ = behind;
    }
  }
  std::string logError;
  {
    // Nothing waits for a next write that may be long in coming; and what
    // could not be written is said.
    std::lock_guard<std::mutex> l(storeMu_);
    store_.commitDue();
    logError = store_.writeError();
    if (logError != logError_) {
      std::fprintf(stderr, "log: %s\n", logError.empty() ? "written again" : ("cannot write: " + logError).c_str());
      logError_ = logError;
    }
  }
  double iq = 0;
  const DecoderHost::Usage u = r.pipeline->usage(&iq);
  // Shares of one processor core over the interval, largest first.
  std::vector<std::pair<std::string, double>> items;
  double total = 0;
  for (const auto& [name, sec] : u.seconds) {
    auto prev = r.lastUsage.seconds.find(name);
    const double d = sec - (prev == r.lastUsage.seconds.end() ? 0 : prev->second);
    if (d <= 0) continue;
    items.emplace_back(name, 100.0 * d / wall);
    total += d;
  }
  std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
  const double iqDelta = iq - r.lastIq;
  double dropped;
  {
    std::lock_guard<std::mutex> l(r.m);
    dropped = r.droppedSeconds;
  }
  // "dropped": seconds of IQ dropped so far because the processing fell
  // behind (the UI warns while it grows). "busy": % of the interval the
  // receiver's thread spent processing (the decoders' threads besides): at
  // 100 % it cannot keep up. "cpu" adds up all threads, so can pass 100 %.
  const double busy = r.busySeconds - r.lastBusy;
  r.lastBusy = r.busySeconds;
  std::string j = "{\"type\":\"usage\",\"rx\":" + std::to_string(r.rx) + ",\"cpu\":" + num(100.0 * total / wall, 1) +
                  ",\"load\":" + num(iqDelta > 0 ? 100.0 * total / iqDelta : 0, 1) + ",\"busy\":" + num(100.0 * busy / wall, 1) +
                  ",\"dropped\":" + num(dropped, 1) + ",\"log_mb\":" + num(logUsedMb_.load(), 1) + ",\"log_error\":" + jsonQuote(logError) + ",\"items\":[";
  bool first = true;
  for (const auto& [name, pct] : items) {
    j += std::string(first ? "" : ",") + "{\"name\":" + jsonQuote(name) + ",\"pct\":" + num(pct, 2) + "}";
    first = false;
  }
  int decoding = 0, trying = 0, measuring = 0;
  std::map<uint64_t, double> cpuNow;
  j += "],\"sessions\":[";
  first = true;
  for (const auto& si : u.sessions) {
    // (A lock reading counts as decoding; one waiting, as nothing.)
    if (si.state != "waiting") (si.state == "decoding" || si.state == "locked" ? decoding : si.state == "trying" ? trying : measuring) += 1;
    // (A lock's account is its own, by its frequency: it reads one emission after another.)
    const uint64_t cpuKey = si.lock.empty() ? si.emissionId : (1ull << 63) | static_cast<uint64_t>(std::llround(si.channelHz));
    auto prev = r.lastSessionCpu.find(cpuKey);
    const double d = si.cpuSeconds - (prev == r.lastSessionCpu.end() ? 0 : prev->second);
    cpuNow[cpuKey] = si.cpuSeconds;
    j += std::string(first ? "" : ",") + "{\"id\":" + std::to_string(si.emissionId) + ",\"centre\":" + num(si.centreHz, 0) +
         ",\"width\":" + num(si.widthHz, 0) + ",\"snr\":" + num(si.snrDb, 1) + ",\"state\":" + jsonQuote(si.state) +
         ",\"decoder\":" + jsonQuote(si.decoder) + ",\"age\":" + num(si.ageSeconds, 0) + ",\"pct\":" + num(100.0 * std::max(0.0, d) / wall, 2) +
         (si.lock.empty() ? std::string() : ",\"lock\":" + jsonQuote(si.lock)) + "}";
    first = false;
  }
  j += "],\"counts\":{\"decoding\":" + std::to_string(decoding) + ",\"trying\":" + std::to_string(trying) +
       ",\"measuring\":" + std::to_string(measuring) + "},\"left\":{\"given_up\":" + std::to_string(u.givenUp) +
       ",\"ignored\":" + std::to_string(u.ignored) + ",\"measured\":" + std::to_string(u.measuredOnly) + "},\"left_ids\":{";
  first = true;
  for (const auto& [id, why] : u.leftRecent) {
    j += std::string(first ? "" : ",") + "\"" + std::to_string(id) + "\":\"" + why + "\"";
    first = false;
  }
  j += "}}";
  r.lastUsage = u;
  r.lastIq = iq;
  r.lastUsageAt = now;
  r.lastSessionCpu.swap(cpuNow);
  {
    std::lock_guard<std::mutex> l(r.recMu);
    r.usageJson = j;
    r.totals = u.seconds;
    r.totalsIq = iq;
  }
  web_.broadcastText(j);
  // The seconds of the automatic recordings running.
  if (r.autoRec->running() > 0) broadcastAutoRecord();
}

std::string ClassifierApp::usageJson() const {
  std::string out = "{\"receivers\":[";
  std::lock_guard<std::mutex> l(rxMu_);
  bool first = true;
  for (const auto& [id, r] : rx_) {
    std::lock_guard<std::mutex> lr(r->recMu);
    if (r->usageJson.empty()) continue;
    out += std::string(first ? "" : ",") + r->usageJson;
    first = false;
  }
  return out + "]}";
}

void ClassifierApp::setDecoderPolicy(const DecoderHost::Config& given) {
  std::lock_guard<std::mutex> l(rxMu_);
  DecoderHost::Config p = given;
  p.rules = cfg_.pipeline.decoders.rules;  // the user's windows are the app's
  p.locks = cfg_.pipeline.decoders.locks;  // ... and the locks
  cfg_.pipeline.decoders.maxSessions = p.maxSessions;
  cfg_.pipeline.decoders.measureUnknown = p.measureUnknown;
  cfg_.pipeline.decoders.giveUpSeconds = p.giveUpSeconds;
  cfg_.pipeline.decoders.minSnrDb = p.minSnrDb;
  cfg_.pipeline.decoders.disabled = p.disabled;
  for (auto& [id, r] : rx_) {
    std::lock_guard<std::mutex> lk(r->m);
    r->newPolicy = std::make_unique<DecoderHost::Config>(p);
  }
}

// ------------------------------------- downloads and the user's markers ----

const char* myMarkersFile() { return "my_markers.json"; }
const char* const kWindowsFile = "decode_windows.json";
const char* const kLocksFile = "locks.json";

namespace {

std::string pathIn(const std::string& folder, const std::string& name) {
  return (std::filesystem::u8path(folder) / name).u8string();
}

std::string readFile(const std::string& path) {
  std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

bool writeFile(const std::string& path, const std::string& data) {
  const std::string tmp = path + ".part";
  {
    std::ofstream out(std::filesystem::u8path(tmp), std::ios::binary);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) return false;
  }
  std::error_code ec;
  std::filesystem::rename(std::filesystem::u8path(tmp), std::filesystem::u8path(path), ec);
  if (!ec) return true;
  // Not replaced (on Windows: the file is open elsewhere): a failure, even
  // though the leftover is removed (whose own result must not hide it).
  std::error_code rm;
  std::filesystem::remove(std::filesystem::u8path(tmp), rm);
  return false;
}

struct MyMarker {
  std::string id, label, note, demod, added;
  std::string decoder;  // "decode only with" ("" = as the program decides)
  double hz = 0;
  double cwWpm = 0;     // the Morse speed its station was read at (0: none yet)
};

// The user's windows on the waterfall (decode_windows.json in the frequency
// folder, so that it travels with the lists to a PC without internet).
struct DecodeWindow {
  std::string id, decoder, added;
  double lo = 0, hi = 0;
};

std::vector<DecodeWindow> readWindows(const std::string& path) {
  std::vector<DecodeWindow> out;
  std::vector<JsonField> doc, list;
  if (!parseJsonObject(readFile(path), doc, nullptr) || !parseJsonArray(jsonField(doc, "windows"), list, nullptr)) return out;
  for (const auto& e : list) {
    std::vector<JsonField> f;
    if (!parseJsonObject(e.value, f, nullptr)) continue;
    DecodeWindow w;
    w.id = jsonField(f, "id");
    w.lo = std::atof(jsonField(f, "lo_hz").c_str());
    w.hi = std::atof(jsonField(f, "hi_hz").c_str());
    w.decoder = jsonField(f, "decoder");
    w.added = jsonField(f, "added");
    if (!w.id.empty() && w.hi > w.lo && (w.decoder == "none" || DecoderHost::choosable(w.decoder))) out.push_back(w);
  }
  return out;
}

std::string windowsDoc(const std::vector<DecodeWindow>& ws, bool pretty) {
  std::string s = pretty ? "{\"windows\":[\n" : "{\"windows\":[";
  for (std::size_t i = 0; i < ws.size(); ++i) {
    const DecodeWindow& w = ws[i];
    s += std::string(i ? (pretty ? ",\n" : ",") : "") + "{\"id\":" + jsonQuote(w.id) + ",\"lo_hz\":" + num(w.lo, 0) +
         ",\"hi_hz\":" + num(w.hi, 0) + ",\"decoder\":" + jsonQuote(w.decoder) + ",\"added\":" + jsonQuote(w.added) + "}";
  }
  return s + (pretty ? "\n]" : "]");
}

// The user's locks (locks.json in the frequency folder, beside the markers):
// a decoder kept on a frequency for good (DecodeLock).
struct MyLock {
  std::string id, decoder, label, added;
  double hz = 0, widthHz = 0;  // widthHz 0: the decoder's usual (DecoderHost::lockWidth)
  double cwWpm = 0;            // the Morse speed its station was read at (0: none yet)
};

std::vector<MyLock> readLocks(const std::string& path) {
  std::vector<MyLock> out;
  std::vector<JsonField> doc, list;
  if (!parseJsonObject(readFile(path), doc, nullptr) || !parseJsonArray(jsonField(doc, "locks"), list, nullptr)) return out;
  for (const auto& e : list) {
    std::vector<JsonField> f;
    if (!parseJsonObject(e.value, f, nullptr)) continue;
    MyLock k;
    k.id = jsonField(f, "id");
    k.hz = std::atof(jsonField(f, "hz").c_str());
    k.widthHz = std::atof(jsonField(f, "width_hz").c_str());
    k.decoder = jsonField(f, "decoder");
    k.label = jsonField(f, "label");
    k.added = jsonField(f, "added");
    k.cwWpm = std::atof(jsonField(f, "cw_wpm").c_str());
    if (!k.id.empty() && k.hz > 0 && DecoderHost::lockable(k.decoder)) out.push_back(k);
  }
  return out;
}

std::string lockJson(const MyLock& k) {
  return "{\"id\":" + jsonQuote(k.id) + ",\"hz\":" + num(k.hz, 0) + ",\"width_hz\":" + num(k.widthHz, 0) +
         ",\"decoder\":" + jsonQuote(k.decoder) + ",\"label\":" + jsonQuote(k.label) + ",\"added\":" + jsonQuote(k.added) +
         ",\"cw_wpm\":" + num(k.cwWpm, 1) + "}";
}

std::string locksDoc(const std::vector<MyLock>& ks) {
  std::string s = "{\"locks\":[";
  for (std::size_t i = 0; i < ks.size(); ++i) s += std::string(i ? "," : "") + "\n" + lockJson(ks[i]);
  return s + "\n]}\n";
}

std::vector<MyMarker> readMarkers(const std::string& path) {
  std::vector<MyMarker> out;
  std::vector<JsonField> doc, list;
  if (!parseJsonObject(readFile(path), doc, nullptr) || !parseJsonArray(jsonField(doc, "markers"), list, nullptr)) return out;
  for (const auto& e : list) {
    std::vector<JsonField> f;
    if (!parseJsonObject(e.value, f, nullptr)) continue;
    MyMarker m;
    m.id = jsonField(f, "id");
    m.hz = std::atof(jsonField(f, "hz").c_str());
    m.label = jsonField(f, "label");
    m.note = jsonField(f, "note");
    m.demod = jsonField(f, "demod");
    m.added = jsonField(f, "added");
    m.decoder = jsonField(f, "decoder");
    m.cwWpm = std::atof(jsonField(f, "cw_wpm").c_str());
    if (!m.decoder.empty() && !DecoderHost::choosable(m.decoder)) m.decoder.clear();
    if (!m.id.empty() && m.hz > 0) out.push_back(m);
  }
  return out;
}

std::string markersDoc(const std::vector<MyMarker>& ms) {
  std::string s = "{\"markers\":[\n";
  for (std::size_t i = 0; i < ms.size(); ++i) {
    const MyMarker& m = ms[i];
    s += std::string(i ? ",\n" : "") + "{\"id\":" + jsonQuote(m.id) + ",\"hz\":" + num(m.hz, 0) + ",\"label\":" + jsonQuote(m.label) +
         ",\"note\":" + jsonQuote(m.note) + ",\"demod\":" + jsonQuote(m.demod) + ",\"added\":" + jsonQuote(m.added) +
         ",\"decoder\":" + jsonQuote(m.decoder) + (m.cwWpm > 0 ? ",\"cw_wpm\":" + num(m.cwWpm, 1) : std::string()) + "}";
  }
  return s + "\n]}\n";
}

}  // namespace

void addMyMarkers(const std::string& path, FrequencyList& list) {
  for (const auto& m : readMarkers(path))
    list.addEntry(m.hz, m.note.empty() ? m.label : m.label + " - " + m.note, "my markers", m.demod);
}

namespace {

// The day of the month of the last Sunday of a month (1-12) of a year.
int lastSunday(int year, int month) {
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int n = days[month - 1];
  if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)) n = 29;
  // Day of the week of the month's last day (Sakamoto's method; 0 = Sunday).
  static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
  const int y = month < 3 ? year - 1 : year;
  const int dow = (y + y / 4 - y / 100 + y / 400 + t[month - 1] + n) % 7;
  return n - dow;
}

// Seasons as a number to compare: year * 2, + 1 for B.
int seasonIndex(const std::string& s) {
  if (s.size() != 3 || (s[0] != 'A' && s[0] != 'B') || !std::isdigit(static_cast<unsigned char>(s[1])) ||
      !std::isdigit(static_cast<unsigned char>(s[2])))
    return -1;
  return (s[1] - '0') * 20 + (s[2] - '0') * 2 + (s[0] == 'B' ? 1 : 0);
}

}  // namespace

std::string ClassifierApp::eibiSeasonAt(double unixTime) {
  const std::time_t t = static_cast<std::time_t>(unixTime);
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  const int year = tm.tm_year + 1900, month = tm.tm_mon + 1, day = tm.tm_mday;
  const bool afterMarch = month > 3 || (month == 3 && day >= lastSunday(year, 3));
  const bool afterOctober = month > 10 || (month == 10 && day >= lastSunday(year, 10));
  char out[8];
  if (afterOctober) std::snprintf(out, sizeof out, "B%02d", year % 100);
  else if (afterMarch) std::snprintf(out, sizeof out, "A%02d", year % 100);
  else std::snprintf(out, sizeof out, "B%02d", (year + 99) % 100);
  return out;
}

std::string ClassifierApp::eibiSeasonOf(const std::string& name) {
  std::string l;
  for (char c : name) l += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  for (const char* key : {"sked-", "eibi "}) {
    const auto p = l.find(key);
    if (p == std::string::npos) continue;
    const std::string s = l.substr(p + std::strlen(key), 3);
    if (s.size() == 3 && (s[0] == 'a' || s[0] == 'b') && std::isdigit(static_cast<unsigned char>(s[1])) &&
        std::isdigit(static_cast<unsigned char>(s[2])))
      return std::string(1, static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])))) + s.substr(1);
  }
  return "";
}

std::vector<ClassifierApp::Download> ClassifierApp::defaultDownloads(double unixTime) {
  // EiBi's seasons: A from the last Sunday of March, B from the last Sunday
  // of October (B26: winter 2026/27). The current one, else the one before
  // (a new season's file may not be there on its first days).
  const std::string s = eibiSeasonAt(unixTime);
  const char season = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
  const int yy = std::atoi(s.c_str() + 1);
  char cur[32], prev[32];
  std::snprintf(cur, sizeof cur, "sked-%c%02d.csv", season, yy);
  if (season == 'a') std::snprintf(prev, sizeof prev, "sked-b%02d.csv", (yy + 99) % 100);
  else std::snprintf(prev, sizeof prev, "sked-a%02d.csv", yy);
  return {
      {"KiwiSDR community labels", "http://kiwisdr.com/dx/dx_community.json", "dx_community.json", 100, "", ""},
      {"KiwiSDR label categories", "http://kiwisdr.com/dx/dx_community_config.json", "dx_community_config.json", 0, "", ""},
      {"EiBi schedule", std::string("http://www.eibispace.de/dx/") + cur, cur, 1000, std::string("http://www.eibispace.de/dx/") + prev, prev},
  };
}

void ClassifierApp::setDownloads(std::vector<Download> d) {
  std::lock_guard<std::mutex> l(sideMu_);
  downloads_ = std::move(d);
}

void ClassifierApp::reloadDatabases() {
  std::function<std::shared_ptr<const FrequencyList>()> reload;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    reload = frequencyReload_;
  }
  reloadRules();
  if (!reload) return;
  setFrequencies(reload());
  web_.broadcastText(databasesJson());
}

void ClassifierApp::runDownloads() {
  std::vector<Download> list;
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    list = downloads_.empty() ? defaultDownloads(unixNowSeconds()) : downloads_;
    folder = frequenciesFolder_;
  }
  std::error_code ec;
  std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
  std::string items;
  auto progress = [&](const char* state) {
    web_.broadcastText(std::string("{\"type\":\"download\",\"state\":\"") + state + "\",\"items\":[" + items + "]}");
  };
  progress("running");
  bool any = false;
  for (const Download& d : list) {
    if (stopping_) break;
    std::string file = d.file, error;
    std::size_t entries = 0;
    HttpResult r = httpGet(d.url, 15000, 32u << 20, &stopping_);
    if (!r.error.empty() && !d.fallbackUrl.empty()) {
      HttpResult f = httpGet(d.fallbackUrl, 15000, 32u << 20, &stopping_);
      if (f.error.empty()) r = f, file = d.fallbackFile;
    }
    if (!r.error.empty()) {
      error = r.error;
    } else if (d.minEntries > 0) {
      // Kept only if it reads as such a list (a server's error page does not).
      FrequencyList probe;
      entries = probe.addText(r.body, file);
      if (entries < d.minEntries) error = "not_a_list";
    }
    if (error.empty() && !writeFile(pathIn(folder, file), r.body)) error = "cannot_write";
    if (error.empty()) any = true;
    items += std::string(items.empty() ? "" : ",") + "{\"name\":" + jsonQuote(d.name) + ",\"file\":" + jsonQuote(file) +
             ",\"ok\":" + (error.empty() ? "true" : "false") + ",\"entries\":" + std::to_string(entries) +
             ",\"bytes\":" + std::to_string(r.body.size()) + ",\"error\":" + jsonQuote(error) + "}";
    std::printf("download %s (%s): %s\n", d.name.c_str(), r.finalUrl.c_str(), error.empty() ? "ok" : error.c_str());
    std::fflush(stdout);
    progress("running");
  }
  if (any && !stopping_) reloadDatabases();
  progress("done");
  downloading_ = false;
}

std::string ClassifierApp::myMarkersJson() const {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "{\"markers\":[]}";
  std::string s = "{\"markers\":[";
  bool first = true;
  for (const auto& m : readMarkers(pathIn(folder, myMarkersFile()))) {
    s += std::string(first ? "" : ",") + "{\"id\":" + jsonQuote(m.id) + ",\"hz\":" + num(m.hz, 0) + ",\"label\":" + jsonQuote(m.label) +
         ",\"note\":" + jsonQuote(m.note) + ",\"demod\":" + jsonQuote(m.demod) + ",\"added\":" + jsonQuote(m.added) +
         ",\"decoder\":" + jsonQuote(m.decoder) + ",\"cw_wpm\":" + num(m.cwWpm, 1) + "}";
    first = false;
  }
  return s + "]}";
}

// The user's windows and markers with a decoder, as the receivers' rules.
void ClassifierApp::reloadRules() {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  auto rules = std::make_shared<std::vector<DecodeRule>>();
  auto locks = std::make_shared<std::vector<DecodeLock>>();
  if (!folder.empty()) {
    for (const auto& w : readWindows(pathIn(folder, kWindowsFile))) rules->push_back({w.lo, w.hi, w.decoder});
    // A marker's: its frequency +- 1.5 kHz (it may be the signal's centre or
    // its dial frequency).
    for (const auto& m : readMarkers(pathIn(folder, myMarkersFile())))
      if (m.decoder == "Voice USB") rules->push_back({m.hz, m.hz + 3000.0, m.decoder, m.id});  // (a voice's: its dial)
      else if (m.decoder == "Voice LSB") rules->push_back({m.hz - 3000.0, m.hz, m.decoder, m.id});
      else if (m.decoder == "Voice AM") rules->push_back({m.hz - 4500.0, m.hz + 4500.0, m.decoder, m.id});
      else if (!m.decoder.empty()) rules->push_back({m.hz - 1500.0, m.hz + 1500.0, m.decoder, m.id, m.cwWpm});
    for (const auto& k : readLocks(pathIn(folder, kLocksFile))) locks->push_back({k.id, k.hz, k.widthHz, k.decoder});
  }
  std::lock_guard<std::mutex> l(rxMu_);
  const auto& old = cfg_.pipeline.decoders.rules;
  bool same = old && old->size() == rules->size();
  for (std::size_t i = 0; same && i < rules->size(); ++i)
    same = (*old)[i].loHz == (*rules)[i].loHz && (*old)[i].hiHz == (*rules)[i].hiHz && (*old)[i].decoder == (*rules)[i].decoder &&
           (*old)[i].marker == (*rules)[i].marker;
  same = same || (!old && rules->empty());
  // (A lock's speed written to the file is no change: its decoder has it.)
  const auto& oldLocks = cfg_.pipeline.decoders.locks;
  bool sameLocks = oldLocks && oldLocks->size() == locks->size();
  for (std::size_t i = 0; sameLocks && i < locks->size(); ++i)
    sameLocks = (*oldLocks)[i].id == (*locks)[i].id && (*oldLocks)[i].hz == (*locks)[i].hz &&
                (*oldLocks)[i].widthHz == (*locks)[i].widthHz && (*oldLocks)[i].decoder == (*locks)[i].decoder;
  sameLocks = sameLocks || (!oldLocks && locks->empty());
  if (same && sameLocks) return;
  if (!same) cfg_.pipeline.decoders.rules = rules;
  if (!sameLocks) cfg_.pipeline.decoders.locks = locks;
  for (auto& [id, r] : rx_) {
    std::lock_guard<std::mutex> lk(r->m);
    auto p = r->newPolicy ? std::make_unique<DecoderHost::Config>(*r->newPolicy) : std::make_unique<DecoderHost::Config>(cfg_.pipeline.decoders);
    p->rules = cfg_.pipeline.decoders.rules;
    p->locks = cfg_.pipeline.decoders.locks;
    r->newPolicy = std::move(p);
  }
}

std::string ClassifierApp::locksJson() const {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  std::string s = "{\"locks\":[";
  bool first = true;
  if (!folder.empty())
    for (const auto& k : readLocks(pathIn(folder, kLocksFile))) {
      s += std::string(first ? "" : ",") + lockJson(k);
      first = false;
    }
  s += "],\"decoders\":[";
  first = true;
  for (const auto& d : DecoderHost::lockDecoders()) {
    s += std::string(first ? "" : ",") + "{\"name\":" + jsonQuote(d) + ",\"width\":" + num(DecoderHost::lockWidth(d), 0) + "}";
    first = false;
  }
  return s + "],\"can_save\":" + (folder.empty() ? "false" : "true") + "}";
}

std::string ClassifierApp::saveLock(const std::vector<JsonField>& a) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "not_available";
  const double hz = std::atof(jsonField(a, "hz").c_str()), width = std::atof(jsonField(a, "width_hz").c_str());
  const std::string decoder = jsonField(a, "decoder"), id = jsonField(a, "id"), label = jsonField(a, "label");
  if (!DecoderHost::lockable(decoder)) return "unknown_decoder";
  if (!(hz >= 3e3 && hz <= 3e9)) return "bad_frequency";
  if (!(width == 0 || (width >= 20 && width <= 3000))) return "bad_width";
  if (utf8Length(label) > 80) return "too_long";
  {
    std::lock_guard<std::mutex> l(markersMu_);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
    const std::string path = pathIn(folder, kLocksFile);
    auto ks = readLocks(path);
    MyLock* k = nullptr;
    for (auto& x : ks)
      if (!id.empty() && x.id == id) k = &x;
    if (!id.empty() && !k) return "no_such_lock";
    if (!k) {
      ks.push_back({});
      k = &ks.back();
      k->id = "l" + std::to_string(static_cast<long long>(unixNowSeconds() * 1000));
      for (const auto& x : ks)
        if (&x != k && x.id == k->id) k->id += "x";
      k->added = isoUtc(unixNowSeconds()).substr(0, 19) + "Z";
    }
    // Another decoder, or another station: the speed learnt was not its.
    const double band = width > 0 ? width : DecoderHost::lockWidth(decoder);
    if (k->decoder != decoder || std::fabs(k->hz - hz) > 0.5 * band) k->cwWpm = 0;
    k->hz = std::round(hz);
    k->widthHz = std::round(width);
    k->decoder = decoder;
    k->label = label;
    if (!writeFile(path, locksDoc(ks))) return "cannot_write";
  }
  reloadRules();
  web_.broadcastText("{\"type\":\"locks\"}");
  return "";
}

std::string ClassifierApp::deleteLock(const std::string& id) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "not_available";
  {
    std::lock_guard<std::mutex> l(markersMu_);
    const std::string path = pathIn(folder, kLocksFile);
    auto ks = readLocks(path);
    const std::size_t before = ks.size();
    ks.erase(std::remove_if(ks.begin(), ks.end(), [&](const MyLock& k) { return k.id == id; }), ks.end());
    if (ks.size() == before) return "no_such_lock";
    if (!writeFile(path, locksDoc(ks))) return "cannot_write";
  }
  reloadRules();
  web_.broadcastText("{\"type\":\"locks\"}");
  return "";
}

std::string ClassifierApp::windowsJson() const {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  // (windowsDoc opens the object with its "windows" list.)
  std::string s = windowsDoc(folder.empty() ? std::vector<DecodeWindow>() : readWindows(pathIn(folder, kWindowsFile)), false) +
                  ",\"decoders\":[";
  bool first = true;
  for (const auto& d : DecoderHost::chosenDecoders()) {
    s += std::string(first ? "" : ",") + jsonQuote(d);
    first = false;
  }
  return s + "],\"can_save\":" + (folder.empty() ? "false" : "true") + "}";
}

std::string ClassifierApp::saveWindow(const std::vector<JsonField>& a) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "not_available";
  const double lo = std::atof(jsonField(a, "lo_hz").c_str()), hi = std::atof(jsonField(a, "hi_hz").c_str());
  const std::string decoder = jsonField(a, "decoder"), id = jsonField(a, "id");
  if (!(lo >= 1e3 && hi > lo + 20 && hi <= 3e9 && hi - lo <= 2e6)) return "bad_window";
  if (decoder != "none" && !DecoderHost::choosable(decoder)) return "unknown_decoder";
  {
    std::lock_guard<std::mutex> l(markersMu_);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
    const std::string path = pathIn(folder, kWindowsFile);
    auto ws = readWindows(path);
    DecodeWindow* w = nullptr;
    for (auto& x : ws)
      if (!id.empty() && x.id == id) w = &x;
    if (!id.empty() && !w) return "no_such_window";
    if (!w) {
      ws.push_back({});
      w = &ws.back();
      w->id = "w" + std::to_string(static_cast<long long>(unixNowSeconds() * 1000));
      for (const auto& x : ws)
        if (&x != w && x.id == w->id) w->id += "x";
      w->added = isoUtc(unixNowSeconds()).substr(0, 19) + "Z";
    }
    w->lo = std::round(lo);
    w->hi = std::round(hi);
    w->decoder = decoder;
    if (!writeFile(path, windowsDoc(ws, true) + "}\n")) return "cannot_write";
  }
  reloadRules();
  web_.broadcastText("{\"type\":\"windows\"}");
  return "";
}

std::string ClassifierApp::deleteWindow(const std::string& id) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "not_available";
  {
    std::lock_guard<std::mutex> l(markersMu_);
    const std::string path = pathIn(folder, kWindowsFile);
    auto ws = readWindows(path);
    const auto it = std::find_if(ws.begin(), ws.end(), [&](const DecodeWindow& w) { return w.id == id; });
    if (it == ws.end()) return "no_such_window";
    ws.erase(it);
    if (!writeFile(path, windowsDoc(ws, true) + "}\n")) return "cannot_write";
  }
  reloadRules();
  web_.broadcastText("{\"type\":\"windows\"}");
  return "";
}

std::string ClassifierApp::saveMarker(const std::vector<JsonField>& a) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "not_available";
  const double hz = std::atof(jsonField(a, "hz").c_str());
  std::string label = jsonField(a, "label"), note = jsonField(a, "note"), demod = jsonField(a, "demod"), id = jsonField(a, "id");
  const std::string decoder = jsonField(a, "decoder");
  if (!decoder.empty() && !DecoderHost::choosable(decoder)) return "unknown_decoder";
  if (!(hz >= 3e3 && hz <= 3e9)) return "bad_frequency";
  if (label.empty()) return "no_label";
  if (utf8Length(label) > 80 || utf8Length(note) > 300) return "too_long";
  if (!demod.empty() && demod != "USB" && demod != "LSB" && demod != "CW" && demod != "AM") return "unknown_mode";
  {
    std::lock_guard<std::mutex> l(markersMu_);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
    const std::string path = pathIn(folder, myMarkersFile());
    auto ms = readMarkers(path);
    MyMarker* m = nullptr;
    for (auto& x : ms)
      if (!id.empty() && x.id == id) m = &x;
    if (!id.empty() && !m) return "no_such_marker";
    if (!m) {
      ms.push_back({});
      m = &ms.back();
      m->id = "m" + std::to_string(static_cast<long long>(unixNowSeconds() * 1000));
      for (const auto& x : ms)
        if (&x != m && x.id == m->id) m->id += "x";
      m->added = isoUtc(unixNowSeconds()).substr(0, 19) + "Z";
    }
    m->hz = std::round(hz);
    m->label = label;
    m->note = note;
    m->demod = demod;
    m->decoder = decoder;
    if (!writeFile(path, markersDoc(ms))) return "cannot_write";
  }
  reloadDatabases();  // (and the windows: a marker's decoder is one)
  web_.broadcastText("{\"type\":\"my_markers\"}");
  return "";
}

std::string ClassifierApp::deleteMarker(const std::string& id) {
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return "not_available";
  {
    std::lock_guard<std::mutex> l(markersMu_);
    const std::string path = pathIn(folder, myMarkersFile());
    auto ms = readMarkers(path);
    const std::size_t before = ms.size();
    ms.erase(std::remove_if(ms.begin(), ms.end(), [&](const MyMarker& m) { return m.id == id; }), ms.end());
    if (ms.size() == before) return "no_such_marker";
    if (!writeFile(path, markersDoc(ms))) return "cannot_write";
  }
  reloadDatabases();
  web_.broadcastText("{\"type\":\"my_markers\"}");
  return "";
}

// ------------------------------------------- frequency lists and tasks ----

std::shared_ptr<const FrequencyList> ClassifierApp::frequencies() const {
  std::lock_guard<std::mutex> l(sideMu_);
  return frequencies_;
}

void ClassifierApp::setFrequencies(std::shared_ptr<const FrequencyList> list) {
  {
    std::lock_guard<std::mutex> l(sideMu_);
    frequencies_ = list;
  }
  std::lock_guard<std::mutex> l(rxMu_);
  cfg_.pipeline.decoders.frequencies = list;  // for receivers declared later
  for (auto& [id, r] : rx_) {
    std::lock_guard<std::mutex> lk(r->m);
    r->newList = list;
  }
}

void ClassifierApp::setFrequencyReload(std::function<std::shared_ptr<const FrequencyList>()> reload,
                                       const std::string& folder) {
  std::lock_guard<std::mutex> l(sideMu_);
  frequencyReload_ = std::move(reload);
  frequenciesFolder_ = folder;
}

void ClassifierApp::setRecordings(const std::string& folder, bool allowed) {
  std::lock_guard<std::mutex> l(sideMu_);
  recordingsFolder_ = folder;
  recordingAllowed_ = allowed;
}

void ClassifierApp::setPictures(const std::string& folder) {
  std::lock_guard<std::mutex> l(sideMu_);
  picturesFolder_ = folder;
}

void ClassifierApp::setFolderOpener(std::function<void(const std::string&)> open) {
  std::lock_guard<std::mutex> l(sideMu_);
  openFolder_ = std::move(open);
}

void ClassifierApp::setDiagnostics(DiagnosticsFn make, const std::string& folder) {
  std::lock_guard<std::mutex> l(sideMu_);
  diagnostics_ = std::move(make);
  reportsFolder_ = folder;
}

void ClassifierApp::runDiagnostics(bool rates) {
  DiagnosticsFn make;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    make = diagnostics_;
  }
  web_.broadcastText("{\"type\":\"diagnostics\",\"state\":\"running\",\"rates\":" + std::string(rates ? "true" : "false") + "}");
  std::string error;
  const std::string path = make(rates, [this](const std::string& line) {
    web_.broadcastText("{\"type\":\"diagnostics\",\"state\":\"line\",\"line\":" + jsonQuote(line) + "}");
  }, &error);
  if (path.empty()) {
    web_.broadcastText("{\"type\":\"diagnostics\",\"state\":\"failed\",\"message\":" + jsonQuote(error) + "}");
  } else {
    const std::string name = std::filesystem::u8path(path).filename().u8string();
    web_.broadcastText("{\"type\":\"diagnostics\",\"state\":\"done\",\"file\":" + jsonQuote(name) +
                       ",\"path\":" + jsonQuote(path) + "}");
  }
  diagnosing_ = false;
}

namespace {

std::string markerJson(const ListedFrequency& e, double now) {
  return "{\"hz\":" + num(e.hz, 0) + ",\"label\":" + jsonQuote(e.label) + ",\"mode\":" + jsonQuote(e.mode) +
         ",\"source\":" + jsonQuote(e.source) + ",\"demod\":" + jsonQuote(e.demod) + ",\"on\":" +
         (e.onAir(now) ? "true" : "false") + (e.startMin >= 0 ? ",\"start\":" + std::to_string(e.startMin) + ",\"stop\":" +
                                                                  std::to_string(e.stopMin)
                                                            : std::string()) +
         (e.category >= 0 ? ",\"cat\":" + std::to_string(e.category) : std::string()) + "}";
}

std::string lowered(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// `word` in `text`, not as part of a longer word ("fax" in "Halifax" is not).
bool hasWord(const std::string& text, const std::string& word) {
  auto alnum = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; };
  for (std::size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1))
    if ((at == 0 || !alnum(text[at - 1])) && (at + word.size() >= text.size() || !alnum(text[at + word.size()]))) return true;
  return false;
}

double unixNow() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

}  // namespace

// /api/markers?lo_khz=&hi_khz= : the entries in a band (the waterfall's);
// ?text= : entries whose label, mode or source contains the text (the
// search of the databases window). `limit` (default 2000).
HttpResponse ClassifierApp::apiMarkers(const HttpRequest& q) {
  const auto list = frequencies();
  const double lo = param(q, "lo_khz", 0) * 1e3, hi = param(q, "hi_khz", 1e7) * 1e3, now = unixNow();
  const std::size_t limit = static_cast<std::size_t>(std::clamp(param(q, "limit", 2000), 1.0, 20000.0));
  auto it = q.query.find("text");
  const std::string text = it == q.query.end() ? "" : lowered(it->second);
  std::string out = "{\"markers\":[";
  std::size_t n = 0, more = 0;
  if (list)
    for (const auto& e : list->entries()) {
      if (e.hz < lo || e.hz > hi) continue;
      if (!text.empty() && lowered(e.label + " " + e.mode + " " + e.source).find(text) == std::string::npos) continue;
      if (n >= limit) {
        ++more;
        continue;
      }
      out += (n++ ? "," : "") + markerJson(e, now);
    }
  return json(out + "],\"more\":" + std::to_string(more) + "}");
}

std::string ClassifierApp::databasesJson() const {
  const auto list = frequencies();
  std::string folder;
  bool canReload, canOpen;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
    canReload = static_cast<bool>(frequencyReload_);
    canOpen = static_cast<bool>(openFolder_);
  }
  // KiwiSDR's label types (dx_community_config.json, if downloaded): the
  // names and colours of the categories the markers carry.
  std::string cats;
  if (!folder.empty()) {
    std::vector<JsonField> doc, types;
    if (parseJsonObject(readFile(pathIn(folder, "dx_community_config.json")), doc, nullptr) &&
        parseJsonArray(jsonField(doc, "dx_type"), types, nullptr))
      for (const auto& t : types) {
        std::vector<JsonField> f;
        if (!parseJsonObject(t.value, f, nullptr)) continue;
        const std::string name = jsonField(f, "name"), color = jsonField(f, "color");
        // Only what a CSS colour can be made of.
        bool safe = color.size() < 40;
        for (char c : color) safe = safe && (std::isalnum(static_cast<unsigned char>(c)) || c == '(' || c == ')' || c == ',' || c == '%' || c == '#' || c == ' ' || c == '.');
        cats += std::string(cats.empty() ? "" : ",") + "{\"key\":" + std::to_string(std::atoi(jsonField(f, "key").c_str())) +
                ",\"name\":" + jsonQuote(utf8Cut(name, 40)) + ",\"color\":" + jsonQuote(safe ? color : "") + "}";
      }
  }
  std::string out = "{\"type\":\"databases\",\"folder\":" + jsonQuote(folder) + ",\"categories\":[" + cats + "],\"can_reload\":" +
                    (canReload ? "true" : "false") + ",\"can_open\":" + (canOpen ? "true" : "false") + ",\"databases\":[";
  bool first = true;
  std::string loaded;  // the newest EiBi season among the lists
  if (list)
    for (const auto& [name, count] : list->sources()) {
      out += std::string(first ? "" : ",") + "{\"name\":" + jsonQuote(name) + ",\"entries\":" + std::to_string(count) + "}";
      first = false;
      const std::string s = eibiSeasonOf(name);
      if (seasonIndex(s) > seasonIndex(loaded)) loaded = s;
    }
  out += "]";
  // An EiBi schedule of an earlier season than now: its broadcasts have
  // moved (the UI says so and offers the download).
  if (!loaded.empty()) {
    const std::string now = eibiSeasonAt(unixNowSeconds());
    out += ",\"eibi_loaded\":" + jsonQuote(loaded) + ",\"eibi_current\":" + jsonQuote(now) +
           ",\"eibi_old\":" + (seasonIndex(loaded) < seasonIndex(now) ? "true" : "false");
  }
  return out + "}";
}

// The tasks as catalogue/recording_tasks.json defines them, each with the
// frequencies the loaded lists give for it and the recordings made so far.
std::string ClassifierApp::tasksJson() const {
  const auto list = frequencies();
  std::string folder;
  bool allowed;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = recordingsFolder_;
    allowed = recordingAllowed_ && !recordingsFolder_.empty();
  }
  // Recordings made: the task is the word after the time in the file name.
  std::map<std::string, int> have;
  if (!folder.empty()) {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(std::filesystem::u8path(folder), ec), end; !ec && it != end; it.increment(ec)) {
      const std::string name = it->path().filename().u8string();
      const std::string ext = ".sigmf-meta";
      if (name.size() < ext.size() + 21 || name.compare(name.size() - ext.size(), ext.size(), ext) != 0) continue;
      const std::size_t a = 20, b = name.rfind('_');
      if (b != std::string::npos && b > a) ++have[name.substr(a, b - a)];
    }
  }
  const double now = unixNow();
  std::vector<JsonField> doc, tasks;
  std::string out = "{\"folder\":" + jsonQuote(folder) + ",\"can_record\":" + (allowed ? "true" : "false") + ",\"tasks\":[";
  if (parseJsonObject(recordingTasksText(), doc, nullptr) && parseJsonArray(jsonField(doc, "tasks"), tasks, nullptr)) {
    bool firstTask = true;
    for (const auto& t : tasks) {
      std::vector<JsonField> f, modes, find;
      if (!parseJsonObject(t.value, f, nullptr)) continue;
      parseJsonArray(jsonField(f, "modes"), modes, nullptr);
      parseJsonArray(jsonField(f, "find"), find, nullptr);
      const std::string id = jsonField(f, "id");
      std::string freqs;
      std::size_t n = 0, total = 0;
      if (list && (!modes.empty() || !find.empty()))
        for (const auto& e : list->entries()) {
          bool match = false;
          for (const auto& m : modes) match = match || (!e.mode.empty() && e.mode == m.value);
          if (!match && !find.empty()) {
            const std::string label = lowered(e.label);
            for (const auto& w : find) match = match || hasWord(label, lowered(w.value));
          }
          if (!match) continue;
          ++total;
          if (n < 60) freqs += (n++ ? "," : "") + markerJson(e, now);
        }
      out += std::string(firstTask ? "" : ",") + "{\"id\":" + jsonQuote(id) + ",\"group\":" + jsonQuote(jsonField(f, "group")) +
             ",\"title\":" + jsonQuote(jsonField(f, "title")) + ",\"want\":" + std::to_string(std::atoi(jsonField(f, "want").c_str())) +
             ",\"seconds\":" + std::to_string(std::atoi(jsonField(f, "seconds").c_str())) + ",\"have\":" +
             std::to_string(have.count(fileWord(id)) ? have[fileWord(id)] : 0) + ",\"listed\":" + std::to_string(total) +
             ",\"freqs\":[" + freqs + "]}";
      firstTask = false;
    }
  }
  return out + "]}";
}

void ClassifierApp::onEmission(Receiver& r, Pipeline::EmissionEvent k, const Emission& e) {
  const std::string label = r.pipeline->label(e.id);
  r.autoRec->emission(*r.pipeline, k, e, label);
  const char* ev = k == Pipeline::EmissionEvent::Started ? "start" : k == Pipeline::EmissionEvent::Updated ? "update" : "end";
  {
    std::lock_guard<std::mutex> l(storeMu_);
    store_.putEmission(r.rx, e, label);
  }
  // Updated and sent under r.m, as onWsOpen() takes its snapshot: a browser
  // that connects gets the snapshot and then the changes, in that order.
  std::lock_guard<std::mutex> l(r.m);
  std::string features;
  auto it = r.active.find(e.id);
  if (it != r.active.end()) features = it->second.features;
  if (k == Pipeline::EmissionEvent::Ended) {
    r.active.erase(e.id);
  } else {
    auto& a = r.active[e.id];
    a.e = e;
    a.label = label;
  }
  web_.broadcastText(emissionJson(r.rx, ev, e, label, features));
}

void ClassifierApp::onFeatures(Receiver& r, uint64_t id, const EmissionFeatures& f) {
  r.autoRec->features(id, f);
  const std::string json = f.json();
  {
    std::lock_guard<std::mutex> l(storeMu_);
    store_.putFeatures(r.rx, id, json);
  }
  std::lock_guard<std::mutex> l(r.m);
  auto it = r.active.find(id);
  if (it == r.active.end()) return;
  it->second.features = json;
  web_.broadcastText(emissionJson(r.rx, "update", it->second.e, it->second.label, json));
}

void ClassifierApp::onDecode(Receiver& r, const DecodeEvent& event) {
  r.autoRec->decoded(event.emissionId, event.decoder, event.freqHz);
  DecodeEvent d = event;
  if (d.image) {
    // The picture as a file; the text names it ("[picture NAME]"), which
    // the UI turns into the picture.
    std::string folder, name;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      folder = picturesFolder_;
    }
    if (!folder.empty()) {
      std::string stamp = isoUtc(d.utc).substr(0, 19);
      for (char& c : stamp)
        if (c == ':') c = '-';
      name = std::string(d.decoder == "SSTV" ? "sstv_" : "fax_") + stamp + "_" + num(d.freqHz / 1000.0, 1) + "kHz.png";
      std::error_code ec;
      std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
      std::ofstream out(std::filesystem::u8path(folder) / name, std::ios::binary);
      const std::string png = faxPng(*d.image);
      out.write(png.data(), static_cast<std::streamsize>(png.size()));
      if (!out) name.clear();
    }
    const std::size_t at = d.text.find("[picture]");
    if (at != std::string::npos) d.text.replace(at, 9, name.empty() ? "picture (not kept)" : "[picture " + name + "]");
    d.image.reset();
  }
  {
    std::lock_guard<std::mutex> l(storeMu_);
    store_.putDecode(r.rx, d);
  }
  {
    std::lock_guard<std::mutex> l(r.m);
    auto it = r.active.find(d.emissionId);
    if (it != r.active.end() && it->second.label.empty() && d.first) it->second.label = d.decoder;
  }
  web_.broadcastText(decodeJson(r.rx, d));
}

void ClassifierApp::onWaterfall(Receiver& r, const WaterfallRow& row) {
  if (web_.clients() == 0) return;
  web_.broadcastBinary(waterfallMessage(r.rx, row), true);
}

std::string ClassifierApp::statusJson() const {
  std::string s = "{\"type\":\"status\",\"version\":" + jsonQuote(HFC_VERSION) + ",\"source\":" + jsonQuote(source_) +
                  ",\"dropped\":" + std::to_string(dropped_.load()) + ",\"session\":" + std::to_string(session_.load());
  SettingsProvider settings;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    settings = settingsProvider_;
    s += ",\"mode\":" + jsonQuote(mode_) + ",\"source_state\":" + jsonQuote(sourceState_) +
         ",\"source_detail\":" + jsonQuote(sourceDetail_) + ",\"system_language\":" + jsonQuote(systemLanguage_) +
         ",\"log\":" + jsonQuote(cfg_.dbPath) + ",\"log_mb\":" + num(logUsedMb_.load(), 1) +
         ",\"diagnostics\":" + (diagnostics_ ? "true" : "false");
  }
  // Not under sideMu_: the provider takes the runner's lock, under which a
  // change of the settings calls setLogRetention() and others that take
  // sideMu_. The two at once would wait for each other for good.
  if (settings) s += ",\"settings\":" + settings();
  s += ",\"receivers\":[";
  std::lock_guard<std::mutex> l(rxMu_);
  bool first = true;
  for (const auto& [id, r] : rx_) {
    if (!first) s += ",";
    first = false;
    s += "{\"rx\":" + std::to_string(id) + ",\"name\":" + jsonQuote(r->name) +
         ",\"controllable\":" + (r->controllable ? "true" : "false") + ",\"rate\":" + num(r->rate, 0) +
         ",\"centre\":" + num(r->centre, 0) + "}";
  }
  return s + "]}";
}

void ClassifierApp::setSourceState(const std::string& state, const std::string& detail) {
  {
    std::lock_guard<std::mutex> l(sideMu_);
    if (state == sourceState_ && detail == sourceDetail_) return;
    sourceState_ = state;
    sourceDetail_ = detail;
  }
  if (started_) web_.broadcastText(statusJson());
}

void ClassifierApp::setMode(const std::string& mode) {
  std::lock_guard<std::mutex> l(sideMu_);
  mode_ = mode;
}

void ClassifierApp::setSystemLanguage(const std::string& language) {
  std::lock_guard<std::mutex> l(sideMu_);
  systemLanguage_ = language;
}

void ClassifierApp::setSettingsHandlers(SettingsProvider provider, SettingsHandler apply, std::function<void()> reconnect) {
  std::lock_guard<std::mutex> l(sideMu_);
  settingsProvider_ = std::move(provider);
  settingsApply_ = std::move(apply);
  reconnect_ = std::move(reconnect);
}

void ClassifierApp::onWsOpen(int client) {
  web_.sendText(client, statusJson());
  web_.sendText(client, transcriptionJson());
  web_.sendText(client, autoRecordJson());
  {
    std::vector<std::string> rec;
    {
      std::lock_guard<std::mutex> l(rxMu_);
      for (const auto& [id, r] : rx_) rec.push_back(recordingJson(*r));
    }
    for (const auto& m : rec) web_.sendText(client, m);
  }
  // This run's emissions that have ended: the latest 1000, and every one
  // with decoded text (up to 3000), so that a browser that connects again
  // (a tab woken from sleep, the PC from standby) has the text it showed
  // before, each with its row.
  std::vector<StoredEmission> ended;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    Query q;
    q.session = store_.session();
    q.limit = 1000;
    ended = store_.emissions(q);
    q.limit = 3000;
    q.decodedOnly = true;
    std::set<std::pair<int, uint64_t>> have;
    for (const auto& e : ended) have.insert({e.rx, e.id});
    for (auto& e : store_.emissions(q))
      if (have.insert({e.rx, e.id}).second) ended.push_back(std::move(e));
    std::sort(ended.begin(), ended.end(), [](const StoredEmission& a, const StoredEmission& b) { return a.startUtc > b.startUtc; });
  }
  for (auto it = ended.rbegin(); it != ended.rend(); ++it) {
    if (!it->ended) continue;  // those on the air come with the snapshot below
    Emission e;
    e.id = it->id;
    e.startUtc = it->startUtc;
    e.endUtc = it->endUtc;
    e.loHz = it->loHz;
    e.hiHz = it->hiHz;
    e.centreHz = it->centreHz;
    e.peakSnrDb = static_cast<float>(it->peakSnrDb);
    e.meanSnrDb = static_cast<float>(it->meanSnrDb);
    e.duty = it->duty;
    e.driftHzPerSecond = it->driftHzPerSecond;
    web_.sendText(client, emissionJson(it->rx, "end", e, it->label, it->features));
  }
  // What is on the air now, and the latest decodes.
  {
    std::lock_guard<std::mutex> l(rxMu_);
    for (auto& [id, r] : rx_) {
      std::lock_guard<std::mutex> lk(r->m);
      for (const auto& [eid, a] : r->active) web_.sendText(client, emissionJson(id, "start", a.e, a.label, a.features));
    }
  }
  // This run's latest decodes (earlier runs numbered their emissions from 1
  // too: theirs would be attached to today's emissions of the same number).
  std::vector<StoredDecode> recent;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    Query q;
    q.session = store_.session();
    q.limit = 5000;
    recent = store_.decodes(q);
  }
  for (auto it = recent.rbegin(); it != recent.rend(); ++it) {
    DecodeEvent d;
    d.emissionId = it->emissionId;
    d.utc = it->utc;
    d.decoder = it->decoder;
    d.text = it->text;
    d.freqHz = it->freqHz;
    d.quality = it->quality;
    d.first = it->first;
    web_.sendText(client, decodeJson(it->rx, d));
  }
}

void ClassifierApp::onWsMessage(int client, const std::string& text) {
  std::vector<JsonField> f;
  if (!parseJsonObject(text, f, nullptr)) return;
  const std::string cmd = jsonField(f, "cmd");
  const int rx = std::atoi(jsonField(f, "rx").c_str());
  std::string result;
  bool controllable = false;
  {
    std::lock_guard<std::mutex> l(rxMu_);
    auto it = rx_.find(rx);
    controllable = it != rx_.end() && it->second->controllable;
  }
  if (cmd == "settings" || cmd == "reconnect") {
    SettingsHandler apply;
    std::function<void()> reconnect;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      apply = settingsApply_;
      reconnect = reconnect_;
    }
    if (cmd == "settings") result = apply ? apply(f) : "not_available";
    else if (reconnect) reconnect();
    else result = "not_available";
    if (result.empty()) web_.broadcastText(statusJson());
  } else if (cmd == "ignore") {
    // Leave an emission: its session ends, it gets no new one.
    const uint64_t id = std::strtoull(jsonField(f, "id").c_str(), nullptr, 10);
    std::lock_guard<std::mutex> l(rxMu_);
    auto it = rx_.find(rx);
    if (it == rx_.end() || id == 0) result = "no_receiver";
    else {
      std::lock_guard<std::mutex> lk(it->second->m);
      it->second->ignore.push_back(id);
    }
  } else if (cmd == "record") {
    result = record(rx, f);
  } else if (cmd == "reload_databases") {
    bool can;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      can = static_cast<bool>(frequencyReload_);
    }
    if (!can) result = "not_available";
    else reloadDatabases();
  } else if (cmd == "download_databases") {
    std::string folder;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      folder = frequenciesFolder_;
    }
    if (folder.empty()) result = "not_available";
    else if (downloading_.exchange(true)) result = "already_downloading";
    else {
      if (downloadThread_.joinable()) downloadThread_.join();
      downloadThread_ = std::thread([this] { runDownloads(); });
    }
  } else if (cmd == "diagnostics") {
    bool can;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      can = static_cast<bool>(diagnostics_);
    }
    if (!can) result = "not_available";
    else if (diagnosing_.exchange(true)) result = "already_running";
    else {
      if (diagnosticsThread_.joinable()) diagnosticsThread_.join();
      const bool rates = jsonField(f, "rates") == "1" || jsonField(f, "rates") == "true";
      diagnosticsThread_ = std::thread([this, rates] { runDiagnostics(rates); });
    }
  } else if (cmd == "marker_save") {
    result = saveMarker(f);
  } else if (cmd == "marker_delete") {
    result = deleteMarker(jsonField(f, "id"));
  } else if (cmd == "lock_save") {
    result = saveLock(f);
  } else if (cmd == "lock_delete") {
    result = deleteLock(jsonField(f, "id"));
  } else if (cmd == "log_save") {
    result = saveLogEntry(f);
  } else if (cmd == "window_save") {
    result = saveWindow(f);
  } else if (cmd == "window_delete") {
    result = deleteWindow(jsonField(f, "id"));
  } else if (cmd == "open_folder") {
    std::function<void(const std::string&)> open;
    std::string folder;
    {
      std::lock_guard<std::mutex> l(sideMu_);
      open = openFolder_;
      const std::string which = jsonField(f, "which");
      folder = which == "recordings" ? recordingsFolder_
               : which == "auto"     ? autoFolder_
               : which == "reports"  ? reportsFolder_
                                     : frequenciesFolder_;
    }
    if (!open || folder.empty()) result = "not_available";
    else {
      std::error_code ec;
      std::filesystem::create_directories(std::filesystem::u8path(folder), ec);
      open(folder);
    }
  } else if (cmd == "transcribe") {
    const std::string on = jsonField(f, "on");
    if (!controllable) result = "not_controllable";
    else result = transcribe(rx, on == "1" || on == "true");
  } else if (cmd != "listen" && cmd != "tune") {
    result = "unknown_command";
  } else {
    std::lock_guard<std::mutex> l(controlMu_);
    if (!controllable || !control_) result = "not_controllable";
    else result = control_(rx, cmd, f);
  }
  web_.sendText(client, std::string("{\"type\":\"result\",\"cmd\":") + jsonQuote(cmd) +
                            ",\"ok\":" + (result.empty() ? "true" : "false") + ",\"message\":" + jsonQuote(result) + "}");
}

void ClassifierApp::setTranscription(const Transcription& t) {
  {
    std::lock_guard<std::mutex> l(transcribeInfoMu_);
    transcription_ = t;
  }
  if (started_) web_.broadcastText(transcriptionJson());
}

void ClassifierApp::setTuning(TuningFn fn) {
  std::lock_guard<std::mutex> l(transcribeInfoMu_);
  tuning_ = std::move(fn);
}

std::string ClassifierApp::transcriptionJson() const {
  Transcription t;
  std::string error;
  {
    std::lock_guard<std::mutex> l(transcribeInfoMu_);
    t = transcription_;
    error = transcribeError_;
  }
  std::string model;
  for (const auto& folder : t.modelFolders)
    if (model.empty()) model = Transcriber::findModel(folder);
  const Transcriber::Status st = transcriber_.status();
  const int rx = transcribeRx_.load();
  return std::string("{\"type\":\"transcription\",\"available\":") + (Transcriber::available() ? "true" : "false") +
         ",\"model\":" + jsonQuote(model.empty() ? "" : std::filesystem::u8path(model).filename().u8string()) +
         ",\"rx\":" + std::to_string(rx) + ",\"state\":" + jsonQuote(st.state) +
         ",\"queued\":" + std::to_string(st.queued) + ",\"dropped\":" + num(st.droppedSeconds, 1) +
         ",\"language\":" + jsonQuote(st.state == "off" ? t.language : st.language) +
         ",\"language_fixed\":" + (st.languageFixed ? "true" : "false") +
         ",\"threads\":" + std::to_string(t.threads > 0 ? t.threads : Transcriber::defaultThreads()) +
         ",\"error\":" + jsonQuote(error) + "}";
}

std::string ClassifierApp::transcribe(int rx, bool on) {
  std::lock_guard<std::mutex> l(transcribeMu_);
  auto audio = [this](int r, bool v) {
    std::lock_guard<std::mutex> lc(controlMu_);
    if (!control_) return std::string("not_controllable");
    JsonField f;
    f.key = "on";
    f.value = v ? "1" : "0";
    f.isString = true;
    return control_(r, "audio", {f});
  };
  auto report = [this](const std::string& error) {
    {
      std::lock_guard<std::mutex> li(transcribeInfoMu_);
      transcribeError_ = error;
    }
    web_.broadcastText(transcriptionJson());
    return error;
  };
  const int cur = transcribeRx_.load();
  if (!on) {
    if (cur < 0) return report("");
    transcribeRx_ = -1;
    audio(cur, false);
    // The last stretch is still transcribed, without holding up the UI.
    if (transcribeStop_.joinable()) transcribeStop_.join();
    transcribeStop_ = std::thread([this] { transcriber_.stop(false); });
    return report("");
  }
  if (cur >= 0) {
    transcribeRx_ = -1;
    audio(cur, false);
  }
  if (transcribeStop_.joinable()) transcribeStop_.join();
  Transcription t;
  {
    std::lock_guard<std::mutex> li(transcribeInfoMu_);
    t = transcription_;
  }
  TranscriberConfig cfg;
  for (const auto& folder : t.modelFolders)
    if (cfg.modelPath.empty()) cfg.modelPath = Transcriber::findModel(folder);
  cfg.language = t.language;
  cfg.threads = t.threads;
  cfg.speechFilter = t.speechFilter;
  cfg.clean = t.clean;
  std::string error;
  if (!transcriber_.start(
          cfg, [this, rx](const TranscriptLine& line) { onTranscript(rx, line); },
          [this](const std::string&) { web_.broadcastText(transcriptionJson()); }, &error))
    return report(error);
  const std::string refused = audio(rx, true);
  if (!refused.empty()) {
    transcriber_.stop(true);
    return report(refused);
  }
  transcribeRx_ = rx;
  return report("");
}

void ClassifierApp::feedAudio(int rx, const int16_t* lr, std::size_t frames, double utc) {
  if (transcribeRx_.load() != rx || frames == 0) return;
  thread_local std::vector<float> mono;
  mono.resize(frames);
  for (std::size_t i = 0; i < frames; ++i)
    mono[i] = (static_cast<float>(lr[2 * i]) + static_cast<float>(lr[2 * i + 1])) * (0.5f / 32768.0f);
  transcriber_.addAudio(mono.data(), frames, 48000, utc);
}

void ClassifierApp::onTranscript(int rx, const TranscriptLine& line) {
  TuningFn tuning;
  {
    std::lock_guard<std::mutex> l(transcribeInfoMu_);
    tuning = tuning_;
  }
  double vfo = 0;
  std::string mode;
  if (tuning) tuning(rx, vfo, mode);
  DecodeEvent d;
  d.utc = line.utc;
  d.decoder = "Transcript";
  d.freqHz = vfo;
  d.quality = line.quality;
  std::string tag = line.language;
  if (!mode.empty()) tag += (tag.empty() ? "" : ", ") + mode;
  d.text = (tag.empty() ? "" : "[" + tag + "] ") + line.text;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    store_.putDecode(rx, d);
  }
  web_.broadcastText(decodeJson(rx, d));
}

HttpResponse ClassifierApp::apiEmissions(const HttpRequest& r) {
  std::vector<StoredEmission> es;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    es = store_.emissions(queryOf(r));
  }
  std::string s = "[";
  for (std::size_t i = 0; i < es.size(); ++i) {
    const auto& e = es[i];
    if (i) s += ",\n";
    s += "{\"session\":" + std::to_string(e.session) + ",\"id\":" + std::to_string(e.id) + ",\"rx\":" + std::to_string(e.rx) +
         ",\"start\":" + num(e.startUtc, 3) + ",\"end\":" + num(e.endUtc, 3) + ",\"lo\":" + num(e.loHz, 1) +
         ",\"hi\":" + num(e.hiHz, 1) + ",\"centre\":" + num(e.centreHz, 1) + ",\"snr\":" + num(e.meanSnrDb, 1) +
         ",\"peak\":" + num(e.peakSnrDb, 1) + ",\"duty\":" + num(e.duty, 2) + ",\"drift\":" + num(e.driftHzPerSecond, 3) +
         ",\"ended\":" + (e.ended ? "true" : "false") + ",\"label\":" + jsonQuote(e.label) +
         (e.features.empty() ? std::string() : ",\"features\":" + e.features) + "}";
  }
  return json(s + "]");
}

HttpResponse ClassifierApp::apiDecodes(const HttpRequest& r) {
  std::vector<StoredDecode> ds;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    auto sit = r.query.find("session");
    auto eit = r.query.find("emission");
    auto rit = r.query.find("rx");
    if (sit != r.query.end() && eit != r.query.end())
      ds = store_.decodesOf(std::atoll(sit->second.c_str()), rit == r.query.end() ? 0 : std::atoi(rit->second.c_str()),
                            std::strtoull(eit->second.c_str(), nullptr, 10));
    else
      ds = store_.decodes(queryOf(r));
  }
  std::string s = "[";
  for (std::size_t i = 0; i < ds.size(); ++i) {
    const auto& d = ds[i];
    if (i) s += ",\n";
    s += "{\"session\":" + std::to_string(d.session) + ",\"id\":" + std::to_string(d.emissionId) +
         ",\"rx\":" + std::to_string(d.rx) + ",\"utc\":" + num(d.utc, 3) + ",\"decoder\":" + jsonQuote(d.decoder) +
         ",\"freq\":" + num(d.freqHz, 1) + ",\"quality\":" + num(d.quality, 2) + ",\"first\":" +
         (d.first ? "true" : "false") + ",\"text\":" + jsonQuote(d.text) + "}";
  }
  return json(s + "]");
}

HttpResponse ClassifierApp::apiMarkerHistory(const HttpRequest& r) {
  const double hz = param(r, "hz", 0), width = std::clamp(param(r, "width", 150), 10.0, 5000.0);
  const int limit = static_cast<int>(std::clamp(param(r, "limit", 3000), 1.0, 20000.0));
  std::vector<StoredEmission> es;
  std::vector<StoredDecode> ds;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    Query q;
    q.minHz = hz - width;
    q.maxHz = hz + width;
    q.limit = limit;
    es = store_.emissions(q);
    for (const auto& e : es) {
      if (e.label.empty() || static_cast<int>(ds.size()) >= limit) continue;
      for (auto& d : store_.decodesOf(e.session, e.rx, e.id)) ds.push_back(std::move(d));
    }
  }
  std::sort(ds.begin(), ds.end(), [](const StoredDecode& a, const StoredDecode& b) { return a.utc > b.utc; });
  std::string s = "{\"hz\":" + num(hz, 0) + ",\"width\":" + num(width, 0) + ",\"session\":" + std::to_string(session_.load()) +
                  ",\"emissions\":[";
  for (std::size_t i = 0; i < es.size(); ++i) {
    const auto& e = es[i];
    s += std::string(i ? ",\n" : "") + "{\"session\":" + std::to_string(e.session) + ",\"id\":" + std::to_string(e.id) +
         ",\"rx\":" + std::to_string(e.rx) + ",\"start\":" + num(e.startUtc, 1) + ",\"end\":" + num(e.endUtc, 1) +
         ",\"centre\":" + num(e.centreHz, 1) + ",\"lo\":" + num(e.loHz, 1) + ",\"hi\":" + num(e.hiHz, 1) +
         ",\"snr\":" + num(e.meanSnrDb, 1) + ",\"label\":" + jsonQuote(e.label) + "}";
  }
  s += "],\"decodes\":[";
  for (std::size_t i = 0; i < ds.size(); ++i) {
    const auto& d = ds[i];
    s += std::string(i ? ",\n" : "") + "{\"session\":" + std::to_string(d.session) + ",\"id\":" + std::to_string(d.emissionId) +
         ",\"rx\":" + std::to_string(d.rx) + ",\"utc\":" + num(d.utc, 1) + ",\"decoder\":" + jsonQuote(d.decoder) +
         ",\"freq\":" + num(d.freqHz, 1) + ",\"text\":" + jsonQuote(d.text) + "}";
  }
  return json(s + "]}");
}

HttpResponse ClassifierApp::apiZoom(const HttpRequest& q) {
  HttpResponse r;
  r.contentType = "application/octet-stream";
  std::lock_guard<std::mutex> l(rxMu_);
  auto it = rx_.find(static_cast<int>(std::clamp(param(q, "rx", 0), -1.0, 1000.0)));
  if (it == rx_.end()) return HttpResponse::notFound();
  r.body = it->second->fine.rows(param(q, "lo", 0), param(q, "hi", 0), param(q, "since", 0));
  return r;
}

HttpResponse ClassifierApp::apiRadioLog(const HttpRequest& r) {
  // Entries begin with their first emission: from a few hours earlier, so
  // that a net on the air at `from` is the same entry whatever is asked for.
  // (`lead`: less for the window's table, asked for every few seconds.)
  const double kLead = std::clamp(param(r, "lead", 6 * 3600.0), 0.0, 24 * 3600.0);
  const double from = param(r, "from", 0), to = param(r, "to", 1e300);
  std::vector<StoredEmission> es;
  std::vector<StoredDecode> ds;
  std::vector<LogEdit> edits;
  Query q;
  q.fromUtc = from - kLead;
  q.toUtc = to;
  q.minHz = param(r, "min_khz", 0) * 1000.0;
  q.maxHz = param(r, "max_khz", 1e9) * 1000.0;
  q.limit = static_cast<int>(std::clamp(param(r, "limit", 20000), 1.0, 20000.0));
  q.forLog = true;
  {
    std::lock_guard<std::mutex> l(storeMu_);
    es = store_.emissions(q);
    Query said = q;  // what the operator listened to: of no emission
    said.label = "Transcript";
    for (auto& d : store_.decodes(said)) ds.push_back(std::move(d));
    edits = store_.logEdits(from - kLead, to);
  }
  // (Their text some at a time: the receivers write to the log meanwhile.)
  for (std::size_t i = 0; i < es.size();) {
    std::lock_guard<std::mutex> l(storeMu_);
    for (int n = 0; n < 200 && i < es.size(); ++i)
      if (!es[i].label.empty()) {
        ++n;
        for (auto& d : store_.decodesOf(es[i].session, es[i].rx, es[i].id)) ds.push_back(std::move(d));
      }
  }
  std::string s = "{\"entries\":[";
  bool first = true;
  auto add = [&](const std::string& entry, const LogEdit* edit) {
    s += std::string(first ? "" : ",\n") + "{\"auto\":" + entry + (edit ? ",\"edit\":" + edit->edit : std::string()) + "}";
    first = false;
  };
  std::vector<bool> used(edits.size(), false);
  for (const auto& e : trafficLog(es, ds)) {
    const LogEdit* edit = nullptr;
    for (std::size_t i = 0; i < edits.size(); ++i) {
      const LogEdit& x = edits[i];
      if (x.session != e.session || x.rx != e.rx || std::find(e.ids.begin(), e.ids.end(), x.emission) == e.ids.end()) continue;
      used[i] = true;
      if (!edit) edit = &x;
    }
    if (e.endUtc >= from) add(r.query.count("ids") ? trafficEntryJson(e, e.ids.size()) : trafficEntryJson(e), edit);
  }
  // Entries the user changed whose emissions are no longer in the log.
  for (std::size_t i = 0; i < edits.size(); ++i) {
    if (used[i] || edits[i].utc < from) continue;
    std::vector<JsonField> f;
    if (!parseJsonObject(edits[i].entry, f, nullptr)) continue;
    const double hz = std::atof(jsonField(f, "hz").c_str());
    if (hz >= q.minHz && hz <= q.maxHz) add(edits[i].entry, &edits[i]);
  }
  // (Only the newest emissions were read: since when.)
  if (!es.empty() && static_cast<int>(es.size()) >= q.limit) return json(s + "],\"complete\":false,\"since\":" + num(es.back().startUtc, 3) + "}");
  return json(s + "],\"complete\":true}");
}

std::string ClassifierApp::saveLogEntry(const std::vector<JsonField>& a) {
  LogEdit e;
  e.edit = jsonField(a, "edit");
  e.entry = jsonField(a, "entry");
  if (e.edit.size() > 16000 || e.entry.size() > 32000) return "too_long";
  std::vector<JsonField> f, x;
  if (!parseJsonObject(e.entry, x, nullptr) || (!e.edit.empty() && !parseJsonObject(e.edit, f, nullptr))) return "bad_entry";
  if (f.empty()) e.edit.clear();
  e.session = std::atoll(jsonField(x, "session").c_str());
  e.rx = std::atoi(jsonField(x, "rx").c_str());
  e.emission = static_cast<uint64_t>(std::atoll(jsonField(x, "id").c_str()));
  e.utc = std::atof(jsonField(x, "start").c_str());
  if (!e.session || !e.emission) return "bad_entry";
  {
    std::lock_guard<std::mutex> l(storeMu_);
    if (!store_.putLogEdit(e)) return "cannot_write";
  }
  web_.broadcastText("{\"type\":\"radio_log\"}");
  return "";
}

void ClassifierApp::onMarkerSpeed(const std::string& marker, double wpm) {
  const double now = unixNowSeconds();
  {
    std::lock_guard<std::mutex> l(markerSpeedMu_);
    auto it = markerSpeedSaved_.find(marker);
    if (it != markerSpeedSaved_.end() && (std::fabs(it->second.first - wpm) < 1.5 || now - it->second.second < 60.0)) return;
    markerSpeedSaved_[marker] = {wpm, now};
  }
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return;
  {
    std::lock_guard<std::mutex> l(markersMu_);
    const std::string path = pathIn(folder, myMarkersFile());
    auto ms = readMarkers(path);
    bool changed = false;
    for (auto& m : ms)
      if (m.id == marker && std::fabs(m.cwWpm - wpm) >= 1.5) {
        m.cwWpm = std::round(wpm * 10) / 10;
        changed = true;
      }
    // (The rules are not reloaded: the decoders have the speed already.)
    if (!changed || !writeFile(path, markersDoc(ms))) return;
  }
  web_.broadcastText("{\"type\":\"my_markers\"}");
}

void ClassifierApp::onLockSpeed(const std::string& lock, double wpm) {
  const double now = unixNowSeconds();
  {
    std::lock_guard<std::mutex> l(markerSpeedMu_);
    auto it = lockSpeedSaved_.find(lock);
    if (it != lockSpeedSaved_.end() && (std::fabs(it->second.first - wpm) < 1.5 || now - it->second.second < 60.0)) return;
    lockSpeedSaved_[lock] = {wpm, now};
  }
  std::string folder;
  {
    std::lock_guard<std::mutex> l(sideMu_);
    folder = frequenciesFolder_;
  }
  if (folder.empty()) return;
  {
    std::lock_guard<std::mutex> l(markersMu_);
    const std::string path = pathIn(folder, kLocksFile);
    auto ks = readLocks(path);
    bool changed = false;
    for (auto& k : ks)
      if (k.id == lock && std::fabs(k.cwWpm - wpm) >= 1.5) {
        k.cwWpm = std::round(wpm * 10) / 10;
        changed = true;
      }
    // (The receivers are not given the locks again: the decoder has the speed.)
    if (!changed || !writeFile(path, locksDoc(ks))) return;
  }
  web_.broadcastText("{\"type\":\"locks\"}");
}

namespace {

// A row for the window's Excel file: its text is what was received, not the
// decoders' remarks on the signal.
std::string exportRowJson(const ExportRow& r) {
  const StoredEmission& e = r.emission;
  double baud = 0;
  std::vector<JsonField> f;
  if (e.features.find("\"modulation\":\"FSK\"") != std::string::npos && parseJsonObject(e.features, f, nullptr)) baud = std::atof(jsonField(f, "symbol_rate").c_str());
  const Received got = receivedOf(r.decodes);
  return "{\"session\":" + std::to_string(e.session) + ",\"id\":" + std::to_string(e.id) + ",\"rx\":" + std::to_string(e.rx) + ",\"start\":" + num(e.startUtc, 3) +
         ",\"end\":" + num(e.endUtc, 3) + ",\"centre\":" + num(e.centreHz, 1) + (e.id ? ",\"lo\":" + num(e.loHz, 1) + ",\"hi\":" + num(e.hiHz, 1) + ",\"snr\":" + num(e.meanSnrDb, 1) : std::string()) +
         ",\"label\":" + jsonQuote(e.label) + ",\"modulation\":" + jsonQuote(emissionDesignator(e.label, r.decodes.empty() ? "" : r.decodes.front().text, baud)) +
         ",\"received\":" + jsonQuote(got.text) + ",\"detail\":" + jsonQuote(got.detail) + (e.features.empty() ? std::string() : ",\"features\":" + e.features) + "}";
}

}  // namespace

// What the filters select of the log, the latest first. With `place` (empty at
// first) a part of it, of up to `limit` emissions: where the next one begins
// is in the header X-Next-Place, empty after the last. Without it all of it,
// up to `limit` emissions; X-Total-Count says how many rows there are. It is
// read in parts either way: the receivers write to the log meanwhile.
HttpResponse ClassifierApp::apiExport(const HttpRequest& r, ExportAs as) {
  Query q = queryOf(r);
  HttpResponse out;
  const auto given = r.query.find("place");
  const bool part = given != r.query.end();
  int64_t total = 0;
  if (!part) {
    std::lock_guard<std::mutex> l(storeMu_);
    total = store_.exportCount(q);
    if (r.query.count("count")) return json("{\"count\":" + std::to_string(total) + "}");
  }
  constexpr int kPart = 2000;
  int left = static_cast<int>(std::clamp(param(r, "limit", part ? kPart : 100000), 1.0, 100000.0));
  std::string place = part ? given->second : std::string(), rows;
  bool first = place.empty();
  do {
    q.limit = std::min(left, kPart);
    std::vector<ExportRow> got;
    {
      std::lock_guard<std::mutex> l(storeMu_);
      got = store_.exportRows(q, place);
    }
    left -= q.limit;
    if (as == ExportAs::Csv) {
      // (Marked as UTF-8, or Excel garbles what is not English: Cyrillic
      // Morse, the user's markers.)
      rows += (first ? "\xEF\xBB\xBF" : "") + Store::csvOf(got, first);
    } else if (as == ExportAs::Json) {
      const std::string a = got.empty() ? std::string() : Store::jsonOf(got);  // "[ ... ]"
      if (!a.empty()) rows += (rows.empty() ? "" : ",") + a.substr(1, a.rfind(']') - 1);
    } else {
      for (const ExportRow& x : got) rows += (rows.empty() ? "" : ",\n") + exportRowJson(x);
    }
    first = false;
  } while (!part && left > 0 && !place.empty());
  if (as == ExportAs::Rows) {
    out = json("[" + rows + "]");
  } else {
    out.body = as == ExportAs::Csv ? std::move(rows) : "[" + rows + "]";
    out.contentType = as == ExportAs::Csv ? "text/csv; charset=utf-8" : "application/json";
    out.extraHeaders = std::string("Content-Disposition: attachment; filename=\"hf_classifier.") + (as == ExportAs::Csv ? "csv" : "json") + "\"\r\n";
  }
  out.extraHeaders += part ? "X-Next-Place: " + place + "\r\n" : "X-Total-Count: " + std::to_string(total) + "\r\n";
  return out;
}

}  // namespace hfc
