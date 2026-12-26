// Wide signals, about 8 kHz and more: over-the-horizon radars, DRM
// broadcasts, wideband data modems. The detector alone cannot see one of
// them as one emission: it takes the noise from every 8 kHz of the band, and
// what fills those is its own noise there. Only the peaks that stood out of
// the signal's own average were found, as emissions of a second or less (on
// a user's evening of 2026-12-11 one modem, 21 kHz wide, came out as 850 of
// them in half an hour, and the radars of that evening as some 3000).
//
// What gives these signals away is that they repeat themselves, over their
// whole width at once:
//
//   a radar sends the same sweep or pulse again, 10 to 100 times a second;
//   DRM ends every symbol as it began (its guard interval);
//   a wideband modem sends known symbols in every frame (every 40 ms).
//
//   block spectra (the Channelizer's) -> each one's cross-spectrum with the
//        blocks 1, 2, ... hops before it, averaged over `windowSeconds`.
//        Its inverse transform over the bins of a 2 kHz sub-band is that
//        sub-band's correlation with itself 8 to 122 ms before: about 0 for
//        noise, speech and Morse, signal / (signal + noise) at a radar's
//        period. With 2 s of 2 kHz the noise is 0.02, so that a signal is
//        seen at levels far below the noise, where no spectrum shows it
//     -> bands: neighbouring sub-bands that repeat after the same time, at
//        least `minWidthHz` from the first one's centre to the last one's (a
//        serial modem's 2.7 kHz are never that wide)
//     -> the band's samples in slices of 2 kHz: which part of the period
//        repeats, and how the power runs over the period, in each slice. A
//        sweep reaches every slice a little later than the one before; the
//        known symbols of one modem, or DRM's guard intervals, are there in
//        every slice at the same moment; several modems side by side (with
//        one frame length) each at a moment of its own
//
// and, for the strong ones whose pulses change phase each time (a radar) or
// that repeat too little of themselves (wideband modems at high rates):
//
//   cells of 125 Hz over 2 s -> blocks at least `minFlatHz` wide, 3 dB and
//        more above the level either side of them, flat (no carrier, no
//        voices), steady in time (not keyed, not speech), ended sharply.
//
// And, the same way, serial modems (STANAG 4285, MIL-STD-188-110 and others),
// 1 to 3.6 kHz wide, whose frames are known: 66.67, 93.33, 106.67, 119.58 and
// 120 ms. With no bin of the band counted more than the usual one, such a modem
// repeats after its frame several times as strongly as after any other time,
// idle or sending, and also where only a few of its lines stand out of the
// noise (which were followed as so many stations, and read as Morse).
//
// Measured on 183 recordings of whole bands (2026-11-16 to 2026-12-14), see
// docs/RESEARCH.md, section 3.8.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "hfc/dsp.hpp"

namespace hfc {

struct WideSignal {
  enum class Kind {
    Unknown,  // a flat, steady block of energy
    Radar,    // the same sweep or pulse again and again
    Drm,      // OFDM with DRM's guard interval
    Data,     // part of every frame is the same: a wideband modem
    Modem,    // ... a serial modem of up to 3.6 kHz with a known frame (no label: its decoder names it)
    Voice,    // a voice (the VoiceFinder's), by its dial
    Telegraph,  // two tones keyed in turn (F1B; the TelegraphMeter's)
    Ale,      // a 2G ALE call, by its eight tones and their dial (the AleFinder's)
  };
  uint64_t id = 0;          // the finder's own numbering
  Kind kind = Kind::Unknown;
  double loHz = 0, hiHz = 0;  // RF, to about half a kilohertz (a strong one's skirts included)
  double periodMs = 0;      // repeats itself this often (DRM: its symbol); 0: not measured
  double sweepMsPerKhz = 0;  // a radar: how fast it sweeps, negative downwards
  char drmMode = 0;         // 'A' to 'D'
  double sinceUtc = 0;      // on the air since about then
  // A voice's (VoiceStation): the dial (its carrier, suppressed or not), the
  // sideband ('U', 'L', or 'B' for both: AM), the designator ("J3E", "R3E",
  // "H3E", "A3E"), the carrier's level against its peaks (dB, -99 none),
  // the pitch, and when it last spoke.
  double dialHz = 0;
  char side = 0;
  const char* designator = "";
  double carrierDb = -99, pitchHz = 0, heardUtc = 0;
  // A telegraph's: the rate and the shift.
  double baud = 0, shiftHz = 0;

  // A radar, a broadcast or a block too wide for the detector to see by
  // itself (and for any decoder's session).
  bool broad() const { return id != 0 && !channel(); }
  // One channel's signal, whose band is known: the detector sees it, in
  // pieces; they are one.
  bool channel() const { return kind == Kind::Modem || kind == Kind::Voice || kind == Kind::Telegraph || kind == Kind::Ale; }
  // The label of its emission: "Radar", "DRM", "Wideband data" or "".
  const char* label() const;
  // One line for the log and the window, for a signal `widthHz` wide (its
  // emission's measured width).
  std::string text(double widthHz) const;
};

class WideSignalFinder {
 public:
  struct Config {
    double windowSeconds = 2.0;  // correlations and levels are averaged over this, and looked at four times in it
    double minWidthHz = 7000.0;  // a repeating band, between its outermost sub-bands' centres
    double minFlatHz = 9000.0;   // a flat block
    double holdSeconds = 1.5;    // a signal not seen for this long is gone
    double modemHoldSeconds = 4.0;  // ... a serial modem (fading)
    // Bins worked on at a time: a wider band is gone through in parts, each
    // for windowSeconds (so the cost stays bounded at any sample rate).
    std::size_t maxBins = 170000;
  };

  // `fftSize` and the blocks (half overlapped) are the Channelizer's.
  WideSignalFinder(double sampleRate, std::size_t fftSize);
  WideSignalFinder(double sampleRate, std::size_t fftSize, const Config& config);
  ~WideSignalFinder();
  WideSignalFinder(const WideSignalFinder&) = delete;
  WideSignalFinder& operator=(const WideSignalFinder&) = delete;

  // RF centre of the band; a change forgets every signal.
  void setCentre(double hz);

  // One block's spectrum as the Channelizer has it (no window, FFT order),
  // its number, and the time of its middle. True when the signals were
  // looked at again: signals() may have changed.
  bool addBlock(const cfloat* spectrum, uint64_t block, double utc);

  // The wide signals on the air now.
  const std::vector<WideSignal>& signals() const;

  // What was measured on a band before it was taken for a signal, or not:
  // for tools and tests.
  struct Measured {
    double utc = 0, loHz = 0, hiHz = 0;
    double lagMs = 0, strength = 0, multiples = 0;  // the repetition (lagMs 0: a flat block)
    double levelDb = 0, spreadDb = 0, steadyDb = 0, cellDb = 0, edgeDb = 0, unevenDb = 0;  // a flat block
    double foldMs = 0;      // the slices were folded over this
    double widthKhz = 0;    // of the slices used
    double slope = 0;       // ms per kHz along which they agree best
    double gain = 1;        // ... against all of them at once
    double together = 0;    // 0..1: how much of what repeats agrees along it
    double split = 0;       // -1..1: the lower and the upper slices alike, at the worst place to split them
    double agree = 0;       // 0..1: the same moment in the usual slice as in each
    double contrast = 0;    // the power's peak over the period, over its median
    double share = 0;       // of the period that repeats
    double snr = 0;         // of what repeats, above chance
    int parts = 1;          // the period holds this many pulses alike
    char drmMode = 0;
    WideSignal::Kind kind = WideSignal::Kind::Unknown;
    bool accepted = false;
  };
  void setMeasuredCallback(std::function<void(const Measured&)> fn);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hfc
