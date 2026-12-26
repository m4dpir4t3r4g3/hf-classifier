// Finds emissions in the wideband spectrum and follows them over time.
//
//   hop spectra (Channelizer) -> average over ~0.13 s -> frame (dB)
//     -> noise floor per segment of ~8 kHz: P30 + (P30 - P10) of the bins,
//        interpolated, smoothed over time (falls fast, rises slowly; a rise
//        across most of the band, e.g. a gain change, is taken at once)
//     -> occupied bins: more than `thresholdDb` above the floor (CFAR)
//     -> segments: runs of occupied bins, gaps up to ~60 Hz bridged; and
//        wide regions (>= 600 Hz) whose running median over ~180 Hz stands
//        3 dB above the floor, made one segment each: a modem a few dB
//        above the noise, most of whose bins miss the threshold and whose
//        fragments would otherwise come and go as separate emissions (a
//        median, unlike a mean, stays low between separate narrow signals;
//        not inside setNoGroupRanges(), nor where a segment peaks 15 dB above
//        the floor: a strong signal's segments are right, and the keying
//        sidebands of a strong wide-shift FSK signal would otherwise join
//        one tone and not the other)
//     -> slow layer, for weak wide emissions that the frames see only in
//        pieces (a serial modem 4-8 dB above the noise, fading: STANAG 4285
//        came out as 5 to 46 emissions): the frames averaged over ~1 s, its
//        own floor (as above), and in it the same wide regions, gaps up to
//        `slowBridgeHz` bridged (the notches of multipath move across a
//        modem). One is accepted when, for `acceptSeconds` in a row:
//        - its power is steady from frame to frame: over `steadySeconds`,
//          the median change from one frame to the next within `steadyDb`,
//          and no frame below a quarter of their median (speech changes by
//          about 4 dB a frame and pauses, keying and a crowd of Morse
//          stations come and go; a fading modem changes by 0.4-0.6 dB);
//        - its edges stand `edgeDb` above the 150-450 Hz just outside it (a
//          hump of noise has none);
//        - no line stands `slowLineDb` above its level (a carrier, a Morse
//          station, the tones of FSK: the frames have those right).
//        From then on it is one segment in every frame while the slow layer
//        shows it (a line that comes up in it later is taken in: a carrier
//        inside a modem), taking in the segments mostly inside it; regions
//        that one run now covers are one. Not inside setNoGroupRanges().
//        Measured on the user's recordings (2026-11-30): on the busy voice
//        and contest Morse recordings nothing was accepted; elsewhere mostly
//        serial modems 2.4-2.7 kHz wide (STANAG 4285: from 17 pieces each to
//        6 on average), and steady wide signals (FSK, LF stations, plateaus);
//        every decode stayed the same
//     -> AM stations, in the slow layer too: a broadcaster's two sidebands
//        are two bands of speech or music either side of its carrier, and
//        were followed as two voice emissions (each looks like SSB) and the
//        carrier as a third. A line `amCarrierDb` above the floor and
//        `amLineDb` above the 150-600 Hz either side of it, with a band
//        `wideThresholdDb` above the floor on BOTH sides (the lower of the
//        two mirrored levels, so a station on one side alone does not
//        count) at least `amMinSideHz` wide, the two sides within
//        `amSideDiffDb` of each other, whose power rises and falls together
//        (correlation of the two sides' levels over `steadySeconds`, and of
//        each of three mirrored pieces, at least `amCorrelation`: two
//        unrelated stations either side of a carrier do not) and much more
//        than with the bands just outside it (the whole band fading, static
//        crashes, a crowd of Morse stations: not one station), for
//        `acceptSeconds` in a row, is accepted; then it is one segment, the
//        carrier and both sidebands (up to `amMaxSideHz` each side, and
//        halfway to the next station's carrier), while its carrier is seen
//        (music held on one note leaves nothing to correlate). Segments
//        mostly inside it are taken in, others cut back to outside it. Its
//        emission has `carrierHz`
//     -> wide signals (setWideSignals: the WideSignalFinder's radars, DRM
//        broadcasts and wideband modems), which fill so much of the band that
//        they are their own noise floor: the floor under one is taken from
//        either side of it, and it is one segment, from edge to edge of what
//        it has above that floor, in every frame that has it. Anything else
//        inside it has to stand out of it: the floor for that is the wide
//        signal's own level there, and 3 dB more than elsewhere. Emissions
//        that began as pieces of it, before it was found, end as part of it
//     -> serial modems (setWideSignals too: those the finder knows by their
//        frames), voices (the VoiceFinder's, by their dial) and telegraphs
//        (two tones keyed in turn, recognised in the audio), one segment each, taking in what is inside them: also when
//        only some of their lines stand out (idle ones were followed as one
//        emission per line, and those read as Morse). A line far above the
//        modem's own level stays apart: a station on top of it
//     -> keyed lines in modems: a Morse station on top of a serial modem (or
//        of a weak wide region the slow layer accepted). Each frame's bins
//        there are compared with the modem's own level 45-350 Hz beside them
//        (the higher of the two sides' medians, so the modem's edge is no
//        line). A bin whose upper quartile over the last `lineSeconds` stands
//        `lineDb` out of it, and that goes on and off as Morse does (a
//        steady carrier, an idle modem's own lines and the tones of an FSK
//        signal do not: findLines), is one segment and an emission of its
//        own (Emission::overlaid), which never merges with the modem's. (Measured on the user's recordings
//        of 6494.5 kHz: Morse stands 13-38 dB out of a STANAG 4285 in the
//        upper quartile of 6 s, the modem alone at most 8 dB.)
//     -> tracker: segments matched to emissions by frequency overlap;
//        emissions that overlap, or that start together (within
//        `groupOnsetSeconds`) less than `groupGapHz` apart, are one
//        emission (the tones of an FSK or MFSK signal, the carriers of a
//        multi-carrier modem), except inside setNoGroupRanges() (e.g. the
//        FT8 sub-bands, where unrelated signals start together every slot)
//
// An emission is reported once it has been seen in `confirmFrames` frames
// (bursts and keying are bridged for `holdSeconds`), and ends when it has
// not been seen for that long. Measured per emission: start and end time,
// detected band (edges of the bins above the threshold, smoothed over
// frames), occupied bandwidth (the band holding 99 % of the power above the
// floor; narrower than the detected band for strong signals, whose window
// skirts and key clicks rise above the threshold), peak and mean SNR, duty
// cycle (frames seen / frames alive), drift (slope of its centre frequency).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>
#include <vector>

#include "hfc/wide_signal.hpp"

namespace hfc {

struct Segment {
  std::size_t lo = 0, hi = 0;  // bins, inclusive, in the frame's ascending order
  float peakDb = 0;            // above the noise floor
  float snrDb = 0;             // total power above the floor, relative to the floor in the segment's band
  double centreBin = 0;        // power-weighted
  bool region = false;         // a wide region's (weak, or the slow layer's): never a burst
  double carrierBin = -1;      // an AM station's: its carrier (else -1)
  uint64_t wide = 0;           // a wide signal's: the finder's number of it (else 0)
  uint64_t line = 0;           // a keyed line's on top of a modem: its number (else 0)
};

struct Emission {
  uint64_t id = 0;
  double startUtc = 0, endUtc = 0;   // endUtc: last time seen, or read (Detector::heard)
  double seenUtc = 0;                // last time seen
  double loHz = 0, hiHz = 0;         // RF, edges of the detected band (smoothed)
  double occLoHz = 0, occHiHz = 0;   // RF, edges of the 99 % power band (smoothed)
  double centreHz = 0;               // RF, power-weighted, smoothed
  double bandwidthHz() const { return hiHz - loHz; }
  double occupiedHz() const { return occHiHz - occLoHz; }
  float peakSnrDb = 0, meanSnrDb = 0;
  double duty = 0;                   // 0..1
  double driftHzPerSecond = 0;
  double carrierHz = 0;              // RF: an AM station's carrier (both sidebands are in the band), 0 none
  WideSignal wide;                   // a wide signal (its id 0: not one): what the finder measured
  bool overlaid = false;             // a keyed line (Morse) on top of a modem that goes on under it
  uint32_t framesSeen = 0;
  bool confirmed = false, ended = false;
  // Ended because it turned out to be part of this emission (a weak
  // modem's piece, reported before the slow layer saw the whole modem; a
  // tone of an FSK signal; a sideband of an AM station); 0: not so.
  uint64_t mergedInto = 0;
};

class Detector {
 public:
  struct Config {
    double frameSeconds = 0.128;   // spectra averaged into one frame
    double thresholdDb = 7.0;      // above the noise floor
    double segmentHz = 8000.0;     // noise floor segments
    double bridgeHz = 60.0;        // gaps bridged inside a segment
    double edgeGuard = 0.04;       // fraction of the band ignored at each edge (anti-alias roll-off)
    int confirmFrames = 3;
    double holdSeconds = 3.0;
    // A keyed narrow emission (Morse: at most keyedMaxHz occupied, keyed
    // on and off, seen for keyedMinSeconds) is held through pauses of up to
    // keyedHoldSeconds: an operator listening for a reply is the same
    // station, and its decoder keeps its tone and speed (0: off).
    double keyedHoldSeconds = 15.0;
    double keyedMaxHz = 200.0;
    double keyedMaxDuty = 0.95;
    double keyedMinSeconds = 3.0;
    // A burst over an emission on the air for burstAfterSeconds (a 3G ALE
    // burst over a Morse station): a segment at least burstMinHz wide and
    // burstRatio times the emission's 99 % band is an emission of its own, kept
    // apart while seen for less than burstSeconds (for good if it ends
    // sooner); one that lasts longer is merged as before (a wide signal first
    // seen narrow), while what it covers is still held (burstSeconds below
    // holdSeconds). Only the threshold's segments can be bursts, not the
    // weak wide regions or the slow layer's (a weak modem's pieces) (0: off).
    double burstMinHz = 400.0;
    double burstRatio = 2.5;
    double burstAfterSeconds = 1.0;
    double burstSeconds = 2.0;
    double minBandwidthHz = 0.0;   // narrower segments are ignored (0: 2 bins)
    double groupOnsetSeconds = 0.4; // emissions starting this close together...
    double groupGapHz = 1100.0;     // ...and at most this far apart are one
    double groupMaxSnrDiffDb = 10.0; // ...if their SNRs are this close
    double wideSmoothHz = 180.0;    // running median for wide emissions...
    double wideThresholdDb = 3.0;   // ...this far above the floor...
    double wideMinHz = 600.0;       // ...over at least this (0: off)...
    double wideMaxPeakDb = 15.0;    // ...where no segment peaks higher (weak)
    double slowSeconds = 1.0;       // slow layer: frames averaged over about this (0: off)
    double steadyDb = 1.0;          // a region's power changing from frame to frame by at most this (median)...
    double steadySeconds = 3.0;     // ...over this long...
    double acceptSeconds = 2.5;     // ...and its edges sharp, this long in a row
    double edgeDb = 3.0;            // its level above the 150-450 Hz outside it, each side
    double slowLineDb = 10.0;       // ...and no line this far above its level inside
    double slowBridgeHz = 300.0;    // gaps bridged in the slow layer's regions (multipath notches)
    // AM stations (in the slow layer; amMinSideHz 0: off).
    double amCarrierDb = 15.0;      // the carrier above the floor...
    double amLineDb = 8.0;          // ...and above the 150-600 Hz either side of it
    double amMinSideHz = 2000.0;    // each sideband at least this wide (broadcasters: about 4.5 kHz)...
    double amMaxSideHz = 4800.0;    // ...and taken as at most this
    double amSideDiffDb = 10.0;     // the two sidebands' levels this close
    double amCorrelation = 0.6;     // their levels over time this alike
    // Wide signals (setWideSignals).
    double wideMarginDb = 3.0;      // what stands out of one: this much further than out of the noise
    double wideHoldSeconds = 60.0;  // a radar is kept through pauses of up to this (many work a few seconds a minute)
    double modemLineDb = 20.0;      // a line this far above a serial modem's usual level (in 125 Hz) is a station's (an idle modem's own: up to 18)
    // Keyed lines on top of a modem (lineDb 0: off).
    double lineDb = 9.0;            // the upper quartile of its level over the modem's beside it...
    double lineSeconds = 6.0;       // ...over the last this long (half of it for one 5 dB stronger)
  };
  // Frame callback for displays: power in dB per bin (ascending), the
  // noise floor in dB, and the frame's UTC time.
  using FrameFn = std::function<void(const std::vector<float>& db, const std::vector<float>& floorDb, double utc)>;
  using EmissionFn = std::function<void(const Emission&)>;

  Detector(double sampleRate, std::size_t bins, double hopSeconds);
  Detector(double sampleRate, std::size_t bins, double hopSeconds, const Config& cfg);

  // Centre frequency of the receiver (RF Hz); a change ends every emission.
  void setCentre(double hz, double utc);
  // The wide signals on the air now (WideSignalFinder::signals()), each time
  // they change. Each is followed as one emission (Emission::wide).
  void setWideSignals(const std::vector<WideSignal>& signals);
  double centre() const { return centre_; }

  // One hop's power spectrum (Channelizer::SpectrumFn) taken at `utc`.
  void addSpectrum(const float* power, std::size_t n, double utc);

  void setFrameCallback(FrameFn fn) { frameFn_ = std::move(fn); }
  // Called when an emission is confirmed, about once a second while it
  // lasts (updated measurements), and when it ends.
  void setEmissionCallbacks(EmissionFn started, EmissionFn updated, EmissionFn ended);

  // RF ranges where emissions are never grouped by onset.
  void setNoGroupRanges(std::vector<std::pair<double, double>> ranges) { noGroup_ = std::move(ranges); }
  // Ends every open emission (end of input, retune).
  void endAll(double utc);
  // Emission `id` was still being read at `utc`, though it may not be seen: it
  // goes on.
  void heard(uint64_t id, double utc);
  // Where carriers have hum about them now (RF ranges): its lines, 100 Hz
  // apart, are like a voice's harmonics.
  std::vector<std::pair<double, double>> hums() const;
  const std::vector<Emission>& active() const { return active_; }
  double binHz() const { return rate_ / static_cast<double>(bins_); }
  double binToHz(double bin) const;  // RF
  uint64_t frames() const { return frames_; }
  // Ids are given in order from this one (default 1): a new detector can
  // carry on the numbering of the one it replaces.
  void setNextId(uint64_t id) { nextId_ = id; }
  uint64_t nextId() const { return nextId_; }

 private:
  struct Track {
    Emission e;
    double lastSeen = 0, lastReport = 0;
    double heard = 0;              // its decoder was still reading it (heard())
    double callUtc = 0;            // an ALE call's: when the finder last had it
    uint32_t framesAlive = 0, aliveWhenSeen = 0;
    double snrSum = 0;
    std::map<long, double> power;  // bin -> power above the floor, summed over frames
    bool region = false;           // has had a region's segment (not a burst)
    uint64_t line = 0;             // the keyed line it follows (else 0)
    uint64_t pieceOf = 0;          // began with this wide signal, before that was found: a piece of it, or a station in it
    // Drift regression on (time since start, centre - f0).
    double f0 = 0;
    double st = 0, sf = 0, stt = 0, stf = 0, n = 0;
  };
  struct SlowRegion {
    std::size_t lo = 0, hi = 0;  // bins
    int passes = 0;              // evaluations in a row it was steady with sharp edges
    int absent = 0;              // evaluations in a row it was not found (an accepted one is kept a while)
    bool accepted = false;
  };
  struct AmStation {
    double carrier = 0;          // bin
    std::size_t side = 0;        // bins, each side of the carrier (when it last passed)
    std::size_t extent = 0;      // bins followed now: `side`, or less after a lasting neighbour
    int capped = 0;              // evaluations in a row a neighbour's half was within `side`
    int passes = 0;              // evaluations in a row it passed every test
    int absent = 0;              // evaluations in a row its carrier was not found
    bool accepted = false;
  };
  void runFrame(double utc);
  bool segmentFloor(const std::vector<float>& db, std::vector<float>& out) const;
  void noiseFloor();
  std::vector<std::pair<std::size_t, std::size_t>> medianRuns(const std::vector<float>& db,
                                                              const std::vector<float>& floor, float thr,
                                                              double bridgeHz) const;
  void findSegments();
  void findWideSegments();
  void updateSlow();
  void findSlowRegions();
  void addSlowSegments();
  void findAmStations();
  void addAmSegments();
  struct WideBand {
    WideSignal s;
    std::size_t lo = 0, hi = 0;  // bins, as the finder has it: a strong one's skirts included
    // In this frame: its body, as far as it has a tenth of its usual power.
    std::size_t bodyLo = 0, bodyHi = 0;
    double usual = -1;           // its power over the floor's, of late (-1: not seen yet)
    double now = 0;              // ... in this frame
    bool present = false;        // it is on the air
    double presentSince = 0;     // ... without a break since then
    bool quiet = false;          // ... with nothing heard in this frame (between a voice's words)
    double powerUtc = -1e300;    // its last frame with something
    bool channel() const { return s.channel(); }
    bool voice() const { return s.kind == WideSignal::Kind::Voice; }
    bool telegraph() const { return s.kind == WideSignal::Kind::Telegraph; }
    // What began after this may be a part of it, found before it was. (A
    // modem's start is known, unless it was there for as long as the finder
    // can look back: an ALE call before it on its channel is not a part.)
    double partsFrom() const {
      if (!channel()) return s.sinceUtc - 3.0;
      if (s.kind == WideSignal::Kind::Ale) return s.sinceUtc - 5.0;  // (its tones were seen one by one)
      if (!voice() && s.kind != WideSignal::Kind::Modem) return -1e300;
      return presentSince - s.sinceUtc >= 2.95 ? -1e300 : s.sinceUtc - 0.7;  // (it looks back 3 s)
    }
  };
  void measureWide(double utc);
  // Raises `floor` inside the wide signals to the level each has there in
  // `db`, plus `margin`.
  void raiseInWide(const std::vector<float>& db, std::vector<float>& floor, float margin) const;
  // Keyed lines on top of modems.
  struct LineRow {               // one band in one frame: each bin over the band's level beside it, dB
    std::size_t lo = 0;
    std::vector<float> over;
    std::size_t inLo = 0, inHi = 0;  // the band itself: the bins measured reach beyond it
  };
  struct KeyedLine {
    uint64_t id = 0;
    long bin = 0;
    float strong = 0;            // the upper quartile of its level, when found
    double sinceUtc = 0;         // its first mark seen
    double lastUtc = 0;          // its last
    std::vector<char> marks;     // the last frames: over its threshold?
    int strikes = 0;             // evaluations in a row it looked like a modem's own
  };
  void findLines(double utc);
  void addLineSegments(double utc);
  void addWideSegments();
  void addModemSegments();
  int wideTrack(uint64_t id);
  int lineTrack(const Segment& g) const;
  Segment makeSegment(std::size_t lo, std::size_t hi) const;
  Segment makeSegment(std::size_t lo, std::size_t hi, const std::vector<float>& floor) const;
  bool inNoGroup(double loHz, double hiHz) const;
  void track(double utc);
  void addPower(Track& tr, const Segment& g) const;
  void updateOccupied(Track& tr) const;

  Config cfg_;
  double rate_;
  std::size_t bins_;
  int hopsPerFrame_;
  double centre_ = 0;
  std::vector<double> acc_;
  int accHops_ = 0;
  std::vector<float> lin_, db_, floor_, floorSmooth_;
  // What a signal has to stand out of: the floor, inside a wide signal that
  // signal's own level (level_), and with wideMarginDb (need_).
  std::vector<float> level_, need_;
  // Carriers with hum: lines at multiples of 50 Hz either side of a strong
  // one, those at 100 Hz above all (a transmitter's, or a receiver's, supply).
  // Each line was an emission of its own, coming and going with the fading:
  // 40 and more of them an hour about one carrier on a user's receiver. Found
  // by their places, on both sides; their bins then start no emission.
  struct Hum {
    static constexpr int kReach = 16;  // steps of 50 Hz
    double bin = 0;                    // the carrier's
    float on[2 * kReach + 1] = {};     // how often a line has been there, of late
    uint64_t seen = 0;                 // the last frame with the carrier
    bool active = false;
  };
  std::vector<Hum> hums_;
  std::vector<char> humBins_;
  void findHum();
  std::vector<WideBand> wide_;
  bool floorInit_ = false;
  // Slow layer.
  std::vector<double> slow_;
  bool slowInit_ = false;
  std::vector<float> slowDb_, slowFloor_;
  std::vector<std::vector<float>> blocks_;  // ring of the last frames: power per few bins
  std::size_t blocksNext_ = 0, blocksCount_ = 0;
  std::vector<SlowRegion> slowRegions_;
  bool slowFloorOk_ = false;
  std::vector<AmStation> amStations_;
  std::vector<std::vector<LineRow>> lineRows_;  // ring of the last frames
  std::vector<double> lineUtc_;
  std::size_t lineNext_ = 0, lineCount_ = 0;
  std::vector<KeyedLine> lines_;
  struct LineTry {
    long bin;
    int passes;
    uint64_t frame;  // of the last
  };
  std::vector<std::pair<long, double>> notLines_;  // bins of a modem's own lines, and until when no line is taken there
  std::vector<LineTry> lineTries_;  // weak ones that passed the tests, not yet often enough
  uint64_t nextLine_ = 1;
  std::vector<float> lineLevel_;                // level_, and at the lines the modem's beside them
  std::vector<Segment> segments_;
  std::vector<Track> tracks_;
  std::vector<Emission> active_;
  std::vector<std::pair<double, double>> noGroup_;
  int skipHops_ = 0;  // hops ignored after a retune (the FFT still holds old samples)
  uint64_t nextId_ = 1, frames_ = 0;
  FrameFn frameFn_;
  EmissionFn started_, updated_, ended_;
};

}  // namespace hfc
