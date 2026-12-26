// Serial-tone PSK modems recognised by the symbols they send the same way
// every frame: STANAG 4285's 80-symbol synchronisation sequence (every
// 106.67 ms), the same at 1200 Bd for STANAG 4529 (every 213.3 ms), STANAG
// 4539's 31-symbol mini-probes (every 119.6 ms) and MIL-STD-188-110A's probes
// (the known symbols between the data, scrambled by a fixed 160-symbol
// sequence). They are found far below
// the SNR at which a symbol rate or bandwidth can be measured, and they
// tell modems apart that share their rate and band (STANAG 4285, 4539,
// MIL-STD-188-110 at 2400 Bd); nothing of the traffic is decoded.
//
// How: the audio is mixed to baseband at the emission's centre, low-passed
// and filtered to symbols (5 samples a symbol at 12 kHz: every timing
// phase is tried); each symbol times the conjugate of the one before, its
// magnitude dropped (a differential symbol: the carrier's phase and an
// offset of up to about 200 Hz only rotate it, by the same angle every
// symbol). These are summed position by position over the pattern's period
// (folded), and the folded sums correlated with the pattern's differential
// symbols at every alignment. The score |X|^2 / N (N the differential
// symbols summed) is about exponential(1) where the pattern is absent,
// growing with N where it is there. Another modem's structure (its own
// probes, a frame) can correlate a little at many alignments, and that
// grows with N too; so a pattern counts as found only where its best
// alignment also stands far above the median one, at the same alignment in
// two checks a second apart, and the folded symbols there fit the pattern
// itself (coherence: symbols the same every frame but another sequence fit
// any pattern a little, and at the best of many alignments more so). The
// folded sums' mean over the period is taken out first (a bias every
// alignment would share).
//
// STANAG 4285's sequence is the 31-chip m-sequence of x^5 + x^2 + 1
// extended to 80 two-phase symbols (at the phase that fitted the user's
// recordings best). On three of the user's labelled STANAG 4285
// transmissions (2026-11) the score was 46 (the weakest, 1-6 dB) to 2268 in
// 8 s, the best alignment 41 to 317 times the median; on HFDL, 3G ALE, voice
// and noise 5 to 10, and at most 16 times the median. MIL-STD-188-110A's scrambler (a 12-bit register, x^12 + x^6 + x^4 +
// x + 1 from 0xBAD, 8 shifts a symbol, reset every 160 symbols) and frame
// layouts (32 data + 16 known symbols at 2400 and 4800 bps, 20 + 20 at 150 to
// 1200 bps) follow the standard as transcribed by Willt125's MIT-licensed
// implementation, which its author checked on real recordings; on the
// user's recordings 110A was recognised 14 times, in 10 of them where the
// feature meter also measured its 66.7 ms frame.
#pragma once

#include <complex>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace hfc {

// Known symbols within a period of `symbols.size()` symbols at `baud`: the
// same every period where not 0.
struct KnownSymbolPattern {
  std::string mode;    // short name, the label ("STANAG 4285")
  std::string detail;  // for the report
  double baud = 2400;
  std::vector<std::complex<double>> symbols;
};

// STANAG 4285's synchronisation; MIL-STD-188-110A's probes in its two frame
// layouts.
const std::vector<KnownSymbolPattern>& knownSymbolPatterns();

// MIL-STD-188-110A's synchronisation preamble, sent once before the data:
// 3 segments of 200 ms (short interleaver, or none) or 24 (long), 480
// symbols each, the channel symbols 0 1 3 0 1 3 1 2 0, D1 and D2 (the data
// rate and interleaver), three count symbols (4 plus two bits each, the
// segments still to come) and 0; each channel symbol 32 tribits (8 of phase
// 0 or pi, 4 times), plus a fixed 32-tribit scrambler. As Willt125's
// MIT-licensed MIL-STD-188-110C implementation transcribes it; the count is
// read as that transcription reads it, not as the standard's Table XII
// prints it, and the user's recordings bear it out (their counts fall by one
// a segment: 9 to 0, 23 to 14, 2 to 0).
// The tribits of a preamble of `segments` segments (counts segments-1 to 0).
std::vector<int> mil110aPreamble(int d1, int d2, int segments);

struct Mil110aPreamble {
  int segments = 0;  // read one after another
  int d1 = 0, d2 = 0;
  int firstCount = -1, lastCount = -1;
  double score = 0;              // the best segment's |X|^2 / N (N: its 318 known symbol pairs)
  double carrierHz = 0;          // in the audio
  std::string rate, interleave;  // "600 bps", "long"; empty when D1 and D2 name no rate
  bool found() const { return segments >= 2 && !rate.empty(); }
  // "600 bps, long interleave (D1 4, D2 6; 10 segments, counted down 9 to 0)"
  std::string describe() const;
};

// The preamble in `n` samples taken `sps` to a symbol (2400 Bd, the carrier
// near 0 Hz, through a symbol's matched filter), at any timing phase: its
// segments found by correlation with their 318 known symbol pairs
// (differential, so no carrier phase is needed), D1, D2 and the counts read
// where it is strong, and the longest run of segments that follow one
// another as they must (480 symbols apart, the same D1 and D2, the count one
// less each time).
Mil110aPreamble readMil110aPreamble(const std::complex<float>* samples, std::size_t n, int sps, double centreHz);

struct SerialModemFinding {
  std::string mode, detail;
  double score = 0;      // |X|^2 / N at the best alignment
  double ratio = 0;      // that over the median alignment's score
  // How well the folded symbols there fit the pattern: |X| over the sum of
  // their magnitudes (1: exactly; for symbols that are the same every frame
  // but another sequence, such as another modem's, about 1/sqrt(pairs), and
  // more at the best of many alignments: 0.41 for 4539's 30 pairs).
  double coherence = 0;
  int pairs = 0;  // the pattern's differential symbol pairs a period
  // The least coherence that counts: 3/sqrt(pairs), at most 0.6.
  double minCoherence() const;
  double carrierHz = 0;  // the carrier in the audio (from the differential symbols' rotation; +-baud/2)
  double seconds = 0;    // of audio examined
  int offset = 0;        // the best alignment: where the pattern starts in its period
  bool stable = false;   // the same alignment found a second earlier
  // MIL-STD-188-110A's preamble, read (Mil110aPreamble::describe; "" none);
  // `byPreamble`: found by it alone (at 75 bps 110A sends no probes).
  std::string preamble;
  bool byPreamble = false;
  bool found() const;
};

class SerialModemDetector {
 public:
  static constexpr double kMinScore = 30;
  static constexpr double kMinRatio = 25;
  static constexpr double kMinSeconds = 2;
  // MIL-STD-188-110A's preamble is looked for in the first so many seconds
  // (a long one lasts 4.8 s), once: then, or when a pattern is found sooner.
  static constexpr double kPreambleSeconds = 6;

  // Audio at `rate`, a multiple of 2400 Hz (12 kHz in the decoder host),
  // with the emission centred at `centreHz`.
  SerialModemDetector(double rate, double centreHz);
  void process(const float* audio, std::size_t n);
  // The best pattern so far (score 0 before any).
  SerialModemFinding best() const { return best_; }
  // Once, the first time a pattern is found.
  std::optional<SerialModemFinding> take();

 private:
  void evaluate();

  struct Fold {
    const KnownSymbolPattern* pattern;
    std::size_t stream = 0;                    // streams_ index (its baud)
    std::vector<int> pairs;                    // positions k whose symbols k-1 and k are known
    std::vector<std::complex<double>> expect;  // their differential symbols
    std::vector<std::vector<std::complex<double>>> sums;  // per timing phase, per position
    int lastOffset = -1;  // the alignment that passed at the last check (-1: none)
  };
  double rate_, centre_;
  int sps_ = 0;  // samples per symbol (0: not usable at this rate)
  double phase_ = 0, step_ = 0;
  std::vector<float> taps_;
  std::vector<std::complex<float>> hist_;  // the low-pass's input, twice over (no wrapping)
  std::size_t histPos_ = 0;
  // Symbols at one baud (2400, and 1200 for STANAG 4529), at every timing
  // phase: a symbol-long boxcar (the matched filter), each phase's last
  // symbol and how many so far.
  struct Stream {
    double baud = 2400;
    int sps = 0;
    std::vector<std::complex<float>> box;
    std::size_t boxPos = 0;
    std::vector<std::complex<double>> prev;
    std::vector<long long> count;
  };
  std::vector<Stream> streams_;  // the first is 2400 Bd
  std::vector<Fold> folds_;
  long long samples_ = 0, nextEval_ = 0;
  SerialModemFinding best_;
  bool reported_ = false;
  std::optional<SerialModemFinding> pending_;
  std::vector<std::complex<float>> start_;  // the matched filter's output over the first kPreambleSeconds
  bool preambleDone_ = false;
  Mil110aPreamble preamble_;
};

}  // namespace hfc
