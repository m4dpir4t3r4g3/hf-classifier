#include "hfc/pipeline.hpp"

#include <chrono>

#include <algorithm>
#include <cmath>

namespace hfc {

const std::vector<Emission> Pipeline::kNone;

Pipeline::Pipeline() : Pipeline(Config()) {}
Pipeline::Pipeline(const Config& config) : cfg_(config) {}

Pipeline::~Pipeline() {
  // The host removes its channels from the channelizer: destroy it first.
  host_.reset();
}

void Pipeline::setDecoderPolicy(const DecoderHost::Config& p) {
  cfg_.decoders.maxSessions = p.maxSessions;
  cfg_.decoders.measureUnknown = p.measureUnknown;
  cfg_.decoders.giveUpSeconds = p.giveUpSeconds;
  cfg_.decoders.minSnrDb = p.minSnrDb;
  cfg_.decoders.disabled = p.disabled;
  // (Kept for the host made at the next change of sample rate too: the
  // user's windows and locks were lost then.)
  cfg_.decoders.rules = p.rules;
  cfg_.decoders.locks = p.locks;
  tellVoiceFinder();
  if (host_) {
    host_->setPolicy(p);
    planNoGroup();
  }
}

void Pipeline::ignore(uint64_t id) {
  if (host_) host_->ignore(id);
}

DecoderHost::Usage Pipeline::usage(double* iqSeconds) const {
  DecoderHost::Usage u;
  if (host_) u = host_->usage();
  u.seconds["spectrum and detector"] += std::max(0.0, processSeconds_ - u.inside);
  if (iqSeconds) *iqSeconds = iqSeconds_;
  return u;
}

void Pipeline::setFrequencies(std::shared_ptr<const FrequencyList> list) {
  cfg_.decoders.frequencies = list;
  if (host_) host_->setFrequencies(std::move(list));
}

bool Pipeline::configure(double sampleRate, double centreHz, double utc) {
  if (!(sampleRate >= 12000.0 && sampleRate <= 100e6)) {
    // Not a rate this can process: everything ends, input is ignored until
    // the next configure().
    if (det_) {
      det_->endAll(utc);
      nextId_ = det_->nextId();
    }
    endTaps();
    if (host_) host_->flush();
    host_.reset();
    det_.reset();
    ch_.reset();
    rate_ = 0;
    return false;
  }
  if (sampleRate != rate_ || !ch_) {
    if (det_) det_->endAll(utc);
    endTaps();
    if (host_) host_->flush();
    host_.reset();
    rate_ = sampleRate;
    centre_ = centreHz;
    anchors_.clear();
    build();
    return true;
  }
  if (centreHz != centre_) {
    centre_ = centreHz;
    det_->setCentre(centreHz, utc);  // ends every emission
    if (wide_) wide_->setCentre(centreHz);
    if (voice_) voice_->setCentre(centreHz);
    if (ale_) ale_->forget();
    endTaps();
    host_->setCentre(centreHz);
    planNoGroup();
  }
  return true;
}

void Pipeline::build() {
  const uint64_t nextId = std::max(nextId_, det_ ? det_->nextId() : uint64_t(1));
  host_.reset();
  ch_ = std::make_unique<Channelizer>(rate_);
  // An automatic recording (a channel of 12 kS/s) holds 10 kHz. The rest of
  // its band is empty: 50 dB under the noise, and no measure of it.
  Detector::Config detector = cfg_.detector;
  if (rate_ <= Channelizer::kChannelRate) detector.edgeGuard = std::max(detector.edgeGuard, 0.5 * (1.0 - 10000.0 / rate_));
  det_ = std::make_unique<Detector>(rate_, ch_->fftSize(), static_cast<double>(ch_->hop()) / rate_, detector);
  det_->setNextId(nextId);  // emission ids stay unique across sample rate changes
  nextId_ = nextId;
  host_ = std::make_unique<DecoderHost>(*ch_, cfg_.decoders);
  det_->setCentre(centre_, 0);
  host_->setCentre(centre_);
  wide_.reset();
  if (cfg_.wideSignals) {
    wide_ = std::make_unique<WideSignalFinder>(rate_, ch_->fftSize());
    wide_->setCentre(centre_);
    ch_->setBlockCallback([this](const cfloat* x, std::size_t, uint64_t block, uint64_t centreSample) {
      if (!wide_->addBlock(x, block, utcOf(centreSample))) return;
      tellDetector();
      tellVoiceFinder();
    });
  }
  voice_.reset();
  floorDb_.clear();
  if (cfg_.voices) {
    voice_ = std::make_unique<VoiceFinder>(rate_, ch_->fftSize(), static_cast<double>(ch_->hop()) / rate_);
    voice_->setCentre(centre_);
  }
  ale_.reset();
  aleNews_ = false;
  if (cfg_.ale) ale_ = std::make_unique<AleFinder>();
  planNoGroup();
  host_->setUtcFunction([this](uint64_t s) { return utcOf(s); });
  host_->setDecodeCallback([this](const DecodeEvent& e) {
    // Only emissions still on the air are labelled here (an FT8 decode can
    // come after its emission ended; the Store labels it from the decode).
    // A voice first seen with one sideband may prove to have both (AM), or
    // the other way about; what is known of a telegraph's keying only (F1B)
    // gives way to the decoder that reads it.
    if (e.emissionId && e.first && live_.count(e.emissionId)) {
      auto it = labels_.find(e.emissionId);
      if (it == labels_.end()) {
        labels_[e.emissionId] = e.decoder;
      } else if (((e.decoder == "AM" || e.decoder == "Voice") && (it->second == "Voice" || it->second == "AM")) || it->second == "F1B" ||
                 (e.decoder == "F1B" && (it->second == "CW" || it->second == "TIME"))) {
        it->second = e.decoder;
      }
    }
    if (decodeFn_) decodeFn_(e);
  });
  host_->setFeaturesCallback([this](uint64_t id, const EmissionFeatures& f) {
    if (featuresFn_) featuresFn_(id, f);
  });
  ch_->setSpectrumCallback([this](const float* p, std::size_t n, uint64_t centreSample) {
    const double utc = utcOf(centreSample);
    det_->addSpectrum(p, n, utc);
    if (aleNews_) {
      aleNews_ = false;
      tellDetector();
      tellVoiceFinder();
    }
    if (voice_ && !floorDb_.empty() && voice_->addSpectrum(p, floorDb_, utc)) tellDetector();
  });
  ch_->setChannelCallback([this](int id, const cfloat* s, std::size_t n, uint64_t first) {
    if (!taps_.empty()) {
      auto it = taps_.find(id);
      if (it != taps_.end()) {
        it->second(s, n, utcOf(first));
        return;
      }
    }
    host_->channelSamples(id, s, n, first);
  });
  det_->setEmissionCallbacks(
      [this](const Emission& e) {
        live_.insert(e.id);
        // (Told first: what the host knows of it at once, a voice's dial and
        // what the lists have on its frequency, is about an emission known.)
        if (emissionFn_) emissionFn_(EmissionEvent::Started, e);
        host_->emissionStarted(e);
      },
      [this](const Emission& e) {
        host_->emissionUpdated(e);
        if (emissionFn_) emissionFn_(EmissionEvent::Updated, e);
      },
      [this](const Emission& e) {
        host_->emissionEnded(e);
        if (emissionFn_) emissionFn_(EmissionEvent::Ended, e);
        labels_.erase(e.id);
        live_.erase(e.id);
      });
  det_->setFrameCallback([this](const std::vector<float>& db, const std::vector<float>& floorDb, double utc) {
    // (Once a second: the stations still read in a fade go on.)
    if (utc >= readAt_ + 1.0 || utc < readAt_) {
      readAt_ = utc;
      for (const auto& [id, until] : host_->beingRead()) det_->heard(id, until);
    }
    if (voice_) floorDb_ = floorDb;
    if (ale_ && !db.empty() && ale_->frame(db, floorDb, centre_ - rate_ / 2.0, det_->binHz(), utc)) aleNews_ = true;
    if (fineFn_ && !db.empty()) fineFn_(db, floorDb, centre_ - rate_ / 2.0, det_->binHz(), utc);
    if (!waterfallFn_ || db.empty()) return;
    const std::size_t n = db.size();
    const std::size_t out = std::min(cfg_.waterfallBins, n);
    WaterfallRow row;
    row.utc = utc;
    row.lowHz = centre_ - rate_ / 2.0 - det_->binHz() / 2.0;
    row.highHz = row.lowHz + rate_;
    row.db.assign(out, -300.0f);
    row.floorDb.assign(out, 0.0f);
    std::vector<int> counts(out, 0);
    for (std::size_t i = 0; i < n; ++i) {
      const std::size_t j = i * out / n;
      row.db[j] = std::max(row.db[j], db[i]);
      row.floorDb[j] += floorDb[i];
      ++counts[j];
    }
    for (std::size_t j = 0; j < out; ++j) row.floorDb[j] /= static_cast<float>(std::max(1, counts[j]));
    waterfallFn_(row);
  });
}

// In the FT8/FT4 and WSPR sub-bands every station starts at the slot boundary:
// the detector must not take them for one emission.
void Pipeline::planNoGroup() {
  std::vector<std::pair<double, double>> r;
  for (const auto& b : host_->ftxBands())
    if (b.wspr) r.emplace_back(b.dialHz + 1350.0, b.dialHz + 1650.0);
    else r.emplace_back(b.dialHz - 50.0, b.dialHz + 3050.0);
  det_->setNoGroupRanges(std::move(r));
  tellVoiceFinder();
}

// A window as wide as one voice, with its sideband.
static bool voiceWindow(const DecodeRule& r) {
  const bool am = r.decoder == "Voice AM";
  if (!am && r.decoder != "Voice USB" && r.decoder != "Voice LSB") return false;
  const double width = r.hiHz - r.loHz;
  return width >= 1000.0 && width <= (am ? 12000.0 : 6000.0);
}

// The wide signals, and the voices as signals of their own kind (numbered
// apart from the others).
void Pipeline::tellDetector() {
  constexpr uint64_t kVoices = uint64_t(1) << 40;
  std::vector<WideSignal> all;
  if (wide_) all = wide_->signals();
  if (voice_)
    for (const VoiceStation& v : voice_->stations()) {
      WideSignal s;
      s.id = kVoices + v.id;
      s.kind = WideSignal::Kind::Voice;
      s.loHz = v.loHz;
      s.hiHz = v.hiHz;
      s.sinceUtc = v.sinceUtc;
      s.dialHz = v.dialHz;
      s.side = v.side == VoiceStation::Side::Both ? 'B' : v.side == VoiceStation::Side::Upper ? 'U' : 'L';
      s.designator = v.designator();
      s.carrierDb = v.carrierDb;
      s.pitchHz = v.pitchHz;
      s.heardUtc = v.lastUtc;
      all.push_back(s);
    }
  if (host_)
    for (const WideSignal& s : host_->telegraphs()) all.push_back(s);
  constexpr uint64_t kAle = uint64_t(4) << 40;
  if (ale_ && !ale_->calls().empty()) {
    const auto digital = host_ ? host_->ftxBands() : decltype(host_->ftxBands()){};
    for (const AleCall& c : ale_->calls()) {
      // (Where FT8 stations stand side by side: no.)
      if (std::any_of(digital.begin(), digital.end(), [&](const auto& b) { return b.dialHz < c.dialHz + 2600.0 && b.dialHz + 3000.0 > c.dialHz + 600.0; })) continue;
      WideSignal s;
      s.id = kAle + c.id;
      s.kind = WideSignal::Kind::Ale;
      s.loHz = c.dialHz + 690.0;
      s.hiHz = c.dialHz + 2560.0;
      s.dialHz = c.dialHz;
      s.side = 'U';
      s.sinceUtc = c.sinceUtc;
      s.heardUtc = c.lastUtc;
      all.push_back(s);
    }
  }
  // A window the user made for a voice ("Voice LSB"...), as wide as one: what
  // is in it is one emission, with the dial at the window's edge, whatever the
  // finder takes it for.
  constexpr uint64_t kChosen = uint64_t(3) << 40;
  if (cfg_.decoders.rules)
    for (const DecodeRule& r : *cfg_.decoders.rules) {
      if (!voiceWindow(r)) continue;
      const bool up = r.decoder == "Voice USB", down = r.decoder == "Voice LSB";
      all.erase(std::remove_if(all.begin(), all.end(),
                               [&](const WideSignal& s) {
                                 return s.kind == WideSignal::Kind::Voice && std::min(s.hiHz, r.hiHz) - std::max(s.loHz, r.loHz) > 0.5 * std::min(s.hiHz - s.loHz, r.hiHz - r.loHz);
                               }),
                all.end());
      WideSignal s;
      s.id = kChosen + static_cast<uint64_t>(std::max(0.0, r.loHz));
      s.kind = WideSignal::Kind::Voice;
      s.loHz = r.loHz + (up ? 150.0 : 0.0);
      s.hiHz = r.hiHz - (down ? 150.0 : 0.0);
      s.dialHz = up ? r.loHz : down ? r.hiHz : 0.5 * (r.loHz + r.hiHz);
      s.side = up ? 'U' : down ? 'L' : 'B';
      s.designator = up || down ? "J3E" : "A3E";
      all.push_back(s);
    }
  det_->setWideSignals(all);
}

// No voice in the modems and radars known, in the pictures (radiofax, SSTV)
// being received, where Akula's bursts are, nor in the FT8, FT4 and WSPR
// sub-bands (their many tones fit one now and then).
void Pipeline::tellVoiceFinder() {
  if (!voice_) return;
  std::vector<std::pair<double, double>> taken;
  if (wide_)
    for (const WideSignal& s : wide_->signals()) taken.emplace_back(s.loHz, s.hiHz);
  if (host_) {
    for (const WideSignal& s : host_->telegraphs()) taken.emplace_back(s.loHz, s.hiHz);
    for (const auto& b : host_->ftxBands()) taken.emplace_back(b.dialHz + (b.wspr ? 1350.0 : -50.0), b.dialHz + (b.wspr ? 1650.0 : 3050.0));
  }
  if (ale_)
    for (const AleCall& c : ale_->calls()) taken.emplace_back(c.dialHz + 600.0, c.dialHz + 2650.0);
  // (A carrier's hum: lines 100 Hz apart, a voice with no one speaking.)
  if (det_)
    for (const auto& h : det_->hums()) taken.push_back(h);
  voice_->setTaken(std::move(taken));
  // (The lines of a picture come back as a voice's harmonics do, and so do
  // Akula's bursts; one taken for a voice before its decoder knew it is no
  // voice any more.)
  if (host_) voice_->setNotVoice(host_->notVoice());
  // The sidebands the user set for stretches wider than one voice ("Voice LSB"
  // from 3600 to 3800 kHz): the finder prefers them there.
  std::vector<VoiceFinder::Chosen> chosen;
  if (cfg_.decoders.rules)
    for (const DecodeRule& r : *cfg_.decoders.rules) {
      if (voiceWindow(r)) continue;
      if (r.decoder == "Voice USB") chosen.push_back({r.loHz, r.hiHz, VoiceStation::Side::Upper});
      else if (r.decoder == "Voice LSB") chosen.push_back({r.loHz, r.hiHz, VoiceStation::Side::Lower});
    }
  voice_->setChosen(std::move(chosen));
}

void Pipeline::anchor(double utc) {
  const uint64_t s = ch_->samplesIn();
  // A block that continues the previous one adds nothing.
  if (!anchors_.empty()) {
    const Anchor& a = anchors_.back();
    const double expect = a.utc + static_cast<double>(s - a.sample) / rate_;
    if (std::abs(utc - expect) < 0.5 / rate_ + 1e-9) return;
  }
  anchors_.push_back({s, utc});
  while (anchors_.size() > 2 && anchors_[1].sample + static_cast<uint64_t>(30.0 * rate_) < s) anchors_.pop_front();
}

double Pipeline::utcOf(uint64_t sample) const {
  if (anchors_.empty()) return static_cast<double>(sample) / rate_;
  // The newest anchor at or before the sample (lookups are for recent samples).
  for (auto it = anchors_.rbegin(); it != anchors_.rend(); ++it)
    if (it->sample <= sample) return it->utc + static_cast<double>(sample - it->sample) / rate_;
  const Anchor& a = anchors_.front();
  return a.utc - static_cast<double>(a.sample - sample) / rate_;
}

void Pipeline::process(const int16_t* iq, std::size_t pairs, double utc) {
  if (!ch_) return;
  anchor(utc);
  const auto t0 = std::chrono::steady_clock::now();
  ch_->process(iq, pairs);
  processSeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  iqSeconds_ += static_cast<double>(pairs) / rate_;
}

void Pipeline::process(const cfloat* iq, std::size_t pairs, double utc) {
  if (!ch_) return;
  anchor(utc);
  const auto t0 = std::chrono::steady_clock::now();
  ch_->process(iq, pairs);
  processSeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  iqSeconds_ += static_cast<double>(pairs) / rate_;
}

void Pipeline::poll() {
  if (host_) host_->poll();
}

void Pipeline::flush() {
  if (!ch_) return;
  det_->endAll(utcOf(ch_->samplesIn()));
  endTaps();
  host_->flush();
}

int Pipeline::addTap(double rfHz, double bandwidthHz, double replaySeconds, TapFn fn) {
  if (!ch_ || !fn) return 0;
  const int id = ch_->addChannel(rfHz - centre_, bandwidthHz);
  taps_[id] = std::move(fn);
  if (replaySeconds > 0) ch_->replay(id, replaySeconds);
  return id;
}

bool Pipeline::inDigitalSubBand(double hz) const {
  if (!host_) return false;
  for (const auto& b : host_->ftxBands()) {
    const double lo = b.wspr ? b.dialHz + 1350.0 : b.dialHz - 50.0;
    const double hi = b.wspr ? b.dialHz + 1650.0 : b.dialHz + 3050.0;
    if (hz >= lo && hz <= hi) return true;
  }
  return false;
}

bool Pipeline::knownInterference(double hz, double bwHz, double utc) const {
  return host_ && host_->knownInterference(hz, bwHz, utc);
}

void Pipeline::removeTap(int id) {
  if (taps_.erase(id) && ch_) ch_->removeChannel(id);
}

void Pipeline::endTaps() {
  std::map<int, TapFn> taps;
  taps.swap(taps_);
  for (auto& [id, fn] : taps) {
    if (ch_) ch_->removeChannel(id);
    fn(nullptr, 0, 0);
  }
}

const std::vector<Emission>& Pipeline::active() const { return det_ ? det_->active() : kNone; }

std::string Pipeline::label(uint64_t id) const {
  auto it = labels_.find(id);
  return it == labels_.end() ? std::string() : it->second;
}

}  // namespace hfc
