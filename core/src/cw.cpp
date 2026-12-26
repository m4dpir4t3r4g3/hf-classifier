#include "hfc/cw.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <deque>
#include <limits>
#include <map>

#include "hfc/dsp.hpp"
#include "morse/morse_table.hpp"


namespace hfc {

namespace {

constexpr int kFrameSamples = 5;       // baseband samples per frame (5 ms)
constexpr int kHistory = 1 << 13;      // baseband samples kept (8 s)
constexpr int kRing = 2048;            // frames whose back-pointers are kept (10 s)
constexpr int kScoreRing = 512;        // frames whose scores are kept
constexpr int kMaxPiece = kScoreRing - 4;  // the longest mark or space, in frames
constexpr int kLookahead = 300;        // frames after the decided one for its levels (1.5 s)
constexpr int kStartLookahead = 800;   // ... until the speed is known (4 s)
constexpr int kBack = 400;             // ... and before it (2 s)
constexpr int kLag = 400;              // frames between deciding a frame and reading the path there (2 s)
constexpr int kReadEvery = 20;         // frames between readings of the path
// Frames between level fits (the fits are most of the decoder's time). Every
// 24 read as well on the benchmark (hfc_cw --bench, 5 seeds: 28.6 % against
// 28.8 % of characters wrong) for 30 % less time, but on the user's 80 m
// recording a contest station at 3515.7 kHz was no longer read
// (2026-11-27): kept at 12.
// Since the carrier is followed (track()), every 20 read as well as every 12
// on the benches and on the user's recordings.
constexpr int kLevelsEvery = 20;
constexpr int kFitStride = 2;          // ... on every second frame (they overlap several times)
constexpr int kSpeedEvery = 50;        // frames between speed measurements
// QSO turns (checkTurn): the wide filter that finds them, and the silence
// before one.
constexpr double kWideHz = 40.0;
constexpr int kWideTaps = 51;
constexpr int kTurnSilence = 200;      // frames (1 s)
constexpr int kTurnLook = 600;         // frames of a turn measured (3 s)
constexpr int kMaxElements = 6;
constexpr float kNeg = -1e30f;
constexpr double kMaxLlr = 12.0;
constexpr double kCutoff = 0.75;       // the detection filter's, over the dot's length
// The search keeps the best length of every piece, where each piece really
// has many that fit about as well: without making up for it, cutting a fade
// into three dots cost more than calling it a dash (hfc_cw --weak: 48 % of
// the characters wrong without it, 37 % with it).
constexpr double kPieceBonus = 1.5;
constexpr double kEvidence = 1.5;      // the weight of a frame's evidence (1 to 2 read alike)
constexpr double kCarries = 0.32;      // a sender's phase is used if it goes on from mark to mark this well (1: exactly)
constexpr int kSpeedTurns = 10;        // measurements of the speed once it is known: every so many of kSpeedEvery
constexpr int kMostDots = 10;          // fives and H in a row: more are no text
constexpr double kOtherSpeed = 1.25;   // another station's speed, at least so many times faster or slower

// Pieces of a Morse transmission.
enum Piece { kDot = 0, kDash = 1, kIes = 2, kIcs = 3, kIws = 4, kPieces = 5 };

// ln I0(x), x >= 0 (Abramowitz and Stegun 9.8.1, 9.8.2).
double logI0(double x) {
  if (x < 3.75) {
    double y = x / 3.75;
    y *= y;
    return std::log(1.0 + y * (3.5156229 + y * (3.0899424 + y * (1.2067492 + y * (0.2659732 + y * (0.0360768 + y * 0.0045813))))));
  }
  const double y = 3.75 / x;
  // x - log(x) / 2 + log(poly), with one logarithm (the level fits call
  // this some 10^7 times a minute).
  return x + std::log((0.39894228 + y * (0.01328592 + y * (0.00225319 + y * (-0.00157565 + y * (0.00916281 + y * (-0.02057706 + y * (0.02635537 + y * (-0.01647633 + y * 0.00392377)))))))) /
                      std::sqrt(x));
}

// Windowed-sinc (Blackman) low-pass, unity gain at 0 Hz.
std::vector<float> lowpass(double cutoffHz, double rate, int taps) {
  taps |= 1;
  std::vector<float> h(static_cast<std::size_t>(taps));
  const double m = taps - 1;
  double sum = 0;
  for (int i = 0; i < taps; ++i) {
    const double x = i - m / 2.0;
    const double s = x == 0 ? 2.0 * cutoffHz / rate : std::sin(2.0 * kPi * cutoffHz / rate * x) / (kPi * x);
    const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * i / m) + 0.08 * std::cos(4.0 * kPi * i / m);
    h[static_cast<std::size_t>(i)] = static_cast<float>(s * w);
    sum += s * w;
  }
  for (auto& v : h) v = static_cast<float>(v / sum);
  return h;
}

// One decimating FIR stage on complex samples.
class Decimator {
 public:
  Decimator(int factor, double rateIn, double passHz, double stopHz) : factor_(factor) {
    const double transition = std::max(1.0, stopHz - passHz) / rateIn;
    taps_ = lowpass(0.5 * (passHz + stopHz), rateIn, static_cast<int>(std::ceil(5.5 / transition)));
    n_ = static_cast<int>(taps_.size());
    buf_.assign(static_cast<std::size_t>(2 * n_), cfloat(0, 0));
  }
  bool push(cfloat x, cfloat& y) {
    buf_[static_cast<std::size_t>(pos_)] = x;
    buf_[static_cast<std::size_t>(pos_ + n_)] = x;
    pos_ = pos_ + 1 == n_ ? 0 : pos_ + 1;
    if (++count_ < factor_) return false;
    count_ = 0;
    float re = 0, im = 0;
    const cfloat* p = &buf_[static_cast<std::size_t>(pos_)];
    for (int i = 0; i < n_; ++i) {
      re += taps_[static_cast<std::size_t>(i)] * p[i].real();
      im += taps_[static_cast<std::size_t>(i)] * p[i].imag();
    }
    y = cfloat(re, im);
    return true;
  }

 private:
  int factor_, n_ = 0, pos_ = 0, count_ = 0;
  std::vector<float> taps_;
  std::vector<cfloat> buf_;
};

// How often each character is sent (amateur, utility and contest traffic):
// the prior of the code tree.
double charWeight(const std::string& t) {
  static const std::map<std::string, double> w = {
      {"E", 10},  {"T", 8.5}, {"A", 7},   {"O", 6.5}, {"I", 6},   {"N", 6.5}, {"S", 6},    {"R", 6},
      {"H", 4},   {"L", 3.5}, {"D", 3.5}, {"C", 3.5}, {"U", 3},   {"M", 2.5}, {"W", 2},    {"F", 2},
      {"G", 2},   {"Y", 2},   {"P", 2},   {"B", 1.5}, {"V", 1.2}, {"K", 2.5}, {"X", 0.8},  {"Q", 1.5},
      {"J", 0.4}, {"Z", 0.4}, {"0", 1.5}, {"1", 1.8}, {"2", 1.5}, {"3", 1.5}, {"4", 1.5},  {"5", 3},
      {"6", 1.2}, {"7", 1.3}, {"8", 1.1}, {"9", 2},   {"/", 0.6}, {"?", 0.5}, {"=", 0.4},  {".", 0.1},
      {",", 0.15}, {"<AR>", 0.25}, {"<SK>", 0.15}, {"<KN>", 0.2}, {"<SN>", 0.03}, {"<KA>", 0.05},
      {"\xD0\xA8", 0.5}, {"\xD0\xA7", 0.5}, {"\xD0\xAE", 0.5}, {"\xD0\xAF", 0.5}};
  const auto it = w.find(t);
  return it != w.end() ? it->second : 0.02;
}

// Words of Morse traffic (amateur, contest, utility): for splitting words an
// operator ran together (word segmentation, below).
bool cwWord(const std::string& w) {
  static const char* const kWords[] = {
      "CQ", "DE", "K", "KN", "BK", "TU", "TNX", "TKS", "THX", "FB", "OM", "YL", "XYL", "ES", "UR", "RST", "NAME", "QTH",
      "QSL", "QRZ", "QRL", "QSO", "QRM", "QRN", "QSB", "QRP", "QRO", "QRT", "QSY", "QRV", "QRX", "QRS", "QRQ", "QRU",
      "QTC", "QSP", "QSA", "QRK", "HW", "CPY", "COPY", "AGN", "PSE", "SRI", "GM", "GA", "GE", "GN", "GL", "GD", "HR",
      "WX", "RIG", "ANT", "PWR", "TEST", "CONTEST", "DX", "NR", "IS", "OP", "HI", "SK", "AR", "VY", "CUL", "ABT", "FER",
      "WID", "BEST", "OK", "RR", "CALL", "INFO", "SIG", "WKD", "CFM", "MNI", "RPT", "HPE", "BCNU", "VVV", "TO", "THE",
      "AND", "FOR", "YOU", "ES", "EL", "HERE", "MY", "SO", "UP", "LID", "SOS", "CW", "QRA", "MSG", "GBA", "ROGER"};
  for (const char* k : kWords)
    if (w == k) return true;
  return false;
}

// A callsign: an optional prefix and "/", one or two letters (or a digit and
// a letter, or a letter and a digit), one or two digits, one to four
// letters, an optional "/P" or similar.
bool cwCall(const std::string& word, std::size_t* suffixLetters = nullptr) {
  std::string t = word;
  const std::size_t slash = t.find('/');
  if (slash != std::string::npos) {
    const std::string a = t.substr(0, slash), b = t.substr(slash + 1);
    t = a.size() >= b.size() ? a : b;
  }
  if (t.size() < 3 || t.size() > 8) return false;
  auto alpha = [](char c) { return c >= 'A' && c <= 'Z'; };
  auto digit = [](char c) { return c >= '0' && c <= '9'; };
  std::size_t i;
  if (alpha(t[0]) && alpha(t[1])) i = 2;
  else if ((digit(t[0]) && alpha(t[1])) || (alpha(t[0]) && digit(t[1]) && t.size() > 3 && digit(t[2]))) i = 2;
  else if (alpha(t[0])) i = 1;
  else return false;
  if (i >= t.size() || !digit(t[i])) return false;
  ++i;
  if (i < t.size() && digit(t[i])) ++i;
  const std::size_t letters = t.size() - i;
  if (letters < 1 || letters > 4) return false;
  for (; i < t.size(); ++i)
    if (!alpha(t[i])) return false;
  if (suffixLetters) *suffixLetters = letters;
  return true;
}

// Figures: a number, a report or a contest serial with cut figures
// ("5NN", "599", "T26": T for 0, N for 9, A for 1).
bool cwFigures(const std::string& w) {
  if (w.size() >= 2 && w.size() <= 12 && w.find_first_not_of("0123456789") == std::string::npos) return true;
  if (w.size() < 2 || w.size() > 5) return false;
  int digits = 0;
  for (char c : w) {
    if (c >= '0' && c <= '9') ++digits;
    else if (c != 'T' && c != 'N' && c != 'A' && c != 'E' && c != 'O') return false;
  }
  return digits >= 1 && (digits >= 2 || w.size() <= 3);
}

// How much a piece of a word reads like traffic, per character.
double cwTokenScore(const std::string& w) {
  if (cwWord(w)) return 1.6 * static_cast<double>(w.size()) + (w.size() == 1 ? -1.0 : 0.0);
  // (A callsign with two or three letters after the figure, as most are;
  // one or four (contest calls such as "RL4A") neither for nor against:
  // random letters and figures make those easily.)
  std::size_t suffix = 0;
  if (cwCall(w, &suffix)) return suffix >= 2 && suffix <= 3 ? 1.6 * static_cast<double>(w.size()) : 0.0;
  if (cwFigures(w)) return 1.0 * static_cast<double>(w.size());
  return -0.6 * static_cast<double>(w.size());
}

// Where an operator ran words together ("CQCQDEOS5Z", "TESTRN4HABRN4HAB"),
// the spaces that read it best ("CQ CQ DE OS5Z"): a split costs less the
// longer the space there was (in units; between characters 3, between words
// 7), and is only made where every piece but at most one reads as traffic
// and the whole does not. With such a piece, at spaces no longer than the
// others, the rest must outweigh it: plain words begin and end with those of
// traffic too ("SIGNAL", "SOUTH", "GALES", a weather report's "SNEGE"), but
// not with the Q codes and those without a vowel ("RMEVRPT").
// Returns the positions (after character i) to split at.
std::vector<int> segmentWord(const std::vector<std::string>& chars, const std::vector<double>& gaps) {
  const int n = static_cast<int>(chars.size());
  std::vector<int> none;
  if (n < 5) return none;
  std::string whole;
  for (const auto& c : chars) {
    if (c.size() != 1) return none;  // prosigns and unreadable characters: left alone
    whole += c;
  }
  if (cwWord(whole) || cwCall(whole) || cwFigures(whole)) return none;
  std::vector<double> sorted = gaps;
  std::nth_element(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(sorted.size() / 2), sorted.end());
  const double longer = std::min(4.0, 1.3 * sorted[sorted.size() / 2]);
  for (const bool any : {true, false}) {
    std::vector<double> best(static_cast<std::size_t>(n + 1), -1e9);
    std::vector<int> from(static_cast<std::size_t>(n + 1), -1), bad(static_cast<std::size_t>(n + 1), 0);
    std::vector<char> word(static_cast<std::size_t>(n + 1), 0);  // a word of traffic among the pieces so far
    best[0] = 0;
    for (int j = 1; j <= n; ++j)
      for (int i = std::max(0, j - 8); i < j; ++i) {
        if (best[static_cast<std::size_t>(i)] <= -1e8) continue;
        const std::string piece = whole.substr(static_cast<std::size_t>(i), static_cast<std::size_t>(j - i));
        const double ts = cwTokenScore(piece);
        double split = 0;
        if (i > 0) {
          const double g = gaps[static_cast<std::size_t>(i - 1)];
          if (g < (any ? 1.7 : longer)) continue;  // (under 1.7, inside a character's timing: never)
          split = 1.5 * (g - 4.0);
        }
        const double v = best[static_cast<std::size_t>(i)] + ts + split;
        if (v > best[static_cast<std::size_t>(j)]) {
          best[static_cast<std::size_t>(j)] = v;
          from[static_cast<std::size_t>(j)] = i;
          bad[static_cast<std::size_t>(j)] = bad[static_cast<std::size_t>(i)] + (ts < 0 ? 1 : 0);
          word[static_cast<std::size_t>(j)] = word[static_cast<std::size_t>(i)] || (piece.size() >= 2 && cwWord(piece));
        }
      }
    // Split only around a word of traffic (CQ, DE, TEST, TU...): callsigns
    // and figures alone are what random letters and figures (a data signal
    // read as Morse) can be cut into, and the text check takes callsigns as
    // a sign of traffic.
    if (best[static_cast<std::size_t>(n)] < cwTokenScore(whole) + 2.0 || bad[static_cast<std::size_t>(n)] > 1 || !word[static_cast<std::size_t>(n)])
      continue;
    std::vector<int> cuts;
    int other = 0, weight = 0;  // the letters of the piece that is no traffic; those of the others, less one each
    bool plural = false, strong = false;
    for (int j = n; j > 0; j = from[static_cast<std::size_t>(j)]) {
      const int i = from[static_cast<std::size_t>(j)];
      if (i > 0) cuts.push_back(i - 1);
      const std::string piece = whole.substr(static_cast<std::size_t>(i), static_cast<std::size_t>(j - i));
      if (cwTokenScore(piece) >= 0) {
        weight += j - i - 1;
        strong = strong || (piece.size() >= 3 && piece != "RST" && cwWord(piece) && (piece[0] == 'Q' || piece.find_first_of("AEIOUY") == std::string::npos));
        continue;
      }
      other += j - i;
      plural = j == n && piece == "S";  // "CALLS", "TESTS"
    }
    if (any && other > 0 && !strong && (weight <= 2 * other || plural)) continue;
    std::reverse(cuts.begin(), cuts.end());
    return cuts;
  }
  return none;
}

}  // namespace

struct CwDecoder::Impl {
  // --- configuration and rates
  CwConfig cfg;
  double baseRate = 1000.0;
  double frameSeconds = 0.005;
  std::vector<Decimator> stages;
  Nco inputNco;
  int64_t baseCount = 0;
  std::vector<cfloat> base;  // the baseband (the emission's tone at 0 Hz), ring of kHistory

  // --- levels
  static constexpr int kLevels = 3;
  struct Mix {
    double noise = 1;
    double keyed[kLevels] = {1, 1, 1};
    double w[kLevels + 1] = {0.55, 0.15, 0.15, 0.15};  // [0] noise
  };

  // --- tones
  struct Tone {
    double offsetHz = 0;          // from the emission's tone
    std::vector<cfloat> taps;     // the detection filter moved to the tone
    cfloat turn{1, 0};            // ... the phase it adds, taken off again
    double tapsOffset = 1e9, tapsCutoff = 0;
    // Levels: noise power, keyed power over it, key-down share.
    double noise = 0, keyed = 0, on = 0.4;
    std::vector<double> local;  // keyed power near each frame from localFrom on
    std::vector<float> tracked; // each frame's log-likelihood ratio from there on, its carrier followed (track())
    double holdSeconds = 0.5;   // how long the carrier keeps its strength and phase (measured)
    double leftover = 0;        // the tone's offset beyond offsetHz (measured)
    double leftoverOf = 1e9;    // ... the offsetHz it was measured for
    int looks = 0;              // track() calls
    double carries = 0.5;       // whether its phase goes on from mark to mark (about 1) or not (0), of late
    Mix mix;
    int64_t localFrom = -1;
    bool fitted = false, present = false;
  };
  Tone tones[2];  // [0] the key-down tone, [1] Morse by frequency shift: the key-up tone
  bool fsk = false, ownIsSpace = false;
  bool shadow = false;  // keyed in step with a much stronger station nearby
  int partnerChecks = 0;  // checks of a second keyed tone made (checkFsk)
  bool fskLikely = false; // the last check found the two tones keyed in turn (which is key-up not yet known)
  int longOwnSum = 0, longOtherSum = 0;  // runs beyond a dash of each tone, over the checks
  std::vector<double> runsOwn, runsOther;  // clean runs of each tone (frames), over the checks
  std::vector<double> runsDown;            // Morse by frequency shift: the key-down tone's runs
  bool fskMorse = false;                   // ... with Morse's timing
  double lockedAt = 0;    // stream seconds when the tone was found
  double fskCheckAt = 0;  // stream seconds of the next FSK check
  std::vector<float> filter;  // detection low-pass
  double cutoff = 30.0;
  // QSO turns: a fixed wide low-pass (dots at 60 WPM pass), its taps moved
  // to the key-down tone, for measuring a new station's speed whatever the
  // detection filter is set to; a turn found ahead (a second without
  // keying, then keying), and the last one checked.
  std::vector<float> wideFilter;
  std::vector<cfloat> wideTaps;
  double wideTapsOffset = 1e9;
  int64_t pendingTurn = -1, lastTurn = -1;
  // A stretch after pause() whose first keying has not been looked at: it
  // is a turn too (in a net or a QSO, the next transmission after a pause is
  // often another station's, on its own tone).
  bool resumed = false;
  double kappa = 0.3;         // independent frames per frame

  // --- tone search
  std::shared_ptr<const Fft> fft;
  std::vector<cfloat> fftIn, fftOut;
  std::vector<double> meanP, meanP2;
  int specFrames = 0;
  bool locked = false;
  double candidate = 0;
  int candidateCount = 0;
  double partner = 0;  // a second keyed tone's offset, 0: none
  double searchHz = 1e9;    // the limit on cfg.searchHz (limitSearch)
  double searchCentre = 0;  // where the tone is expected before it is found (expectTone)

  // --- frames
  struct Frame {
    float p[2] = {0, 0};  // power at each tone
    cfloat z[2];          // ... and the tone itself: strength and phase
    float llr = 0;        // unscaled log-likelihood ratio of key down
    float pw = 0;         // power at the key-down tone through the wide filter (turns)
  };
  std::vector<Frame> frames;  // ring of kRing
  std::vector<double> cum;    // running sum of 0.5 * kappa * llr, ring of kRing
  int64_t firstFrame = 0;     // the first frame of this stretch (after a pause())
  int64_t frameFront = 0;     // next frame whose power is computed
  int64_t frameV = 0;         // next frame for the search
  int64_t levelsAt = -1, speedAt = -1, readAt = -1;

  // --- timing (frames)
  double mu[kPieces] = {12, 36, 12, 36, 84};
  double spread[kPieces] = {0.30, 0.25, 0.35, 0.30, 0.35};
  double var[kPieces] = {0.09, 0.0625, 0.1225, 0.09, 0.1225};
  double tableMu[kPieces] = {1, 1, 1, 1, 1}, tableSpread[kPieces] = {1, 1, 1, 1, 1};  // what the tables were made for
  bool timingKnown = false;
  int disagree = 0;
  std::vector<float> lp[kPieces];  // log-probability of each length
  int lpLo[kPieces] = {}, lpHi[kPieces] = {};
  std::vector<float> gapLp;        // the gap after a character: ICS or IWS (mixture)
  std::vector<unsigned char> gapType;
  int gapLo = 1, gapHi = 1;

  // --- the code tree
  struct Node {
    int parent = -1;
    int child[2] = {-1, -1};
    int element = 0;
    std::string text;
    float logEnd = kNeg, logGo = 0;
    bool hasChildren = false;
  };
  std::vector<Node> nodes;
  int nn = 0;

  // --- the search
  std::vector<float> scM, scE;              // [kScoreRing][nn]
  std::vector<unsigned short> bpM, bpE;     // [kRing][nn]
  std::vector<float> scCharEnd, scG, scP, scK, scStart;  // [kScoreRing]
  std::vector<short> charEndNode;           // [kRing]: node, -2 a held carrier
  std::vector<unsigned short> bpGd;         // [kRing]
  std::vector<unsigned char> bpGtype;       // [kRing]: kIcs or kIws
  std::vector<int64_t> pEntry, kEntry;      // [kRing]
  std::vector<short> pNode;                 // [kRing]
  std::vector<unsigned char> startFromP;    // [kRing]
  float logQ = 0, log1mQ = 0, logWp = 0, logQk = 0, log1mQk = 0, logWk = 0;
  float logWics = 0, logWiws = 0;

  // --- output
  int64_t committed = -1;  // end frame of the last character given out
  std::vector<CwChar> wordChars;  // the word being read, held until it ends
  std::vector<double> wordGaps;   // the spaces between its characters, in units
  // The spaces after the latest characters (logarithms of units), and from
  // what length on they are this sender's spaces between words, when they are
  // plainly of two lengths (noteGap; 0: not so).
  std::deque<float> gapLog;
  double ownWord = 0;
  int dotsRun = 0;                // fives and H in a row
  std::vector<CwChar> out;
  uint64_t chars = 0;
  double fitShare = 0;
  int fitCount = 0;

  explicit Impl(const CwConfig& c) : cfg(c) {
    // Decimation to about 1 kHz in stages of 4, 2, 3, 5 (the last one with
    // the narrow transition, 450 to 550 Hz).
    int d = std::max(1, static_cast<int>(std::lround(cfg.sampleRate / 1000.0)));
    baseRate = cfg.sampleRate / d;
    frameSeconds = kFrameSamples / baseRate;
    std::vector<int> factors;
    for (int f : {4, 2, 3, 5})
      while (d % f == 0 && d > 1) factors.push_back(f), d /= f;
    if (d > 1) factors.push_back(d);
    double r = cfg.sampleRate;
    for (std::size_t i = 0; i < factors.size(); ++i) {
      const double rateOut = r / factors[i];
      const bool last = i + 1 == factors.size();
      stages.emplace_back(factors[i], r, 0.45 * baseRate, last ? 0.55 * baseRate : rateOut - 0.55 * baseRate);
      r = rateOut;
    }
    inputNco.setStep(-2.0 * kPi * cfg.toneHz / cfg.sampleRate);
    base.assign(kHistory, cfloat(0, 0));
    fft = sharedFft(256, false);
    fftIn.resize(256);
    fftOut.resize(256);
    meanP.assign(256, 0.0);
    meanP2.assign(256, 0.0);
    frames.assign(kRing, Frame{});
    cum.assign(kRing, 0.0);
    buildTree();
    scM.assign(static_cast<std::size_t>(kScoreRing) * nn, kNeg);
    scE.assign(static_cast<std::size_t>(kScoreRing) * nn, kNeg);
    bpM.assign(static_cast<std::size_t>(kRing) * nn, 0);
    bpE.assign(static_cast<std::size_t>(kRing) * nn, 0);
    for (auto* v : {&scCharEnd, &scG, &scP, &scK, &scStart}) v->assign(kScoreRing, kNeg);
    charEndNode.assign(kRing, -1);
    bpGd.assign(kRing, 0);
    bpGtype.assign(kRing, kIcs);
    pEntry.assign(kRing, 0);
    kEntry.assign(kRing, 0);
    pNode.assign(kRing, -1);
    startFromP.assign(kRing, 1);
    const double q = 1.0 / 400.0, qk = 1.0 / 100.0;
    logQ = static_cast<float>(std::log(q));
    log1mQ = static_cast<float>(std::log1p(-q));
    logWp = static_cast<float>(std::log(0.05));
    logQk = static_cast<float>(std::log(qk));
    log1mQk = static_cast<float>(std::log1p(-qk));
    logWk = static_cast<float>(std::log(0.002));
    logWics = static_cast<float>(std::log(0.78));
    logWiws = static_cast<float>(std::log(0.22));
    setUnit(1.2 / 20.0 / frameSeconds, 0, 0, 0, 0);
    timingKnown = false;
    setCutoff(30.0);
    startStretch();
  }

  // ---------------------------------------------------------------- tree
  void buildTree() {
    nodes.assign(1, Node{});
    for (int len = 1; len <= kMaxElements; ++len)
      for (morse::Code c = 1u << len; c < (2u << len); ++c) {
        const char* t = morse::lookup(c);
        if (!t) continue;
        int n = 0;
        for (int i = len - 1; i >= 0; --i) {
          const int e = static_cast<int>((c >> i) & 1u);
          if (nodes[static_cast<std::size_t>(n)].child[e] < 0) {
            Node k;
            k.parent = n;
            k.element = e;
            nodes.push_back(k);
            nodes[static_cast<std::size_t>(n)].child[e] = static_cast<int>(nodes.size()) - 1;
            nodes[static_cast<std::size_t>(n)].hasChildren = true;
          }
          n = nodes[static_cast<std::size_t>(n)].child[e];
        }
        nodes[static_cast<std::size_t>(n)].text = t;
      }
    nn = static_cast<int>(nodes.size());
    // Children always come after their parent: subtree weights from the end.
    std::vector<double> own(static_cast<std::size_t>(nn), 0.0), sub(static_cast<std::size_t>(nn), 0.0);
    for (int i = 1; i < nn; ++i)
      own[static_cast<std::size_t>(i)] = nodes[static_cast<std::size_t>(i)].text.empty() ? 0.005 : charWeight(nodes[static_cast<std::size_t>(i)].text);
    for (int i = nn - 1; i >= 1; --i) {
      sub[static_cast<std::size_t>(i)] += own[static_cast<std::size_t>(i)];
      sub[static_cast<std::size_t>(nodes[static_cast<std::size_t>(i)].parent)] += sub[static_cast<std::size_t>(i)];
    }
    for (int i = 1; i < nn; ++i) {
      Node& n = nodes[static_cast<std::size_t>(i)];
      n.logEnd = static_cast<float>(std::log(own[static_cast<std::size_t>(i)] / sub[static_cast<std::size_t>(i)]));
      n.logGo = static_cast<float>(std::log(sub[static_cast<std::size_t>(i)] / sub[static_cast<std::size_t>(n.parent)]));
    }
  }

  // ---------------------------------------------------------------- timing
  // Sets the timing from a unit (frames), with measured dot, dash and
  // element space when known (0 otherwise).
  void setUnit(double u, double dot, double dash, double ies, double smear) {
    mu[kDot] = dot > 0 ? dot : u + smear;
    mu[kDash] = dash > 0 ? dash : 3 * u + smear;
    mu[kIes] = ies > 0 ? ies : std::max(1.0, u - smear);
    mu[kIcs] = std::max(2.0, 3 * u - smear);
    mu[kIws] = std::max(4.0, 7 * u - smear);
    const double def[kPieces] = {0.30, 0.25, 0.35, 0.30, 0.35};
    for (int i = 0; i < kPieces; ++i) spread[i] = def[i], var[i] = def[i] * def[i];
    timingKnown = true;
    tables();
  }

  double unit() const { return 0.5 * (mu[kDot] + mu[kIes]); }

  // The tables again if the timing moved by more than 1.5 % since they were made.
  void tablesIfChanged() {
    for (int t = 0; t < kPieces; ++t)
      if (std::fabs(mu[t] / tableMu[t] - 1) > 0.015 || std::fabs(spread[t] / tableSpread[t] - 1) > 0.015) {
        tables();
        return;
      }
  }

  void tables() {
    for (int t = 0; t < kPieces; ++t) tableMu[t] = mu[t], tableSpread[t] = spread[t];
    for (int t = 0; t < kPieces; ++t) {
      const double m = mu[t], s = spread[t];
      lpLo[t] = std::max(1, static_cast<int>(std::floor(m * std::exp(-3.5 * s))));
      lpHi[t] = std::min(kMaxPiece, static_cast<int>(std::ceil(m * std::exp(3.5 * s))));
      if (lpHi[t] < lpLo[t]) lpHi[t] = lpLo[t];
      lp[t].assign(static_cast<std::size_t>(lpHi[t] + 1), kNeg);
      for (int d = lpLo[t]; d <= lpHi[t]; ++d) {
        const double z = (std::log(d) - std::log(m)) / s;
        lp[t][static_cast<std::size_t>(d)] = static_cast<float>(kPieceBonus - 0.5 * z * z - std::log(d * s * 2.5066283));
      }
    }
    gapLo = lpLo[kIcs];
    gapHi = std::max(lpHi[kIcs], lpHi[kIws]);
    gapLp.assign(static_cast<std::size_t>(gapHi + 1), kNeg);
    gapType.assign(static_cast<std::size_t>(gapHi + 1), kIcs);
    for (int d = gapLo; d <= gapHi; ++d) {
      const float a = d >= lpLo[kIcs] && d <= lpHi[kIcs] ? lp[kIcs][static_cast<std::size_t>(d)] + logWics : kNeg;
      const float b = d >= lpLo[kIws] && d <= lpHi[kIws] ? lp[kIws][static_cast<std::size_t>(d)] + logWiws : kNeg;
      const float hi = std::max(a, b), lo = std::min(a, b);
      gapLp[static_cast<std::size_t>(d)] = hi <= kNeg / 2 ? kNeg : hi + static_cast<float>(std::log1p(std::exp(lo - hi)));
      gapType[static_cast<std::size_t>(d)] = static_cast<unsigned char>(b > a ? kIws : kIcs);
    }
  }

  // Learns from a piece of the decided path.
  void learn(int type, int d) {
    if (d < 1) return;
    const double alpha = type <= kIes ? 0.08 : type == kIcs ? 0.06 : 0.04;
    const double l = std::log(d) - std::log(mu[type]);
    // Pieces far off (a dash read where noise cut a long one short) teach little.
    const double w = std::fabs(l) > 2.5 * spread[type] ? 0.2 : 1.0;
    mu[type] *= std::exp(alpha * w * l);
    var[type] += 0.03 * w * (l * l - var[type]);
    spread[type] = std::clamp(1.25 * std::sqrt(var[type]), type <= kDash ? 0.15 : 0.2, 0.4);
  }

  void keepTimingSane() {
    const double u = unit();
    mu[kDot] = std::clamp(mu[kDot], 0.5 * u, 1.6 * u);
    mu[kIes] = std::clamp(mu[kIes], 0.5 * u, 1.6 * u);
    mu[kDash] = std::clamp(mu[kDash], std::max(2.0 * u, 1.8 * mu[kDot]), 4.5 * u);
    mu[kIcs] = std::clamp(mu[kIcs], std::max(2.0 * u, 1.6 * mu[kIes]), 6.0 * u);
    mu[kIws] = std::clamp(mu[kIws], std::max(4.5 * u, 1.6 * mu[kIcs]), 15.0 * u);
    const double minU = 1.2 / cfg.maxWpm / frameSeconds, maxU = 1.2 / cfg.minWpm / frameSeconds;
    if (u < minU || u > maxU) {
      const double k = std::clamp(u, minU, maxU) / u;
      for (double& m : mu) m *= k;
    }
  }

  double wpm() const { return 1.2 / (unit() * frameSeconds); }

  // ---------------------------------------------------------------- filters
  void setCutoff(double hz) {
    cutoff = hz;
    filter = lowpass(hz, baseRate, static_cast<int>(3.0 * baseRate / hz));
    kappa = std::clamp(2.0 * hz * frameSeconds, 0.05, 1.0);
    for (auto& t : tones) t.tapsCutoff = 0;  // remade at the next frame
  }

  void makeTaps(Tone& t) {
    if (t.tapsCutoff == cutoff && std::fabs(t.tapsOffset - t.offsetHz) < 0.2) return;
    t.taps.resize(filter.size());
    const double w = -2.0 * kPi * t.offsetHz / baseRate;
    for (std::size_t k = 0; k < filter.size(); ++k)
      t.taps[k] = cfloat(static_cast<float>(filter[k] * std::cos(w * k)), static_cast<float>(filter[k] * std::sin(w * k)));
    t.turn = cfloat(std::polar(1.0, -w * half()));
    t.tapsOffset = t.offsetHz;
    t.tapsCutoff = cutoff;
  }

  int half() const { return static_cast<int>(filter.size() / 2); }

  // Tone `t` at frame f (its centre sample): strength and phase, as the
  // signal's own (whatever offset the filter was made for).
  cfloat frameTone(Tone& t, int64_t f) {
    makeTaps(t);
    const int64_t c = f * kFrameSamples + kFrameSamples / 2;
    const int64_t i0 = c - half();
    float re = 0, im = 0;
    const std::size_t n = t.taps.size();
    for (std::size_t k = 0; k < n; ++k) {
      const cfloat a = base[static_cast<std::size_t>((i0 + static_cast<int64_t>(k)) & (kHistory - 1))];
      const cfloat b = t.taps[k];
      re += a.real() * b.real() - a.imag() * b.imag();
      im += a.real() * b.imag() + a.imag() * b.real();
    }
    return cfloat(re, im) * t.turn;
  }
  float framePower(Tone& t, int64_t f) { return std::norm(frameTone(t, f)); }

  Frame& frameAt(int64_t f) { return frames[static_cast<std::size_t>(f & (kRing - 1))]; }

  // The frames not yet decided, and those the levels look back at, again
  // (the tone, its filter or the tones taken changed); the levels refitted.
  void recompute() {
    for (int64_t f = std::max(firstFrame, frameV - kBack); f < frameFront; ++f) computeFrame(f);
    for (auto& t : tones) t.fitted = false;
    levelsAt = -1;
  }

  void computeFrame(int64_t f) {
    Frame& fr = frameAt(f);
    fr.z[0] = frameTone(tones[0], f);
    fr.p[0] = std::norm(fr.z[0]);
    fr.z[1] = fsk ? frameTone(tones[1], f) : cfloat(0, 0);
    fr.p[1] = std::norm(fr.z[1]);
    fr.pw = widePower(f);
  }

  // The key-down tone's power at frame f through the wide filter (its window
  // is never longer than the detection filter's, so it is complete when the
  // frame is).
  float widePower(int64_t f) {
    if (wideFilter.empty()) wideFilter = lowpass(kWideHz, baseRate, kWideTaps);
    if (std::fabs(wideTapsOffset - tones[0].offsetHz) >= 0.2 || wideTaps.size() != wideFilter.size()) {
      wideTaps.resize(wideFilter.size());
      const double w = -2.0 * kPi * tones[0].offsetHz / baseRate;
      for (std::size_t k = 0; k < wideFilter.size(); ++k)
        wideTaps[k] = cfloat(static_cast<float>(wideFilter[k] * std::cos(w * k)), static_cast<float>(wideFilter[k] * std::sin(w * k)));
      wideTapsOffset = tones[0].offsetHz;
    }
    const int64_t c = f * kFrameSamples + kFrameSamples / 2;
    const int64_t i0 = c - static_cast<int64_t>(wideTaps.size() / 2);
    float re = 0, im = 0;
    for (std::size_t k = 0; k < wideTaps.size(); ++k) {
      const cfloat a = base[static_cast<std::size_t>((i0 + static_cast<int64_t>(k)) & (kHistory - 1))];
      const cfloat b = wideTaps[k];
      re += a.real() * b.real() - a.imag() * b.imag();
      im += a.real() * b.imag() + a.imag() * b.real();
    }
    return re * re + im * im;
  }

  // ---------------------------------------------------------------- input
  void process(const float* x, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
      cfloat z = static_cast<float>(x[i]) * inputNco.next();
      bool ready = true;
      for (auto& s : stages) {
        cfloat y;
        if (!s.push(z, y)) {
          ready = false;
          break;
        }
        z = y;
      }
      if (!ready) continue;
      base[static_cast<std::size_t>(baseCount & (kHistory - 1))] = z;
      ++baseCount;
      if (baseCount % 128 == 0 && baseCount >= 256) spectrum();
      // Frames whose filter window is complete.
      while ((frameFront * kFrameSamples + kFrameSamples / 2 + half()) < baseCount) {
        computeFrame(frameFront);
        ++frameFront;
        // Until the speed is known, nothing is decided: the frames ahead are
        // measured (levels, then the speed) every quarter second, so that
        // the first characters are read at the speed they were sent.
        if (!timingKnown && (frameFront - firstFrame) % 50 == 0 && frameFront - frameV >= kLookahead) {
          fitLevels(tones[0], 0, std::max(frameV - kBack, std::max(firstFrame, frameFront - kStartLookahead)), frameFront);
          if (fsk) fitLevels(tones[1], 1, std::max(firstFrame, frameFront - kStartLookahead), frameFront);
          checkSpeed();
          checkFsk();
          levelsAt = -1;
        }
      }
      while (frameV + lookahead() < frameFront) decideFrame(frameV++, false);
    }
  }

  // Frames looked at beyond the one decided: more until the speed is known,
  // and up to a turn's kTurnLook frames when one is ahead (decisions wait
  // there, so that its speed is measured from 3 s of it: a slow station
  // sends few marks in less).
  int lookahead() const {
    if (!timingKnown) return kStartLookahead;
    if (pendingTurn >= 0) return std::max(kLookahead, static_cast<int>(pendingTurn - frameV) + kTurnLook);
    return kLookahead;
  }

  // ---------------------------------------------------------------- tone search
  void spectrum() {
    for (int i = 0; i < 256; ++i) {
      const double w = 0.5 - 0.5 * std::cos(2.0 * kPi * i / 256.0);
      fftIn[static_cast<std::size_t>(i)] = base[static_cast<std::size_t>((baseCount - 256 + i) & (kHistory - 1))] * static_cast<float>(w);
    }
    fft->run(fftIn.data(), fftOut.data());
    ++specFrames;
    const double alpha = std::max(128.0 / baseRate / 3.0, 1.0 / specFrames);
    for (int k = 0; k < 256; ++k) {
      const double p = std::norm(fftOut[static_cast<std::size_t>(k)]);
      meanP[static_cast<std::size_t>(k)] += alpha * (p - meanP[static_cast<std::size_t>(k)]);
      meanP2[static_cast<std::size_t>(k)] += alpha * (p * p - meanP2[static_cast<std::size_t>(k)]);
    }
    if (specFrames < 8 || specFrames % 4) return;  // every 0.5 s
    const double binHz = baseRate / 256.0;
    auto score = [&](int k) {
      const std::size_t j = static_cast<std::size_t>((k + 256) & 255);
      const double m = meanP[j], sd = std::sqrt(std::max(0.0, meanP2[j] - m * m));
      const double cv = m > 0 ? sd / m : 0;
      const double gate = cv < 0.25 ? (cv / 0.25) * (cv / 0.25) : 1.0;  // steady carriers out
      return sd * std::min(1.0, cv) * gate;
    };
    // The noise: the median score over +-200 Hz.
    std::vector<double> all;
    const int span = static_cast<int>(200.0 / binHz);
    for (int k = -span; k <= span; ++k) all.push_back(score(k));
    std::nth_element(all.begin(), all.begin() + static_cast<long>(all.size() / 2), all.end());
    const double ref = std::max(all[all.size() / 2], 1e-30);
    // The keyed tone: the best score within the search range, favouring the
    // emission's own centre (or where the tone is expected: expectTone).
    const int reach = std::max(2, static_cast<int>(std::min(cfg.searchHz, searchHz) / binHz));
    const int mid = locked ? 0 : static_cast<int>(std::lround(searchCentre / binHz));
    int best = mid;
    double bestV = -1;
    for (int k = mid - reach; k <= mid + reach; ++k) {
      const double f = k * binHz - (locked ? 0.0 : searchCentre);
      const double v = score(k) * std::exp(-0.5 * (f / 30.0) * (f / 30.0));
      if (v > bestV) bestV = v, best = k;
    }
    auto interp = [&](int k) {
      const double l = std::log(score(k - 1) + 1e-30), c = std::log(score(k) + 1e-30), r = std::log(score(k + 1) + 1e-30);
      const double den = l - 2 * c + r;
      const double d = den < 0 ? std::clamp(0.5 * (l - r) / den, -0.5, 0.5) : 0.0;
      return (k + d) * binHz;
    };
    const bool keyed = score(best) > 5.0 * ref;
    if (keyed) {
      const double f = interp(best);
      if (!locked) {
        if (candidateCount > 0 && std::fabs(f - candidate) < 8) ++candidateCount;
        else candidateCount = 1;
        candidate = f;
        if (candidateCount >= 3) {
          locked = true;
          lockedAt = stream();
          tones[0].offsetHz = f;
          recompute();
        }
      } else {
        // Follow drift (both tones of Morse sent by frequency shift).
        Tone& own = fsk && ownIsSpace ? tones[1] : tones[0];
        const double d = f - own.offsetHz;
        if (std::fabs(d) < 8) {
          own.offsetHz += 0.3 * d;
          if (fsk) (fsk && ownIsSpace ? tones[0] : tones[1]).offsetHz += 0.3 * d;
        }
      }
    }
    // A second keyed tone 60..450 Hz away (Morse by frequency shift).
    if (locked && !fsk) {
      const double own = tones[0].offsetHz;
      int b2 = 0;
      double v2 = -1;
      for (int k = -127; k <= 127; ++k) {
        const double f = k * binHz, df = std::fabs(f - own);
        if (df < 60 || df > 450 || std::fabs(f) > 0.45 * baseRate) continue;
        if (score(k) > v2) v2 = score(k), b2 = k;
      }
      const double was = partner;
      partner = v2 > 5.0 * ref && v2 > 0.3 * score(static_cast<int>(std::lround(own / binHz))) ? interp(b2) : 0.0;
      if (std::fabs(partner - was) > 15) {  // another tone: its evidence afresh
        longOwnSum = longOtherSum = 0;
        runsOwn.clear();
        runsOther.clear();
      }
    }
  }

  // ---------------------------------------------------------------- levels
  // Fits the frames' powers of tone `t` in [a, b): a mixture of noise
  // (exponential) and noise plus the keyed carrier at up to three levels
  // (Rician each). Fading, or two stations taking turns, spread the key-down
  // power over 10 to 20 dB; with a single level the faded marks were taken
  // for noise, and the noise estimate rose to them. Fitted afresh from the
  // frames' quantiles and from the last fit; the better is kept (from the
  // last fit alone, a strong station followed by a weak one kept the strong
  // one's level).
  void fitLevels(Tone& t, int ti, int64_t a, int64_t b) {
    const int n = static_cast<int>(b - a);
    if (n < 40) return;
    std::vector<float> p(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) p[static_cast<std::size_t>(i)] = frameAt(a + i).p[ti];
    Mix fresh;
    {
      std::vector<float> s = p;
      auto q = [&](double f) {
        const auto k = static_cast<std::size_t>(f * (n - 1));
        std::nth_element(s.begin(), s.begin() + static_cast<long>(k), s.end());
        return static_cast<double>(s[k]);
      };
      // At least 15 % of the frames are noise (Morse is key-up more than
      // half the time).
      fresh.noise = std::max(1e-20, q(0.15) / 0.1625);
      const double lv[kLevels] = {q(0.70), q(0.88), q(0.97)};
      for (int k = 0; k < kLevels; ++k) fresh.keyed[k] = std::max(fresh.noise, lv[k] - fresh.noise);
    }
    double ll = em(p, fresh, 3);
    if (t.fitted) {
      Mix warm = t.mix;
      const double llWarm = em(p, warm, 2);
      if (llWarm > ll) fresh = warm, ll = llWarm;
    }
    std::vector<float> on;
    posteriors(p, fresh, on);
    t.mix = fresh;
    t.fitted = true;
    t.noise = fresh.noise;
    double sw = 0, sk = 0, top = 0;
    for (int k = 0; k < kLevels; ++k) {
      sw += fresh.w[k + 1];
      sk += fresh.w[k + 1] * fresh.keyed[k];
      if (fresh.w[k + 1] > 0.02) top = std::max(top, fresh.keyed[k]);
    }
    t.keyed = sw > 0 ? sk / sw : fresh.noise;
    t.on = std::clamp(sw, 0.03, 0.97);
    // Is a keyed tone there: the mixture against noise alone (its mean)?
    double mean = 0;
    int used = 0;
    for (int i = 0; i < n; i += kFitStride) mean += p[static_cast<std::size_t>(i)], ++used;
    mean /= used;
    const double ll0 = -used * std::log(mean) - used;
    t.present = top / t.noise >= 2.0 && kappa * kFitStride * (ll - ll0) >= 8.0;
    localLevels(t, p, on, a);
    track(t, ti, on, a);
  }

  // The carrier followed through its marks: strength and phase. A station's
  // carrier runs on between its marks (on the user's recordings the phase
  // goes on from one mark to the next within 5 to 20 degrees), and the path
  // changes both slowly; so each frame is judged against what the marks
  // before and after it say the carrier is there, and how sure that is:
  // a mark in a fade is expected weak, noise of the wrong phase is no mark.
  //
  // The carrier is taken for a complex Gaussian process (variance: the keyed
  // power; it forgets its state in holdSeconds), seen through the noise in
  // the frames likely key-down: a Kalman filter forward and one backward,
  // each frame predicted from both without the frames that share its noise.
  // Given the prediction (mean m, variance v), the frame's log-likelihood
  // ratio is that of two Gaussians, exact for this model. Which frames are
  // key-down comes out of it (a two-state chain over the frames), so it is
  // done twice. A part of the probability is left to a carrier of any phase
  // (another station, a sender whose phase starts afresh at each mark).
  void track(Tone& t, int ti, const std::vector<float>& first, int64_t a) {
    t.tracked.clear();
    if (!t.present || first.size() < 40) return;
    // In steps of a few frames: as fine as what the detection filter lets
    // through asks for, no finer.
    const int every = cutoff > 25.0 ? 1 : 2;
    const int n = static_cast<int>(first.size()) / every;
    const double dt = every * frameSeconds, kap = std::min(1.0, every * kappa);
    const double N0 = t.noise;
    std::vector<std::complex<double>> y(static_cast<std::size_t>(n));
    {
      const std::complex<double> step = std::polar(1.0, -2.0 * kPi * t.offsetHz * frameSeconds);
      std::complex<double> w(1, 0);
      for (int i = 0; i < n * every; ++i, w *= step)
        y[static_cast<std::size_t>(i / every)] += std::complex<double>(frameAt(a + i).z[ti]) * w / static_cast<double>(every);
    }
    std::vector<double> on(static_cast<std::size_t>(n)), level(static_cast<std::size_t>(n)), llr(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
      on[static_cast<std::size_t>(i)] = first[static_cast<std::size_t>(i * every + every / 2)];
      level[static_cast<std::size_t>(i)] = t.local[static_cast<std::size_t>(i * every + every / 2)];
    }
    // The tone's offset left over: the rotation that the likely key-down
    // frames of neighbouring marks have in common (over 20 ms steps). It and
    // how long the carrier holds change slowly: looked at every fourth time.
    const bool afresh = t.looks++ % 4 == 0 || std::fabs(t.leftoverOf - t.offsetHz) > 0.05 || !timingKnown;
    if (afresh) {
      const int kStep = std::max(1, 4 / every);
      constexpr int kLags = 20;
      const int m = n / kStep;
      std::vector<std::complex<double>> x(static_cast<std::size_t>(m));
      for (int i = 0; i < m; ++i)
        for (int k = 0; k < kStep; ++k) x[static_cast<std::size_t>(i)] += on[static_cast<std::size_t>(i * kStep + k)] * y[static_cast<std::size_t>(i * kStep + k)];
      std::complex<double> r[kLags + 1];
      // (Near the frames decided next: another station may come after them.)
      const double here = static_cast<double>(std::clamp<int64_t>((frameV - a) / every, 0, n)) / kStep, spanOf = 0.8 / (kStep * dt);
      std::vector<double> nearness(static_cast<std::size_t>(m));
      for (int i = 0; i < m; ++i) nearness[static_cast<std::size_t>(i)] = timingKnown ? std::exp(-0.5 * (i - here) * (i - here) / (spanOf * spanOf)) : 1.0;
      for (int l = 3; l <= kLags; ++l)
        for (int i = 0; i + l < m; ++i)
          r[l] += nearness[static_cast<std::size_t>(i)] * (x[static_cast<std::size_t>(i + l)] * std::conj(x[static_cast<std::size_t>(i)]));
      auto fits = [&](double nu) {
        double v = 0;
        for (int l = 3; l <= kLags; ++l)
          v += (1.0 - 0.6 * l / kLags) * (r[l] * std::polar(1.0, -2.0 * kPi * nu * l * kStep * dt)).real();
        return v;
      };
      double best = -1, at = 0;
      for (double nu = -20.0; nu <= 20.01; nu += 0.5) {
        const double v = fits(nu) * (std::fabs(nu) > 4 ? 0.8 : 1.0);  // (far off only if clearly so)
        if (v > best) best = v, at = nu;
      }
      const double middle = at;
      best = -1;
      for (double nu = middle - 0.5; nu <= middle + 0.501; nu += 0.1) {
        const double v = fits(nu);
        if (v > best) best = v, at = nu;
      }
      t.leftover = at;
      t.leftoverOf = t.offsetHz;
    }
    {
      // (A turn a frame, multiplied up: sines for each would cost more.)
      const std::complex<double> step = std::polar(1.0, -2.0 * kPi * t.leftover * dt);
      std::complex<double> w(1, 0);
      for (int i = 0; i < n; ++i, w *= step) y[static_cast<std::size_t>(i)] *= w;
    }
    const int gap = std::max(1, static_cast<int>(std::lround(0.8 / kap)));  // frames that share a frame's noise
    // Does the phase go on from one mark to the next? (Most transmitters'
    // oscillators run on between them; of one that is keyed itself each mark
    // starts at a phase of its own, and the marks around say nothing of it.)
    {
      double along = 0, size = 0;
      int pairs = 0, last = -1000;
      std::complex<double> before = 0;
      for (int i = 0; i < n;) {
        if (on[static_cast<std::size_t>(i)] < 0.5) {
          ++i;
          continue;
        }
        const int from = i;
        std::complex<double> sum = 0;
        for (; i < n && on[static_cast<std::size_t>(i)] >= 0.5; ++i) sum += y[static_cast<std::size_t>(i)];
        if ((i - from) * every < 4) continue;
        if (from - last < 0.35 / dt) along += (sum * std::conj(before)).real() / std::sqrt(std::abs(sum) * std::abs(before)), size += std::sqrt(std::abs(sum) * std::abs(before)), ++pairs;
        before = sum;
        last = i;
      }
      if (pairs >= 3 && size > 0) t.carries += 0.02 * std::min(pairs, 10) / 10.0 * (along / size - t.carries);
    }
    if (t.carries < kCarries) return;  // judged by strength alone (toneLlr())
    const double obs = N0 / kap;  // a frame's noise, as if each stood alone
    const double u = (timingKnown ? unit() : 12.0) / every;
    const double toOn = 1.0 / (3.0 * u), toOff = 1.0 / (2.0 * u);
    constexpr double kLeak = 0.03;  // of a mark's power, what the filter lets into the space beside it
    std::vector<double> byPhase(static_cast<std::size_t>(n)), byPower(static_cast<std::size_t>(n)), better(static_cast<std::size_t>(n)), trust(static_cast<std::size_t>(n));
    // The carrier and how fast it changes; their covariance (of each part).
    struct State {
      std::complex<double> m, d;
      double a, b, c;  // var(m), cov(m, d), var(d)
    };
    std::vector<State> fw(static_cast<std::size_t>(n + 1)), bw(static_cast<std::size_t>(n + 1));
    double P = t.keyed;
    // The state `dt` later (a process whose strength and phase are smooth:
    // Matern 3/2, rate l).
    struct Step {
      double l = -1, dt = -1, f11 = 0, f12 = 0, f21 = 0, f22 = 0;
    };
    auto stepOf = [](double dt, double l) {
      const double e = std::exp(-l * dt);
      return Step{l, dt, e * (1 + l * dt), e * dt, -e * l * l * dt, e * (1 - l * dt)};
    };
    auto ahead = [&](const State& x, const Step& k) {
      const double l = k.l, f11 = k.f11, f12 = k.f12, f21 = k.f21, f22 = k.f22;
      State o;
      o.m = f11 * x.m + f12 * x.d;
      o.d = f21 * x.m + f22 * x.d;
      const double S1 = P, S2 = l * l * P;
      o.a = f11 * f11 * x.a + 2 * f11 * f12 * x.b + f12 * f12 * x.c + S1 - f11 * f11 * S1 - f12 * f12 * S2;
      o.b = f11 * f21 * x.a + (f11 * f22 + f12 * f21) * x.b + f12 * f22 * x.c - f11 * f21 * S1 - f12 * f22 * S2;
      o.c = f21 * f21 * x.a + 2 * f21 * f22 * x.b + f22 * f22 * x.c + S2 - f21 * f21 * S1 - f22 * f22 * S2;
      return o;
    };
    auto ratio = [&](const std::complex<double>& z, const std::complex<double>& m, double v) {
      const double off = N0 + kLeak * (std::norm(m) + v);
      return std::norm(z) / off + std::log(off / N0) - std::norm(z - m) / (N0 + v) - std::log1p(v / N0);
    };
    static const double holds[] = {0.12, 0.2, 0.33, 0.55, 0.9, 1.6};
    for (int pass = 0; pass < 2; ++pass) {
      double sw = 0, sp = 0;
      for (int i = 0; i < n; ++i) sw += on[static_cast<std::size_t>(i)], sp += on[static_cast<std::size_t>(i)] * std::norm(y[static_cast<std::size_t>(i)]);
      if (sw > 5) P = std::max(0.5 * N0, sp / sw - N0);
      // Forward (fw[i]: after frame i - 1) or backward (bw[i]: after frame i).
      auto run = [&](double hold, bool back, std::vector<State>& st) {
        const double l = 1.0 / hold;
        const Step one = stepOf(dt, l), far = stepOf(gap * dt, l);
        State x{0, 0, P, 0, l * l * P};
        double score = 0;
        st[static_cast<std::size_t>(back ? n : 0)] = x;
        for (int j = 0; j < n; ++j) {
          const int i = back ? n - 1 - j : j;
          const double w = on[static_cast<std::size_t>(i)];
          if (!back && j >= gap) {  // predicted from `gap` frames before; the insides of marks count
            const double inside = std::min({w, on[static_cast<std::size_t>(std::max(0, i - gap / 2))], on[static_cast<std::size_t>(std::min(n - 1, i + gap / 2))]});
            if (inside > 0.3) {
              const State q = ahead(st[static_cast<std::size_t>(i - gap + 1)], far);
              score += inside * (-std::norm(y[static_cast<std::size_t>(i)] - q.m) / (N0 + q.a) - std::log1p(q.a / N0));
            }
          }
          x = ahead(x, one);
          const double k = w / (x.a * w + obs), k1 = x.a * k, k2 = x.b * k;
          const std::complex<double> e = y[static_cast<std::size_t>(i)] - x.m;
          x.m += k1 * e;
          x.d += k2 * e;
          const double a0 = x.a, b0 = x.b;
          x.a -= k1 * a0;
          x.b -= k1 * b0;
          x.c -= k2 * b0;
          st[static_cast<std::size_t>(back ? i : i + 1)] = x;
        }
        return score;
      };
      if (afresh && pass == 0) {
        double best = -1e300;
        for (double h : holds) {
          const double v = run(h, false, fw);
          if (v > best) best = v, t.holdSeconds = h;
        }
      }
      const double hold = t.holdSeconds;
      run(hold, false, fw);
      run(hold, true, bw);
      const double l = 1.0 / hold, S2 = l * l * P;
      const Step far = stepOf(gap * dt, l);
      for (int i = 0; i < n; ++i) {
        // Predicted from both sides, the frames within `gap` left out.
        const int lo = i - gap + 1, hi = i + gap;
        const State none{0, 0, P, 0, S2};
        const State q1 = lo > 0 ? ahead(fw[static_cast<std::size_t>(lo)], far) : none;
        State q2 = hi < n ? ahead(bw[static_cast<std::size_t>(hi)], far) : none;
        q2.d = -q2.d, q2.b = -q2.b;  // (its time runs backward)
        // Together: their precisions added, what was known beforehand once.
        const double d1 = std::max(q1.a * q1.c - q1.b * q1.b, 1e-12 * P * S2), d2 = std::max(q2.a * q2.c - q2.b * q2.b, 1e-12 * P * S2);
        const double A = q1.c / d1 + q2.c / d2 - 1 / P, B = -q1.b / d1 - q2.b / d2, C = q1.a / d1 + q2.a / d2 - 1 / S2;
        const std::complex<double> r1 = (q1.c * q1.m - q1.b * q1.d) / d1 + (q2.c * q2.m - q2.b * q2.d) / d2;
        const std::complex<double> r2 = (q1.a * q1.d - q1.b * q1.m) / d1 + (q2.a * q2.d - q2.b * q2.m) / d2;
        const double det = std::max(A * C - B * B, 1e-12 / (P * S2));
        const std::complex<double> m = (C * r1 - B * r2) / det;
        const double v = std::clamp(C / det, 0.0, P);
        const std::complex<double>& z = y[static_cast<std::size_t>(i)];
        byPhase[static_cast<std::size_t>(i)] = std::clamp(ratio(z, m, v), -2 * kMaxLlr, 2 * kMaxLlr);
        const double si = level[static_cast<std::size_t>(i)] / N0;
        byPower[static_cast<std::size_t>(i)] = std::clamp(-si + logI0(2.0 * std::sqrt(si * std::norm(z) / N0)), -2 * kMaxLlr, 2 * kMaxLlr);
        // How much likelier a mark's frame is as the one than as the other.
        better[static_cast<std::size_t>(i)] = on[static_cast<std::size_t>(i)] * kap *
            std::clamp(-std::norm(z - m) / (N0 + v) - std::log1p(v / N0) + std::norm(z) / N0 + si - logI0(2.0 * std::sqrt(si * std::norm(z) / N0)), -20.0, 20.0);
      }
      // Is the phase to be trusted here? Over the marks of about half a
      // second either side: which explains them better.
      {
        const double g = std::exp(-1.0 / (0.4 / dt));
        double sum = 0;
        for (int i = 0; i < n; ++i) {
          trust[static_cast<std::size_t>(i)] = sum = g * sum + better[static_cast<std::size_t>(i)];
        }
        sum = 0;
        for (int i = n - 1; i >= 0; --i) {
          trust[static_cast<std::size_t>(i)] += g * sum;
          sum = g * sum + better[static_cast<std::size_t>(i)];
        }
      }
      for (int i = 0; i < n; ++i) {
        const double odds = std::clamp(trust[static_cast<std::size_t>(i)] + 2.0, -6.9, 6.9);
        const double w1 = -std::log1p(std::exp(-odds)), w2 = -std::log1p(std::exp(odds));
        const double x1 = byPhase[static_cast<std::size_t>(i)] + w1, x2 = byPower[static_cast<std::size_t>(i)] + w2, top = std::max(x1, x2);
        llr[static_cast<std::size_t>(i)] = std::clamp(top + std::log1p(std::exp(std::min(x1, x2) - top)), -kMaxLlr, kMaxLlr);
      }
      // Which frames are key-down: a chain of two states over the frames.
      std::vector<double> fa(static_cast<std::size_t>(n)), fb(static_cast<std::size_t>(n));
      double p = 0.4;
      for (int i = 0; i < n; ++i) {
        p = p * (1 - toOff) + (1 - p) * toOn;
        const double e = std::exp(kap * llr[static_cast<std::size_t>(i)]);
        p = p * e / (p * e + 1 - p);
        fa[static_cast<std::size_t>(i)] = p;
      }
      double b1 = 1, b0 = 1;
      for (int i = n - 1; i >= 0; --i) {
        const double x1 = fa[static_cast<std::size_t>(i)] * b1, x0 = (1 - fa[static_cast<std::size_t>(i)]) * b0;
        on[static_cast<std::size_t>(i)] = x1 / (x1 + x0);
        const double e = std::exp(kap * llr[static_cast<std::size_t>(i)]);
        const double n1 = (1 - toOff) * e * b1 + toOff * b0, n0 = toOn * e * b1 + (1 - toOn) * b0;
        const double sum = n1 + n0;
        b1 = n1 / sum, b0 = n0 / sum;
      }
    }
    // Back to every frame, between the steps in a straight line.
    t.tracked.resize(first.size());
    for (std::size_t i = 0; i < first.size(); ++i) {
      const double x = (static_cast<double>(i) - 0.5 * (every - 1)) / every;
      const int k = std::clamp(static_cast<int>(std::floor(x)), 0, n - 1), k1 = std::min(n - 1, k + 1);
      const double w = std::clamp(x - k, 0.0, 1.0);
      t.tracked[i] = static_cast<float>((1 - w) * llr[static_cast<std::size_t>(k)] + w * llr[static_cast<std::size_t>(k1)]);
    }
  }

  // The keyed power near each frame: the keyed power of the frames likely
  // key-down within about five units either side, drawn toward the window's
  // level where there are few; then once more with each frame judged against
  // the level near it. Kept for the frames decided before the next fit.
  void localLevels(Tone& t, const std::vector<float>& p, const std::vector<float>& on, int64_t a) {
    const int n = static_cast<int>(p.size());
    const int h = std::max(30, static_cast<int>(std::lround(5.0 * unit())));
    const double prior = 2.0;  // frames' worth of the window's level
    std::vector<double> kl(static_cast<std::size_t>(n), t.keyed), w(on.begin(), on.end());
    std::vector<double> cw(static_cast<std::size_t>(n + 1)), cx(static_cast<std::size_t>(n + 1));
    const double logit = std::log(t.on / (1 - t.on));
    for (int it = 0; it < 2; ++it) {
      if (it > 0)
        for (int i = 0; i < n; ++i) {
          const double s = kl[static_cast<std::size_t>(i)] / t.noise, xn = p[static_cast<std::size_t>(i)] / t.noise;
          const double l = -s + logI0(2.0 * std::sqrt(s * xn));
          w[static_cast<std::size_t>(i)] = 1.0 / (1.0 + std::exp(-std::clamp(l + logit, -30.0, 30.0)));
        }
      cw[0] = cx[0] = 0;
      for (int i = 0; i < n; ++i) {
        cw[static_cast<std::size_t>(i + 1)] = cw[static_cast<std::size_t>(i)] + w[static_cast<std::size_t>(i)];
        cx[static_cast<std::size_t>(i + 1)] =
            cx[static_cast<std::size_t>(i)] + w[static_cast<std::size_t>(i)] * std::max(0.0, p[static_cast<std::size_t>(i)] - t.noise);
      }
      for (int i = 0; i < n; ++i) {
        const int lo = std::max(0, i - h), hi = std::min(n, i + h + 1);
        const double k = (cx[static_cast<std::size_t>(hi)] - cx[static_cast<std::size_t>(lo)] + prior * t.keyed) /
                         (cw[static_cast<std::size_t>(hi)] - cw[static_cast<std::size_t>(lo)] + prior);
        kl[static_cast<std::size_t>(i)] = std::max(0.05 * t.noise, k);
      }
    }
    t.localFrom = a;
    t.local.assign(kl.begin(), kl.end());
  }

  // EM for the mixture on every kFitStride-th frame; returns its
  // log-likelihood there.
  static double em(const std::vector<float>& p, Mix& v, int iterations) {
    double ll = 0;
    for (int it = 0; it < iterations; ++it) {
      double lw[kLevels + 1], s[kLevels + 1] = {}, rs[kLevels + 1] = {};
      for (int k = 0; k <= kLevels; ++k) lw[k] = std::log(std::max(v.w[k], 1e-6));
      for (int k = 1; k <= kLevels; ++k) {
        s[k] = std::max(v.keyed[k - 1] / v.noise, 1e-3);
        rs[k] = 2.0 * std::sqrt(s[k]);
      }
      const double noise = v.noise, logNoise = std::log(noise);
      double sr[kLevels + 1] = {}, srx[kLevels + 1] = {};
      ll = 0;
      double n = 0;
      for (std::size_t i = 0; i < p.size(); i += kFitStride) {
        const double x = p[i], xn = x / noise, rx = std::sqrt(xn);
        double l[kLevels + 1];
        l[0] = lw[0];
        double m = l[0];
        for (int k = 1; k <= kLevels; ++k) {
          l[k] = lw[k] - s[k] + logI0(rs[k] * rx);  // 2 sqrt(s xn)
          m = std::max(m, l[k]);
        }
        // The responsibilities from the same exponentials as the sum.
        double e[kLevels + 1], sum = 0;
        for (int k = 0; k <= kLevels; ++k) sum += (e[k] = std::exp(l[k] - m));
        ll += m + std::log(sum) - logNoise - xn;
        const double inv = 1.0 / sum;
        for (int k = 0; k <= kLevels; ++k) {
          const double r = e[k] * inv;
          sr[k] += r;
          srx[k] += r * x;
        }
        n += 1;
      }
      for (int k = 0; k <= kLevels; ++k) v.w[k] = std::clamp(sr[k] / n, 0.005, 0.97);
      if (sr[0] > 1) v.noise = std::max(1e-20, srx[0] / sr[0]);
      for (int k = 1; k <= kLevels; ++k)
        if (sr[k] > 0.5) v.keyed[k - 1] = std::max(0.05 * v.noise, srx[k] / sr[k] - v.noise);
    }
    return ll;
  }

  // Each frame's probability of key-down under the mixture.
  static void posteriors(const std::vector<float>& p, const Mix& v, std::vector<float>& on) {
    double lw[kLevels + 1], s[kLevels + 1] = {}, rs[kLevels + 1] = {};
    for (int k = 0; k <= kLevels; ++k) lw[k] = std::log(std::max(v.w[k], 1e-6));
    for (int k = 1; k <= kLevels; ++k) {
      s[k] = std::max(v.keyed[k - 1] / v.noise, 1e-3);
      rs[k] = 2.0 * std::sqrt(s[k]);
    }
    on.resize(p.size());
    for (std::size_t i = 0; i < p.size(); ++i) {
      const double rx = std::sqrt(p[i] / v.noise);
      double l[kLevels + 1];
      l[0] = lw[0];
      double m = l[0];
      for (int k = 1; k <= kLevels; ++k) {
        l[k] = lw[k] - s[k] + logI0(rs[k] * rx);
        m = std::max(m, l[k]);
      }
      double sum = 0;
      for (int k = 0; k <= kLevels; ++k) sum += std::exp(l[k] - m);
      on[i] = static_cast<float>(1.0 - std::exp(l[0] - m) / sum);
    }
  }

  // With the window's keyed level, or (frame >= 0) the level near the frame.
  double toneLlr(const Tone& t, float p, int64_t frame = -1) const {
    if (!t.present) return 0.0;
    if (frame >= t.localFrom && frame - t.localFrom < static_cast<int64_t>(t.tracked.size()))
      return t.tracked[static_cast<std::size_t>(frame - t.localFrom)];
    double k = t.keyed;
    if (frame >= t.localFrom && frame - t.localFrom < static_cast<int64_t>(t.local.size()))
      k = t.local[static_cast<std::size_t>(frame - t.localFrom)];
    const double s = k / t.noise, xn = p / t.noise;
    return std::clamp(-s + logI0(2.0 * std::sqrt(s * xn)), -kMaxLlr, kMaxLlr);
  }

  // ---------------------------------------------------------------- speed
  // How well a stretch fits as Morse at one speed: the best way of cutting it
  // into dots, dashes and the spaces between (not yet bound to the alphabet),
  // scored as step() scores the pieces, over nothing but noise.
  struct Fit {
    double unit = 0, gain = -1e30;
    double dot = 0, dash = 0, ies = 0;  // the lengths found (frames)
    int marks = 0, dots = 0, inner = 0, outer = 0;  // marks (of them dots), spaces inside characters and between
    double other = 0;  // the gain of the best clearly different speed (0: nothing but noise)
    // The unit from the lengths found (the filter lengthens marks and
    // shortens spaces by the same amount), near the one fitted.
    double speed() const { return dot > 0 && ies > 0 ? std::clamp(0.5 * (dot + ies), 0.85 * unit, 1.18 * unit) : unit; }
    double smear() const { return dot > 0 && ies > 0 ? std::max(0.0, 0.5 * (dot - ies)) : 0.0; }
  };
  // The best of some twenty speeds.
  Fit bestFit(const std::vector<float>& e) const {
    const double least = 1.2 / cfg.maxWpm / frameSeconds, most = 1.2 / cfg.minWpm / frameSeconds;
    std::vector<Fit> fits;
    for (double u = least; u <= most * 1.001; u *= 1.12) fits.push_back(morseFit(e, u, false));
    std::size_t top = 0;
    for (std::size_t i = 1; i < fits.size(); ++i)
      if (fits[i].gain > fits[top].gain) top = i;
    Fit best = morseFit(e, fits[top].unit, true);
    best.gain = fits[top].gain;
    for (const Fit& f : fits)
      if (f.unit > 1.3 * fits[top].unit || f.unit < fits[top].unit / 1.3) best.other = std::max(best.other, f.gain);
    return best;
  }
  // `e`: the evidence for key-down summed up to each frame (n + 1 values).
  // Over every length a piece may have (their likelihoods added up): the gain.
  // With `lengths`, instead the best single way of cutting it, for them.
  // As other keying, to compare with: kData, random bits of one length
  // (half of the runs one bit long, a quarter two, and so on: a data signal's
  // tone); kFree, any lengths at all (fading, noise on a carrier).
  enum class Keying { Morse, Data, Free };
  static Fit morseFit(const std::vector<float>& e, double u, bool lengths, Keying as = Keying::Morse) {
    const double beta = lengths ? kPieceBonus : 0.0;
    Fit r;
    r.unit = u;
    const int q = std::max(1, static_cast<int>(u / 6.0));  // about six steps a unit
    const int N = static_cast<int>(e.size() - 1) / q;
    auto density = [&](double d, double m, double s) {
      const double z = std::log(d / m) / s;
      return -0.5 * z * z - std::log(d * s * 2.5066283);
    };
    auto add = [](double x, double y) { return std::max(x, y) + std::log1p(std::exp(-std::fabs(x - y))); };
    const int m0 = std::max(1, static_cast<int>(0.45 * u / q)), m1 = std::max(m0 + 1, static_cast<int>((as == Keying::Morse ? 5.2 : 9.0) * u / q) + 1);
    const int s0 = std::max(1, static_cast<int>(0.4 * u / q)), s1 = std::max(s0 + 1, static_cast<int>(13.0 * u / q) + 1);
    std::vector<float> lm(static_cast<std::size_t>(m1 + 1), kNeg), ls(static_cast<std::size_t>(s1 + 1), kNeg);
    if (as == Keying::Morse) {
      for (int d = m0; d <= m1; ++d)
        lm[static_cast<std::size_t>(d)] = static_cast<float>(beta + add(std::log(0.5) + density(d * q, u, 0.28), std::log(0.5) + density(d * q, 3.1 * u, 0.22)));
      for (int d = s0; d <= s1; ++d)
        ls[static_cast<std::size_t>(d)] = static_cast<float>(
            beta + add(std::log(0.62) + density(d * q, u, 0.32), add(std::log(0.28) + density(d * q, 3.1 * u, 0.3), std::log(0.1) + density(d * q, 7.0 * u, 0.35))));
    } else {
      auto other = [&](double d) {
        if (as == Keying::Free) return -std::log(d * std::log(30.0));  // evenly over the logarithm of the length
        double v = kNeg;
        for (int k = 1; k <= 12; ++k) v = add(v, -0.693147 * k + density(d, k * u, 0.28 / std::sqrt(k)));
        return v;
      };
      for (int d = m0; d <= m1; ++d) lm[static_cast<std::size_t>(d)] = static_cast<float>(other(d * q));
      for (int d = s0; d <= s1; ++d) ls[static_cast<std::size_t>(d)] = static_cast<float>(other(d * q));
    }
    std::vector<float> M(static_cast<std::size_t>(N + 1), kNeg), G(M), P(M), S(M), E(M);
    std::vector<int> bm, bg;
    std::vector<char> fromP, pFromM;
    if (lengths) bm.assign(static_cast<std::size_t>(N + 1), 0), bg = bm, fromP.assign(static_cast<std::size_t>(N + 1), 1), pFromM.assign(static_cast<std::size_t>(N + 1), 0);
    for (int k = 0; k <= N; ++k) E[static_cast<std::size_t>(k)] = e[static_cast<std::size_t>(k * q)];
    // The likelihoods of `v` added up (those within 5 of the best; in logarithms).
    std::vector<float> v(static_cast<std::size_t>(std::max(m1, s1) + 1));
    auto all = [&](int d0, int d1, float best) {
      if (lengths || best <= kNeg / 2) return best;
      float sum = 0;
      for (int d = d0; d <= d1; ++d)
        if (v[static_cast<std::size_t>(d)] > best - 5.0f) sum += std::exp(v[static_cast<std::size_t>(d)] - best);
      return best + std::log(sum) + static_cast<float>(std::log(q));  // (each step stands for q lengths)
    };
    const float stay = static_cast<float>(-q / 400.0), leave = static_cast<float>(std::log(1.0 / 400.0)), enter = static_cast<float>(std::log(0.03));
    P[0] = 0;
    S[0] = 0;
    for (int k = 1; k <= N; ++k) {
      float best = kNeg;
      int bd = 0;
      const float ek = E[static_cast<std::size_t>(k)];
      for (int d = m0; d <= std::min(m1, k); ++d) {
        const float x = v[static_cast<std::size_t>(d)] = S[static_cast<std::size_t>(k - d)] - E[static_cast<std::size_t>(k - d)] + lm[static_cast<std::size_t>(d)];
        if (x > best) best = x, bd = d;
      }
      M[static_cast<std::size_t>(k)] = all(m0, std::min(m1, k), best) + ek;
      if (lengths) bm[static_cast<std::size_t>(k)] = bd;
      best = kNeg, bd = 0;
      for (int d = s0; d <= std::min(s1, k); ++d) {
        const float x = v[static_cast<std::size_t>(d)] = M[static_cast<std::size_t>(k - d)] + E[static_cast<std::size_t>(k - d)] + ls[static_cast<std::size_t>(d)];
        if (x > best) best = x, bd = d;
      }
      G[static_cast<std::size_t>(k)] = all(s0, std::min(s1, k), best) - ek;
      if (lengths) bg[static_cast<std::size_t>(k)] = bd;
      const float on = P[static_cast<std::size_t>(k - 1)] + stay, in = M[static_cast<std::size_t>(k - 1)] + enter;
      P[static_cast<std::size_t>(k)] = std::max(on, in) - (ek - E[static_cast<std::size_t>(k - 1)]);
      if (lengths) pFromM[static_cast<std::size_t>(k)] = in > on;
      S[static_cast<std::size_t>(k)] = std::max(G[static_cast<std::size_t>(k)], P[static_cast<std::size_t>(k)] + leave);
      if (lengths) fromP[static_cast<std::size_t>(k)] = P[static_cast<std::size_t>(k)] + leave > G[static_cast<std::size_t>(k)];
    }
    const double none = -E[static_cast<std::size_t>(N)] + E[0] - N * q / 400.0;
    char state = 'P';
    float end = P[static_cast<std::size_t>(N)];
    if (M[static_cast<std::size_t>(N)] > end) end = M[static_cast<std::size_t>(N)], state = 'M';
    if (G[static_cast<std::size_t>(N)] > end) end = G[static_cast<std::size_t>(N)], state = 'G';
    r.gain = end - none;
    if (!lengths) return r;
    double sDot = 0, sDash = 0, sIes = 0;
    int nDot = 0, nDash = 0, nIes = 0;
    for (int k = N, guard = 0; k > 0 && guard < 100000; ++guard) {
      if (state == 'P') {
        if (pFromM[static_cast<std::size_t>(k)]) state = 'M';
        --k;
      } else if (state == 'G') {
        const int d = bg[static_cast<std::size_t>(k)];
        if (d <= 0) break;
        if (d * q < 1.75 * u) sIes += std::log(d * q), ++nIes;
        else ++r.outer;
        k -= d;
        state = 'M';
      } else {
        const int d = bm[static_cast<std::size_t>(k)];
        if (d <= 0) break;
        if (d * q < 1.75 * u) sDot += std::log(d * q), ++nDot;
        else sDash += std::log(d * q), ++nDash;
        k -= d;
        state = fromP[static_cast<std::size_t>(k)] ? 'P' : 'G';
      }
    }
    r.marks = nDot + nDash;
    r.dots = nDot;
    r.inner = nIes;
    if (nDot >= 2) r.dot = std::exp(sDot / nDot);
    if (nDash >= 2) r.dash = std::exp(sDash / nDash);
    if (nIes >= 3) r.ies = std::exp(sIes / nIes);
    return r;
  }

  // The evidence for key-down summed up over the frames [a, b).
  std::vector<float> evidence(int64_t a, int64_t b) {
    std::vector<float> e(static_cast<std::size_t>(b - a + 1), 0.0f);
    double c = 0;
    for (int64_t f = a; f < b; ++f) {
      const Frame& fr = frameAt(f);
      double l = fr.llr;  // (as decided)
      if (f >= frameV) {
        l = toneLlr(tones[0], fr.p[0], f);
        if (fsk) l -= toneLlr(tones[1], fr.p[1], f);
      }
      c += 0.5 * kEvidence * kappa * l;
      e[static_cast<std::size_t>(f - a + 1)] = static_cast<float>(c);
    }
    return e;
  }

  // The speed: of some twenty, the one at which the last seconds fit best as
  // Morse (cutting the frames into marks by their signs, as before, noise
  // broke the dashes and the speed came out too fast).
  int speedTurn = 0;
  // How much better the keying so far fits Morse than other keying (natural
  // logarithm of the likelihoods' ratio; some 30 a ten seconds of clear Morse),
  // and the marks and spaces it counts on.
  double morse = 0;
  double over = 0;                                   // what its limit of 300 kept off
  std::deque<std::pair<int64_t, double>> gained;     // (frame, how much) of the last 12 s
  static constexpr double kLatelySeconds = 12.0;
  std::uint64_t looks = 0;
  double lastLook = 0;
  double readTo = 0;
  double dots = 0, dashes = 0, inner = 0, outer = 0;  // marks of one unit and three; spaces inside characters and between
  int64_t weighedTo = -1;
  void checkSpeed() {
    if (!tones[0].present) return;
    ++speedTurn;
    if (speedTurn % (timingKnown ? kSpeedTurns : 2) != 0) return;
    // (Not across a turn: it may be another station's since.)
    const int64_t b = frameFront, a = std::max({firstFrame, lastTurn, b - 1500});
    if (b - a < 300) return;
    const std::vector<float> e = evidence(a, b);
    const Fit best = bestFit(e);
    ++looks;
    lastLook = 0;
    if (best.marks >= 4) {
      double against = std::max(best.other, morseFit(e, best.unit, false, Keying::Free).gain);
      for (double k : {0.8, 0.9, 1.0, 1.12, 1.25}) against = std::max(against, morseFit(e, k * best.unit, false, Keying::Data).gain);
      // (Only what is new since the last look counts: the stretches overlap.)
      const double fresh = std::clamp(static_cast<double>(b - std::max(a, weighedTo)) / static_cast<double>(b - a), 0.0, 1.0);
      // (What spoke against it is forgotten in half a minute: a station may
      // come where something else was.)
      if (morse < 0) morse *= std::exp(-fresh * static_cast<double>(b - a) * frameSeconds / 30.0);
      const double more = lastLook = fresh * (best.gain - against);
      over += std::max(0.0, morse + more - 300.0);
      morse = std::clamp(morse + more, -60.0, 300.0);
      gained.emplace_back(b, more);
      while (!gained.empty() && static_cast<double>(b - gained.front().first) * frameSeconds > kLatelySeconds) gained.pop_front();
      dots += fresh * best.dots, dashes += fresh * (best.marks - best.dots), inner += fresh * best.inner, outer += fresh * best.outer;
      weighedTo = b;
    }
    if (best.marks < 6 || best.gain < 10.0 || best.gain - best.other < 3.0) return;
    const double u = best.speed();
    if (timingKnown) {
      const double r = u / unit();
      if (r < kOtherSpeed && r > 1.0 / kOtherSpeed) {
        disagree = 0;
        return;
      }
      // Another speed explains the last seconds better: how much better than
      // the one in use?
      if (best.gain - morseFit(e, unit(), false).gain < 8.0 || ++disagree < 2) return;
    }
    const double dot = best.dot, dash = best.dash, ies = best.ies, smear = best.smear();
    setUnit(u, dot, dash, ies, smear);
    keepTimingSane();
    tables();
    disagree = 0;
    followSpeed();
  }

  // The detection filter follows the speed (about 0.75 / dot).
  void followSpeed() {
    const double want = std::clamp(kCutoff / (unit() * frameSeconds), 6.0, 50.0);
    if (std::fabs(want / cutoff - 1.0) > 0.3) {
      setCutoff(want);
      recompute();
    }
  }

  // ---------------------------------------------------------------- turns
  // The wide series' levels over [a, b): a threshold between its noise and
  // its keyed power, 0 if the keying is not 6 dB clear of the noise.
  double wideThreshold(int64_t a, int64_t b) {
    std::vector<float> v;
    for (int64_t f = a; f < b; ++f) v.push_back(frameAt(f).pw);
    if (v.size() < 100) return 0;
    std::sort(v.begin(), v.end());
    const double noise = v[v.size() / 5], keyed = v[v.size() * 19 / 20];
    if (noise <= 0 || keyed < 4.0 * noise) return 0;
    return std::sqrt(noise * keyed);
  }

  // A turn ahead: keying (3 frames over the threshold) after at least a
  // second without, in the frames not yet decided. Kept in pendingTurn.
  void findTurn() {
    if (!timingKnown || fsk || pendingTurn >= 0) return;
    const int64_t a = std::max(firstFrame, frameV - kBack);
    const double thr = wideThreshold(a, frameFront);
    if (thr <= 0) return;
    int64_t lastMark = -1;  // the last frame of keying seen
    for (int64_t f = a; f + 2 < frameFront; ++f) {
      const bool mark = frameAt(f).pw > thr && frameAt(f + 1).pw > thr && frameAt(f + 2).pw > thr;
      if (!mark) continue;
      // (After keying: at a stream's start the timing was just learnt from
      // this keying. A stretch after a pause opens with a turn.)
      const bool afterSilence = lastMark >= 0 && f - lastMark >= kTurnSilence;
      const bool opening = resumed && lastMark < 0 && a == firstFrame;
      if ((afterSilence || opening) && f >= frameV && f > lastTurn) {
        pendingTurn = f;
        resumed = false;
        return;
      }
      if (opening) resumed = false;  // (its first keying decided already)
      lastMark = f + 2;
    }
  }

  // At a turn's first frame (the 3 s ahead of it known, nothing of it
  // decided yet): its speed from the wide series alone; much faster or
  // slower than the timing in use, and measured cleanly, it is taken at
  // once (another station). Otherwise the timing stays.
  void checkTurn(int64_t f) {
    pendingTurn = -1;
    lastTurn = f;
    const int64_t b = std::min(frameFront, f + kTurnLook);
    // Another station is rarely on the same tone: its own, the strongest
    // within searchHz of the tone in use over the turn (1 Hz steps, then the
    // peak interpolated), so that a detection filter narrowed for a slower
    // station does not leave it out.
    {
      const int64_t s0 = f * kFrameSamples, s1 = b * kFrameSamples;
      if (s1 - s0 > 500 && baseCount - s0 < kHistory) {
        const double own = tones[0].offsetHz;
        const int span = static_cast<int>(std::min(cfg.searchHz, searchHz));
        std::vector<double> pw(static_cast<std::size_t>(2 * span + 1));
        // Averaged over quarter-second Hann windows (about 4 Hz wide, as the
        // tone search's): one long transform's bins are too narrow for 1 Hz
        // steps, and a keyed tone's sidebands could win between them.
        constexpr int kSeg = 250;
        std::vector<double> win(kSeg);
        for (int i = 0; i < kSeg; ++i) win[static_cast<std::size_t>(i)] = 0.5 - 0.5 * std::cos(2.0 * kPi * i / kSeg);
        for (int k = -span; k <= span; ++k) {
          const double w = -2.0 * kPi * (own + k) / baseRate;
          double sum = 0;
          for (int64_t g = s0; g + kSeg <= s1; g += kSeg / 2) {
            double re = 0, im = 0;
            for (int i = 0; i < kSeg; ++i) {
              const cfloat a = base[static_cast<std::size_t>((g + i) & (kHistory - 1))];
              const double c = std::cos(w * i) * win[static_cast<std::size_t>(i)], s = std::sin(w * i) * win[static_cast<std::size_t>(i)];
              re += a.real() * c - a.imag() * s;
              im += a.real() * s + a.imag() * c;
            }
            sum += re * re + im * im;
          }
          pw[static_cast<std::size_t>(k + span)] = sum;
        }
        int best = span;
        for (int k = 0; k <= 2 * span; ++k)
          if (pw[static_cast<std::size_t>(k)] > pw[static_cast<std::size_t>(best)]) best = k;
        double peak = best - span;
        if (best > 0 && best < 2 * span) {
          const double l = pw[static_cast<std::size_t>(best - 1)], c = pw[static_cast<std::size_t>(best)], r = pw[static_cast<std::size_t>(best + 1)];
          const double den = l - 2 * c + r;
          if (den < 0) peak += std::clamp(0.5 * (l - r) / den, -0.5, 0.5);
        }
        // Only for a clearly stronger tone (twice the power at the one in
        // use) that is a tone at all: three times the median of the span.
        // (A turn found on noise, its seconds without keying, took the
        // loudest noise up to 150 Hz away, and the decoder stayed there,
        // deaf, for the rest of the emission: a net held through its pauses
        // lost all its text after the first answers, hfc_cw --net.) On 3 s
        // of noise the loudest bin stays under 2.3 times the median in 999
        // checks of 1000, yet it had twice the power of the tone in use in
        // one of five (simulated); a weak station stands about 5 times over.
        std::vector<double> sorted = pw;
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(span), sorted.end());
        const double median = sorted[static_cast<std::size_t>(span)];
        if (std::fabs(peak) >= 2.0 && pw[static_cast<std::size_t>(best)] > 2.0 * pw[static_cast<std::size_t>(span)] &&
            pw[static_cast<std::size_t>(best)] >= 3.0 * median) {
          tones[0].offsetHz = own + peak;
          recompute();
        }
      }
    }
    // Its speed: what fits these seconds best, seen through a filter open for
    // any speed; only one that explains them clearly better than the speed in
    // use is another station's.
    const double before = cutoff;
    if (cutoff < 30.0) {
      setCutoff(30.0);
      recompute();
    }
    const int64_t from = std::max(firstFrame, f - kBack);
    fitLevels(tones[0], 0, from, b);
    levelsAt = -1;
    bool taken = false;
    if (tones[0].present && b - f >= 200) {
      const std::vector<float> e = evidence(f, b);
      const Fit best = bestFit(e);
      const double u = best.speed(), r = u / unit();
      if (best.marks >= 5 && best.gain >= 10.0 && (r > kOtherSpeed || r < 1.0 / kOtherSpeed) && best.gain - morseFit(e, unit(), false).gain >= 6.0) {
        setUnit(u, best.dot, best.dash, best.ies, best.smear());
        keepTimingSane();
        tables();
        disagree = 0;
        taken = true;
      }
    }
    const double want = std::clamp(kCutoff / (unit() * frameSeconds), 6.0, 50.0);
    if (taken || before < 30.0) {
      setCutoff(taken ? want : before);
      recompute();
    }
  }

  // ---------------------------------------------------------------- FSK
  // Key-down runs with Morse's timing (frames): the unit from the shortest
  // common runs, then the shares near one unit (dots), two (Morse has
  // none), three (dashes) and five and more (none: a held key is no Morse).
  static bool morseMarks(std::vector<double> d) {
    if (d.size() < 15) return false;
    std::sort(d.begin(), d.end());
    const double u0 = d[d.size() * 3 / 10];
    std::vector<double> near;
    for (double x : d)
      if (x >= 0.6 * u0 && x <= 1.5 * u0) near.push_back(x);
    if (near.size() < 3) return false;
    const double u = near[near.size() / 2];
    int one = 0, two = 0, three = 0, many = 0;
    for (double x : d) {
      if (x < 0.6 * u) continue;
      if (x <= 1.5 * u) ++one;
      else if (x < 2.4 * u) ++two;
      else if (x <= 4.2 * u) ++three;
      else ++many;
    }
    const double n = static_cast<double>(d.size());
    return two <= 0.2 * n && many <= 0.06 * n && three >= 0.08 * n && one >= 0.2 * n;
  }

  // The strongest other keyed tone 60 to 450 Hz away (spectrum()): is it
  // the other half of Morse sent by frequency shift, or a much stronger
  // station whose key clicks and sidebands are all this emission is (a
  // contest station 85 Hz away at 51 dB made one, decoded as "E I E S")?
  // Morse by frequency shift found: is the key-down tone keyed with
  // Morse's timing (two lengths, the dash about three times the dot, next
  // to nothing at two units or five and more)? Two tones of random data (an
  // FSK modem) also alternate element by element, with runs of 1, 2, 3, 4...
  // units: no text of theirs may pass on this evidence (vouched()).
  void fskTiming() {
    const int64_t b = frameFront, a = std::max(firstFrame, b - 400);
    if (b - a < 200) return;
    std::vector<double> x, y;
    for (int64_t f = a; f < b; ++f) {
      x.push_back(std::log(frameAt(f).p[0] + 1e-30));
      y.push_back(std::log(frameAt(f).p[1] + 1e-30));
    }
    auto middle = [](std::vector<double> v) {
      const std::size_t lo = v.size() / 10, hi = v.size() * 9 / 10;
      std::nth_element(v.begin(), v.begin() + static_cast<long>(lo), v.end());
      const double l = v[lo];
      std::nth_element(v.begin(), v.begin() + static_cast<long>(hi), v.end());
      return 0.5 * (l + v[hi]);
    };
    const double midX = middle(x), midY = middle(y);
    int run = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
      if (x[i] > midX && y[i] <= midY) {
        ++run;
        continue;
      }
      if (run >= 3) runsDown.push_back(run);
      run = 0;
    }
    if (runsDown.size() > 200) runsDown.erase(runsDown.begin(), runsDown.end() - 200);
    fskMorse = morseMarks(runsDown);
  }

  void checkFsk() {
    if (!locked) return;
    if (fsk) {
      fskTiming();
      return;
    }
    if (partner == 0) {
      shadow = false;
      return;
    }
    // Correlate the two tones' log powers over the last 4 s of frames.
    const int64_t b = frameFront, a = std::max(firstFrame, b - 800);
    if (b - a < 300) return;
    ++partnerChecks;
    Tone other;
    other.offsetHz = partner;
    std::vector<double> x, y;
    double px = 0, py = 0;
    for (int64_t f = a; f < b; ++f) {
      const double p0 = frameAt(f).p[0], p1 = framePower(other, f);
      px += p0, py += p1;
      x.push_back(std::log(p0 + 1e-30));
      y.push_back(std::log(p1 + 1e-30));
    }
    double mx = 0, my = 0;
    for (std::size_t i = 0; i < x.size(); ++i) mx += x[i], my += y[i];
    mx /= x.size(), my /= y.size();
    {
      double sxy = 0, sxx = 0, syy = 0;
      for (std::size_t i = 0; i < x.size(); ++i) {
        sxy += (x[i] - mx) * (y[i] - my);
        sxx += (x[i] - mx) * (x[i] - mx);
        syy += (y[i] - my) * (y[i] - my);
      }
      const double r0 = sxy / std::sqrt(std::max(sxx * syy, 1e-30));
      // Keyed in step with a station at least 6 dB stronger: its shadow.
      shadow = r0 > 0.55 && py >= 4.0 * px;
      if (shadow || !cfg.fsk) return;
    }
    // Correlated element by element: each tone less its average over about
    // three units. Two stations taking turns on nearby frequencies (a
    // contest, a net) are also anti-correlated over seconds, but within a
    // transmission one keys while the other's frequency holds only noise;
    // Morse by frequency shift swaps tones at every element.
    const int w = std::max(15, static_cast<int>(std::lround(1.5 * unit())));
    auto highpass = [w](const std::vector<double>& v) {
      const int n = static_cast<int>(v.size());
      std::vector<double> c(static_cast<std::size_t>(n + 1), 0.0), h(static_cast<std::size_t>(n));
      for (int i = 0; i < n; ++i) c[static_cast<std::size_t>(i + 1)] = c[static_cast<std::size_t>(i)] + v[static_cast<std::size_t>(i)];
      for (int i = 0; i < n; ++i) {
        const int lo = std::max(0, i - w), hi = std::min(n, i + w + 1);
        h[static_cast<std::size_t>(i)] = v[static_cast<std::size_t>(i)] - (c[static_cast<std::size_t>(hi)] - c[static_cast<std::size_t>(lo)]) / (hi - lo);
      }
      return h;
    };
    const auto hx = highpass(x), hy = highpass(y);
    double sxy = 0, sxx = 0, syy = 0;
    for (std::size_t i = 0; i < x.size(); ++i) {
      sxy += hx[i] * hy[i];
      sxx += hx[i] * hx[i];
      syy += hy[i] * hy[i];
    }
    const double r = sxy / std::sqrt(std::max(sxx * syy, 1e-30));
    fskLikely = r <= -0.5;
    if (!fskLikely) return;
    // Key-up tone: the one that holds beyond a dash (word spaces, pauses);
    // the key-down tone never does (a dash is three units). Runs of each
    // tone being the stronger, longer than 4.5 units (0.3 s while the speed
    // is not known); undecided until one side has more of them.
    const double longRun = timingKnown ? 4.5 * unit() : 0.3 / frameSeconds;
    // Only runs where one tone is clearly up and the other clearly down
    // count (each against the middle, in the log, of its own low and high
    // levels over the window): the key-down tone's dashes in a row (the
    // figure 0 is five) merge in the detection filter, but the key-up tone
    // rises between them; noise before or after the signal is neither.
    auto middle = [](std::vector<double> v) {
      const std::size_t lo = v.size() / 10, hi = v.size() * 9 / 10;
      std::nth_element(v.begin(), v.begin() + static_cast<long>(lo), v.end());
      const double a = v[lo];
      std::nth_element(v.begin(), v.begin() + static_cast<long>(hi), v.end());
      return 0.5 * (a + v[hi]);
    };
    const double midX = middle(x), midY = middle(y);
    int longX = 0, longY = 0, run = 0;
    int side = 0;
    std::vector<double> runsX, runsY;  // every clean run of each, for the timing test below
    auto endRun = [&] {
      if (side == 0) return;
      if (run > longRun) (side > 0 ? longX : longY)++;
      if (run >= 3) (side > 0 ? runsX : runsY).push_back(run);
    };
    for (std::size_t i = 0; i < x.size(); ++i) {
      const bool xUp = x[i] > midX, yUp = y[i] > midY;
      const int sgn = xUp && !yUp ? 1 : yUp && !xUp ? -1 : 0;
      if (sgn == side && sgn != 0) {
        ++run;
        continue;
      }
      endRun();
      side = sgn;
      run = sgn != 0 ? 1 : 0;
    }
    endRun();
    runsOwn.insert(runsOwn.end(), runsX.begin(), runsX.end());
    runsOther.insert(runsOther.end(), runsY.begin(), runsY.end());
    if (runsOwn.size() > 200) runsOwn.erase(runsOwn.begin(), runsOwn.end() - 200);
    if (runsOther.size() > 200) runsOther.erase(runsOther.begin(), runsOther.end() - 200);
    // Added up over the checks (a few seconds hold one word space or none).
    longOwnSum += longX;
    longOtherSum += longY;
    longX = longOwnSum;
    longY = longOtherSum;
    if (std::max(longX, longY) < 2 || std::max(longX, longY) < 3 * std::min(longX, longY)) return;
    // (Whether the key-down tone is keyed with Morse's timing is judged
    // from here on: fskTiming().)
    runsDown = longX > longY ? runsOther : runsOwn;
    fskMorse = morseMarks(runsDown);
    fsk = true;
    tones[1] = other;
    if (longX > longY) {
      // The emission's own tone is the key-up one: swap, so [0] is key down.
      std::swap(tones[0], tones[1]);
      ownIsSpace = true;
    }
    for (auto& t : tones) t.tapsCutoff = 0;
    // The emission's own tone is the key-up one, and nothing has been read
    // out yet in this stretch (readPath held it): what was decided with it
    // taken for key down is decided again with both tones (as far back as
    // the audio kept allows).
    if (ownIsSpace && committed < firstFrame) {
      const int64_t back = std::max(firstFrame, frameV - 1200);
      for (int64_t f = back; f < frameFront; ++f) computeFrame(f);
      for (auto& t : tones) t.fitted = false;
      levelsAt = -1;
      restartAt(back);
    } else {
      recompute();
    }
  }

  // ---------------------------------------------------------------- the search
  float& sM(int64_t f, int n) { return scM[static_cast<std::size_t>((f & (kScoreRing - 1)) * nn + n)]; }
  float& sE(int64_t f, int n) { return scE[static_cast<std::size_t>((f & (kScoreRing - 1)) * nn + n)]; }
  unsigned short& pM(int64_t f, int n) { return bpM[static_cast<std::size_t>((f & (kRing - 1)) * nn + n)]; }
  unsigned short& pE(int64_t f, int n) { return bpE[static_cast<std::size_t>((f & (kRing - 1)) * nn + n)]; }
  float& s1(std::vector<float>& v, int64_t f) { return v[static_cast<std::size_t>(f & (kScoreRing - 1))]; }
  template <class T>
  T& r1(std::vector<T>& v, int64_t f) {
    return v[static_cast<std::size_t>(f & (kRing - 1))];
  }
  double& cumAt(int64_t f) { return cum[static_cast<std::size_t>(f & (kRing - 1))]; }

  // A new stretch starts at frame frameFront (stream start, or after pause()).
  void startStretch() { restartAt(frameFront); }

  // The search starts afresh at frame `f` (frames from there on are decided
  // again; those before are forgotten).
  void restartAt(int64_t f) {
    firstFrame = f;
    frameV = f;
    const int64_t v = firstFrame - 1;  // a virtual frame before: in a pause
    for (int n = 0; n < nn; ++n) sM(v, n) = kNeg, sE(v, n) = kNeg;
    s1(scCharEnd, v) = kNeg;
    s1(scG, v) = kNeg;
    s1(scK, v) = kNeg;
    s1(scP, v) = 0;
    s1(scStart, v) = logQ;
    r1(pEntry, v) = v;
    r1(pNode, v) = -1;
    r1(startFromP, v) = 1;
    cumAt(v) = 0;
    committed = std::max(committed, v);
    levelsAt = speedAt = readAt = -1;
  }

  void decideFrame(int64_t f, bool final) {
    // Levels (every few frames, over the frames around this one).
    if (levelsAt < 0 || f - levelsAt >= kLevelsEvery) {
      const int64_t a = std::max(firstFrame, f - kBack), b = std::min(frameFront, f + kLookahead);
      fitLevels(tones[0], 0, a, b);
      if (fsk) fitLevels(tones[1], 1, a, b);
      levelsAt = f;
    }
    Frame& fr = frameAt(f);
    double l = toneLlr(tones[0], fr.p[0], f);
    if (fsk) l -= toneLlr(tones[1], fr.p[1], f);
    fr.llr = static_cast<float>(l);
    if (pendingTurn >= 0 && f >= pendingTurn) checkTurn(f);
    if (speedAt < 0 || f - speedAt >= kSpeedEvery) {
      speedAt = f;
      checkSpeed();
      findTurn();
      if (stream() >= fskCheckAt) {
        fskCheckAt = stream() + (partnerChecks < 3 ? 1.0 : 2.0);
        checkFsk();
      }
    }
    step(f, kEvidence * kappa * l);
    if (readAt < 0 || f - readAt >= kReadEvery || final) {
      readAt = f;
      readPath(f, final ? f : f - kLag);
    }
  }

  double stream() const { return static_cast<double>(baseCount) / baseRate; }

  void step(int64_t t, double L) {
    const double c = cumAt(t - 1) + 0.5 * L;
    cumAt(t) = c;
    const int64_t oldest = firstFrame - 1;
    // Marks ending at t.
    for (int n = 1; n < nn; ++n) {
      const Node& nd = nodes[static_cast<std::size_t>(n)];
      const int type = nd.element;
      const std::vector<float>& tab = lp[type];
      const int hi = static_cast<int>(std::min<int64_t>(lpHi[type], t - oldest));
      float best = kNeg;
      int bd = 0;
      for (int d = lpLo[type]; d <= hi; ++d) {
        const int64_t u = t - d;
        const float b = nd.parent == 0 ? s1(scStart, u) : sE(u, nd.parent);
        if (b <= kNeg / 2) continue;
        const float v = b + tab[static_cast<std::size_t>(d)] + static_cast<float>(c - cumAt(u));
        if (v > best) best = v, bd = d;
      }
      sM(t, n) = best <= kNeg / 2 ? kNeg : best + nd.logGo;
      pM(t, n) = static_cast<unsigned short>(bd);
    }
    // Spaces between the elements of a character, ending at t.
    {
      const std::vector<float>& tab = lp[kIes];
      const int hi = static_cast<int>(std::min<int64_t>(lpHi[kIes], t - oldest));
      for (int n = 1; n < nn; ++n) {
        if (!nodes[static_cast<std::size_t>(n)].hasChildren) {
          sE(t, n) = kNeg;
          continue;
        }
        float best = kNeg;
        int bd = 0;
        for (int d = lpLo[kIes]; d <= hi; ++d) {
          const int64_t u = t - d;
          const float m = sM(u, n);
          if (m <= kNeg / 2) continue;
          const float v = m + tab[static_cast<std::size_t>(d)] - static_cast<float>(c - cumAt(u));
          if (v > best) best = v, bd = d;
        }
        sE(t, n) = best;
        pE(t, n) = static_cast<unsigned short>(bd);
      }
    }
    // A held carrier (a tuning signal, a long dash nobody sends as Morse).
    {
      const float stay = s1(scK, t - 1), enter = s1(scStart, t - 1) + logWk;
      if (stay >= enter) r1(kEntry, t) = r1(kEntry, t - 1);
      else r1(kEntry, t) = t;
      s1(scK, t) = std::max(stay, enter) + log1mQk + static_cast<float>(0.5 * L);
    }
    // A character (or the carrier) ends at t.
    {
      float best = s1(scK, t) + logQk;
      int node = -2;
      for (int n = 1; n < nn; ++n) {
        const float v = sM(t, n) + nodes[static_cast<std::size_t>(n)].logEnd;
        if (v > best) best = v, node = n;
      }
      s1(scCharEnd, t) = best;
      r1(charEndNode, t) = static_cast<short>(node);
    }
    // The space after a character (or a word) ends at t.
    {
      const int hi = static_cast<int>(std::min<int64_t>(gapHi, t - oldest));
      float best = kNeg;
      int bd = 0;
      for (int d = gapLo; d <= hi; ++d) {
        const int64_t u = t - d;
        const float e = s1(scCharEnd, u);
        if (e <= kNeg / 2) continue;
        const float v = e + gapLp[static_cast<std::size_t>(d)] - static_cast<float>(c - cumAt(u));
        if (v > best) best = v, bd = d;
      }
      s1(scG, t) = best;
      r1(bpGd, t) = static_cast<unsigned short>(bd);
      r1(bpGtype, t) = bd > 0 ? gapType[static_cast<std::size_t>(bd)] : kIcs;
    }
    // A pause.
    {
      const float stay = s1(scP, t - 1), enter = s1(scCharEnd, t - 1) + logWp;
      if (stay >= enter) r1(pEntry, t) = r1(pEntry, t - 1), r1(pNode, t) = r1(pNode, t - 1);
      else r1(pEntry, t) = t, r1(pNode, t) = r1(charEndNode, t - 1);
      s1(scP, t) = std::max(stay, enter) + log1mQ - static_cast<float>(0.5 * L);
    }
    // The next character may start after t.
    {
      const float g = s1(scG, t), p = s1(scP, t) + logQ;
      s1(scStart, t) = std::max(g, p);
      r1(startFromP, t) = p > g ? 1 : 0;
    }
    // Keep the scores small (all by the same amount).
    if ((t & 127) == 0) {
      const float m = std::max(s1(scStart, t), s1(scP, t));
      if (m > kNeg / 2 && std::fabs(m) > 1000) {
        for (auto* v : {&scM, &scE})
          for (float& x : *v)
            if (x > kNeg / 2) x -= m;
        for (auto* v : {&scCharEnd, &scG, &scP, &scK, &scStart})
          for (float& x : *v)
            if (x > kNeg / 2) x -= m;
      }
    }
  }

  struct Read {
    int64_t end;       // the frame its last element ends
    int node;          // -2: a held carrier (nothing to give out)
    bool space;        // a word space follows
    int gapFrames = 0; // otherwise, the space after it
    double on = 0, onFrames = 0, off = 0, offFrames = 0;
    int fit = 0, pieces = 0;
    std::vector<std::pair<int, int>> learnt;  // (piece, frames)
  };

  bool fits(int type, int d) const {
    if (d < 1) return false;
    return std::fabs(std::log(d) - std::log(mu[type])) <= 2.0 * spread[type];
  }

  // Reads the best path back from frame T and gives out the characters
  // ending in (committed, upTo].
  void readPath(int64_t T, int64_t upTo) {
    if (upTo <= committed) return;
    // A second keyed tone nearby not yet judged (the other half of Morse by
    // frequency shift, or the station this one is the shadow of): nothing
    // is read out until it is, for a while (the key-up tone read as Morse
    // is nonsense).
    const double sinceLock = stream() - lockedAt;
    if (locked && !fsk && !shadow && upTo < T &&
        ((partnerChecks < 2 && sinceLock < 4) || (partner != 0 && fskLikely && sinceLock < 20)))
      return;
    const int64_t oldest = std::max(firstFrame - 1, T - kRing + 2);
    enum Kind { kStateP, kStateStart, kStateM, kStateE, kStateK, kStateG, kStateDone };
    // The best state at T.
    Kind k = kStateP;
    int n = 0;
    float best = s1(scP, T);
    if (s1(scG, T) > best) best = s1(scG, T), k = kStateG;
    for (int i = 1; i < nn; ++i) {
      if (sM(T, i) > best) best = sM(T, i), k = kStateM, n = i;
      if (sE(T, i) > best) best = sE(T, i), k = kStateE, n = i;
    }
    if (s1(scK, T) > best) best = s1(scK, T), k = kStateK;
    std::vector<Read> rev;
    Read* cur = nullptr;  // the character being read back
    auto beginChar = [&](int64_t end, int node, bool space) {
      rev.push_back(Read{end, node, space});
      cur = &rev.back();
    };
    int64_t t = T;
    int guard = 0;
    while (k != kStateDone && t > committed && t > oldest && ++guard < 100000) {
      switch (k) {
        case kStateP: {
          const int64_t e = r1(pEntry, t);
          const int node = r1(pNode, t);
          if (node == -1 || e - 1 <= oldest) {
            k = kStateDone;
            break;
          }
          beginChar(e - 1, node, true);
          t = e - 1;
          if (node == -2) k = kStateK;
          else k = kStateM, n = node;
          break;
        }
        case kStateStart:
          k = r1(startFromP, t) ? kStateP : kStateG;
          break;
        case kStateG: {
          const int d = r1(bpGd, t);
          if (d <= 0) {
            k = kStateDone;
            break;
          }
          const int64_t e = t - d;
          if (e <= oldest) {
            k = kStateDone;
            break;
          }
          const int node = r1(charEndNode, e);
          const int type = r1(bpGtype, t);
          beginChar(e, node, type == kIws);
          cur->gapFrames = d;
          cur->learnt.push_back({type, d});
          t = e;
          if (node == -2) k = kStateK;
          else k = kStateM, n = node;
          break;
        }
        case kStateM: {
          const int d = pM(t, n);
          if (d <= 0) {
            k = kStateDone;
            break;
          }
          if (cur) {
            cur->on += cumAt(t) - cumAt(t - d);
            cur->onFrames += d;
            const int type = nodes[static_cast<std::size_t>(n)].element;
            cur->learnt.push_back({type, d});
            cur->fit += fits(type, d) ? 1 : 0;
            ++cur->pieces;
          }
          const int parent = nodes[static_cast<std::size_t>(n)].parent;
          t -= d;
          if (parent == 0) k = kStateStart;
          else k = kStateE, n = parent;
          break;
        }
        case kStateE: {
          const int d = pE(t, n);
          if (d <= 0) {
            k = kStateDone;
            break;
          }
          if (cur) {
            cur->off -= cumAt(t) - cumAt(t - d);
            cur->offFrames += d;
            cur->learnt.push_back({kIes, d});
            cur->fit += fits(kIes, d) ? 1 : 0;
            ++cur->pieces;
          }
          t -= d;
          k = kStateM;
          break;
        }
        case kStateK: {
          const int64_t e = r1(kEntry, t);
          t = e - 1;
          k = kStateStart;
          break;
        }
        default:
          k = kStateDone;
      }
    }
    // Oldest first; give out those now old enough.
    for (auto it = rev.rbegin(); it != rev.rend(); ++it) {
      const Read& r = *it;
      if (r.end <= committed || r.end > upTo) continue;
      committed = r.end;
      const double gap = r.gapFrames / unit();
      if (r.gapFrames > 0 || r.space) noteGap(r.gapFrames > 0 ? gap : 100.0);
      // (A short space between words teaches nothing of those between letters.)
      for (const auto& [type, d] : r.learnt)
        if (type != kIcs || ownWord <= 0 || gap <= ownWord) learn(type, d);
      if (r.node == -2) continue;  // a held carrier: nothing to read
      CwChar ch;
      const Node& nd = nodes[static_cast<std::size_t>(r.node)];
      ch.text = nd.text.empty() ? "*" : nd.text;
      // Confidence: how clearly its marks were marks and its spaces spaces,
      // per frame, in the unscaled log-likelihood ratio.
      const double on = r.onFrames > 0 ? r.on / r.onFrames / (0.5 * kappa) : 0;
      const double off = r.offFrames > 0 ? r.off / r.offFrames / (0.5 * kappa) : on;
      const double q = std::min(on, off);
      ch.confidence = nd.text.empty() ? 0.1f : static_cast<float>(std::clamp(1.0 - std::exp(-q / 3.0), 0.0, 1.0));
      ch.time = static_cast<double>(r.end + 1) * frameSeconds;
      ch.wpm = static_cast<float>(wpm());
      // Nobody sends fives and H without end. A data signal's idling (1010...)
      // reads so, and noise while the speed is far too high: not given out,
      // and evidence that this is no Morse.
      const bool onlyDots = ch.text == "5" || ch.text == "H";
      dotsRun = onlyDots ? std::min(dotsRun + 1, kMostDots + 6) : std::max(0, dotsRun - 4);
      if (dotsRun > kMostDots) {
        while (!wordChars.empty() && (wordChars.back().text == "5" || wordChars.back().text == "H")) wordChars.pop_back();
        wordGaps.resize(std::min(wordGaps.size(), wordChars.size()));
        if (onlyDots) morse = std::max(-60.0, morse - 2.0);
        if (r.space) flushWord(true);
        continue;
      }
      wordChars.push_back(ch);
      ++chars;
      if (ch.confidence >= 0.3f) readTo = ch.time;
      if (r.pieces > 0) {
        fitShare += (fitCount < 20 ? 1.0 / (fitCount + 1) : 0.05) * (static_cast<double>(r.fit) / r.pieces - fitShare);
        ++fitCount;
      }
      if (r.space || (ownWord > 0 && gap > ownWord)) flushWord(true);
      else if (wordChars.size() >= 24) flushWord(false);
      else wordGaps.push_back(gap);
    }
    keepTimingSane();
    tablesIfChanged();
  }

  // Many a sender's space between words is four or five units long, not seven:
  // the words ran together ("VVVUCTA5UCTA5UCTA5DERMPRMPQSA?K" on a user's
  // receiver), the model's word space being too far off for one to be taken
  // for it. But the sender's spaces are of two lengths: the latest ones in two
  // groups, each far narrower than they are apart, tell where one ends and the
  // other begins. (A hand whose spaces are of every length has no such groups;
  // nor is the longer one between words where most words end with a space far
  // longer still: an uneven hand's "8 6 021" among groups 8 to 20 units apart.)
  void noteGap(double units) {
    if (units < 1.5) return;
    constexpr double kLong = 12.0;
    constexpr std::size_t kMost = 48, kLeast = 12;
    units = std::min(units, 2.0 * kLong);
    gapLog.push_back(static_cast<float>(std::log(units)));
    if (gapLog.size() > kMost) gapLog.pop_front();
    ownWord = 0;
    std::vector<double> v;
    for (const float g : gapLog)
      if (g <= std::log(kLong)) v.push_back(g);
    const std::size_t n = v.size();
    if (n < kLeast) return;
    std::sort(v.begin(), v.end());
    std::vector<double> s1(n + 1, 0.0), s2(n + 1, 0.0);
    for (std::size_t i = 0; i < n; ++i) s1[i + 1] = s1[i] + v[i], s2[i + 1] = s2[i] + v[i] * v[i];
    auto spreadOf = [&](std::size_t a, std::size_t b) {  // the sum of squares about the mean of [a, b)
      const double m = static_cast<double>(b - a), s = s1[b] - s1[a];
      return std::max(0.0, s2[b] - s2[a] - s * s / m);
    };
    std::size_t cut = 0;
    double least = 1e300;
    for (std::size_t k = n / 2; k < n; ++k) {  // (words of two letters and more: most spaces are inside)
      const double w = spreadOf(0, k) + spreadOf(k, n);
      if (w < least) least = w, cut = k;
    }
    if (cut == 0 || n - cut < 3) return;  // (asked for after: else the longest space between letters fills up two words')
    const double lo = s1[cut] / static_cast<double>(cut), hi = (s1[n] - s1[cut]) / static_cast<double>(n - cut);
    const double within = std::sqrt(least / static_cast<double>(n) + 0.0009);
    const double sLo = std::sqrt(spreadOf(0, cut) / static_cast<double>(cut) + 0.0009), sHi = std::sqrt(spreadOf(cut, n) / static_cast<double>(n - cut) + 0.0009);
    const auto longer = std::count_if(gapLog.begin(), gapLog.end(), [&](float g) { return g > hi + std::log(1.5); });
    if (3 * static_cast<std::size_t>(longer) > n - cut) return;
    if (hi - lo < std::log(1.28) || hi - lo < 3.3 * within || std::exp(lo) < 1.8 || std::exp(lo) > 4.8) return;
    const double at = (lo * sHi + hi * sLo) / (sLo + sHi);
    // (Two groups they are only if it lies between them.)
    const auto above = static_cast<std::size_t>(std::count_if(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(cut), [&](double g) { return g > at; }));
    const auto below = static_cast<std::size_t>(std::count_if(v.begin() + static_cast<std::ptrdiff_t>(cut), v.end(), [&](double g) { return g < at; }));
    if (12 * above > cut || 8 * below > n - cut) return;
    ownWord = std::exp(at);
  }

  // Gives out the word held, with the spaces that are this sender's between
  // words and those segmentWord() finds, and a word space after it if `space`.
  void flushWord(bool space) {
    std::vector<std::string> texts;
    for (const auto& c : wordChars) texts.push_back(c.text);
    wordGaps.resize(wordChars.empty() ? 0 : wordChars.size() - 1, 0.0);
    std::vector<int> cuts;
    for (std::size_t a = 0; a < texts.size();) {
      std::size_t b = a;
      while (b < wordGaps.size() && !(ownWord > 0 && wordGaps[b] > ownWord)) ++b;
      const auto at = [](std::size_t i) { return static_cast<std::ptrdiff_t>(i); };
      for (const int c : segmentWord({texts.begin() + at(a), texts.begin() + at(b + 1)}, {wordGaps.begin() + at(a), wordGaps.begin() + at(b)}))
        cuts.push_back(c + static_cast<int>(a));
      if (b + 1 < texts.size()) cuts.push_back(static_cast<int>(b));
      a = b + 1;
    }
    std::size_t k = 0;
    for (std::size_t i = 0; i < wordChars.size(); ++i) {
      out.push_back(wordChars[i]);
      if (k < cuts.size() && cuts[k] == static_cast<int>(i)) {
        CwChar sp = wordChars[i];
        sp.text = " ";
        sp.confidence = 1;
        out.push_back(sp);
        ++k;
      }
    }
    if (space && !wordChars.empty()) {
      CwChar sp = wordChars.back();
      sp.text = " ";
      sp.confidence = 1;
      out.push_back(sp);
    }
    wordChars.clear();
    wordGaps.clear();
  }

  void flush() {
    while (frameV < frameFront) {
      const int64_t f = frameV++;
      decideFrame(f, false);
    }
    if (frameFront <= firstFrame) return;
    // Silence after the end, so that the last character is closed.
    const int extra = std::min(kMaxPiece, gapHi + 4);
    int64_t t = frameFront;
    for (int i = 0; i < extra; ++i, ++t) {
      frameAt(t).llr = static_cast<float>(-kMaxLlr);
      step(t, -kMaxLlr * kappa);
    }
    readPath(t - 1, t - 1);
    flushWord(false);
    frameFront = frameV = t;
  }

  void pause() {
    flush();
    // The next audio is a new stretch; what was learnt stays. Its first
    // frame comes after the silence flush() added to close the last
    // character, and the baseband up to that frame's window is that silence:
    // the next audio is framed from its first sample. (Before, frames waited
    // for the audio to catch up with that silence, up to kMaxPiece frames:
    // the first second or two after a pause was lost, and with it the first
    // letters of a station back on the air.)
    frameFront = std::max(frameFront, (baseCount + half()) / kFrameSamples + 1);
    const int64_t windowStart = frameFront * kFrameSamples + kFrameSamples / 2 - half();
    for (; baseCount < windowStart; ++baseCount) base[static_cast<std::size_t>(baseCount & (kHistory - 1))] = cfloat(0, 0);
    startStretch();
    resumed = timingKnown;
  }
};

CwDecoder::CwDecoder(const CwConfig& config) : impl_(std::make_unique<Impl>(config)) {}
CwDecoder::~CwDecoder() = default;

void CwDecoder::process(const float* audio, std::size_t n) { impl_->process(audio, n); }
void CwDecoder::flush() { impl_->flush(); }
void CwDecoder::pause() { impl_->pause(); }

void CwDecoder::presetSpeed(double wpm) {
  Impl& m = *impl_;
  if (wpm < m.cfg.minWpm || wpm > m.cfg.maxWpm || m.baseCount > 0) return;
  // The unit in frames (5 ms): 1.2 s / wpm.
  m.setUnit(1.2 / wpm / m.frameSeconds, 0, 0, 0, 0);
  m.keepTimingSane();
  m.tables();
  m.followSpeed();
}

void CwDecoder::limitSearch(double hz) { impl_->searchHz = std::clamp(hz, 10.0, impl_->cfg.searchHz); }

void CwDecoder::expectTone(double offsetHz) {
  Impl& m = *impl_;
  if (!m.locked) {
    // (Within the band the search can reach: its spectrum is +-0.5 of the
    // rate it works at.)
    m.searchCentre = std::clamp(offsetHz, -0.4 * m.baseRate, 0.4 * m.baseRate);
    m.candidateCount = 0;
    return;
  }
  retune(m.tones[0].offsetHz - offsetHz);
}

void CwDecoder::retune(double shiftHz) {
  Impl& m = *impl_;
  for (auto& t : m.tones) t.offsetHz -= shiftHz;
  m.partner = m.partner != 0 ? m.partner - shiftHz : 0;
  // Morse by frequency shift: the new channel may be centred on the other
  // tone (the key-up tone's decoder taken up by the key-down tone's
  // emission): the emission's own tone is the one nearer the centre.
  if (m.fsk) m.ownIsSpace = std::fabs(m.tones[1].offsetHz) < std::fabs(m.tones[0].offsetHz);
}

std::vector<CwChar> CwDecoder::take() {
  std::vector<CwChar> v;
  v.swap(impl_->out);
  return v;
}

CwStatus CwDecoder::status() const {
  const Impl& m = *impl_;
  CwStatus s;
  if (m.locked) s.toneHz = m.cfg.toneHz + m.tones[0].offsetHz;
  s.fsk = m.fsk;
  if (m.fsk) s.spaceToneHz = m.cfg.toneHz + m.tones[1].offsetHz;
  s.ownToneIsSpace = m.ownIsSpace;
  s.shadow = m.shadow;
  s.fskMorseTiming = m.fsk && m.fskMorse;
  if (m.partner != 0) s.partnerHz = m.cfg.toneHz + m.partner;
  s.wpm = m.wpm();
  s.snrDb = m.tones[0].noise > 0 ? 10.0 * std::log10(std::max(1e-6, m.tones[0].keyed / m.tones[0].noise)) : 0;
  s.signal = m.tones[0].present;
  s.chars = m.chars;
  s.timingFit = m.fitShare;
  s.morse = m.morse;
  const double marks = m.dots + m.dashes, spaces = m.inner + m.outer;
  s.perMark = marks > 0 ? (m.morse + m.over) / marks : 0;
  s.looks = m.looks;
  s.lastLook = m.lastLook;
  s.readTo = m.readTo;
  for (const auto& [frame, more] : m.gained)
    if (static_cast<double>(m.frameFront - frame) * m.frameSeconds <= Impl::kLatelySeconds) s.lately += more;
  s.bothMarks = marks >= 10 && std::min(m.dots, m.dashes) >= 0.12 * marks && std::min(m.inner, m.outer) >= 0.1 * spaces;
  return s;
}

double CwDecoder::streamSeconds() const { return impl_->stream(); }

}  // namespace hfc
