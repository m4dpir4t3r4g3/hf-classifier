#include "hfc/decoder_host.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <complex>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#include "PskDecoder.h"
#include "hfc/akula.hpp"
#include "hfc/catalogue.hpp"
#include "hfc/constant_weight.hpp"
#include "hfc/serial_modem.hpp"
#include "hfc/stanag4285.hpp"
#include "hfc/interference.hpp"
#include "hfc/drm.hpp"
#include "hfc/dsc.hpp"
#include "hfc/fax.hpp"
#include "hfc/hfdl.hpp"
#include "hfc/sstv.hpp"
#include "hfc/telegraph.hpp"
#include "hfc/timesig.hpp"
#include "hfc/wspr.hpp"
#include "hfc/family_model.hpp"
#include "hfc/ftx_decoder.hpp"
#include "hfc/voice.hpp"
#include "hfc/cw.hpp"
#include "navtex/ale.hpp"
#include "navtex/decoder.hpp"
#include "navtex/fsk_decoder.hpp"

namespace hfc {

namespace {

constexpr std::size_t kMaxHeldText = 512;  // text kept before a decoder passes its gate
constexpr std::size_t kChunk = 64;         // published text: a line, or this many characters
constexpr double kPendingSeconds = 3.0;    // ... or what has waited this long

// What a decoder's text must look like before it is believed. Measured over
// the last kWindow characters (spaces and line ends not counted).
struct Gate {
  int minChars = 10;
  double maxBad = 0.2;     // fraction unrecoverable ('*') or unprintable
  double minConf = 0.0;    // mean confidence (decoders that give one)
  int minDistinct = 4;     // different characters: keeps out "EEEEEEEE"
  // Morse: most characters of one or two elements (E I S H T 5) is what
  // a tone keyed by noise or another mode decodes as, not text.
  double maxShort = 1.0;
  // At most this fraction one character: keeps out "IIIIIIIINIII" (a SITOR
  // alphabet signal of another mode, POL-ARQ, through the SITOR-B decoder);
  // NAVTEX's "RYRYRY" phasing is half R. (Last, so that the candidates'
  // positional initialisers keep their meaning.)
  double maxSame = 0.6;
};
constexpr std::size_t kWindow = 32;
// Morse passing on a keyed-tone measurement (Candidate::keyedEvidence).
constexpr double kKeyedMinConf = 0.65;
constexpr double kVouchedMinConf = 0.4;  // ... on its decoder's word (Candidate::vouched)
constexpr double kKeyedMaxShort = 0.8;
constexpr double kKeyedMaxSame = 0.7;
// A session starts once the detector has confirmed its emission, about 0.4 s
// (three 128 ms frames) after it began: its decoders are also given this much
// of the channel from before (Channelizer::replay), so that a burst's
// preamble (3G/4G ALE: its first 120 to 240 ms) and the first characters of
// a transmission are not lost.
constexpr double kPreRollSeconds = 0.75;
// ... and of a station on top of a modem, which the detector is sure of only
// after some seconds of its keying (Emission::overlaid): up to this much.
constexpr double kOverlaidPreRollSeconds = 6.5;
// ... whose decoder pauses, or doubts what it reads (CwCandidate::quiet), when
// it has been silent for this long (its last mark is known to a second).
constexpr double kOverlaidQuietSeconds = 3.0;
// An undecided session keeps its place this long before a waiting emission
// may take it (evictUndecided).
constexpr double kMinTrySeconds = 20.0;
// An emission not seen for this long is in a pause (the detector holds a
// keyed Morse station through pauses of up to 15 s).
constexpr double kPausedSeconds = 3.0;
// The Morse band service: with every session taken, a narrow emission still
// gets a Morse decoder of its own, outside maxSessions, up to as many
// sessions decoding Morse only as maxSessions (a session whose winner is
// Morse counts as one; so the user's limit, lowered for a slow computer,
// limits these too). A contest band has more stations on the air at once
// than sessions: on a user's 40 m recordings of 2026-11-29, a quarter of the
// strong stations' pieces never got a session.

bool printable(char c) { return c == '\n' || (c >= 32 && c <= 126); }

// One of the Cyrillic letters the Morse decoder gives out (Sha, Che, Yu, Ya:
// those without a Latin letter's code), two bytes of UTF-8.
bool cyrillic(const char* s) { return s[0] == '\xD0' && s[1] != 0 && s[2] == 0; }
// A byte inside such a letter.
bool inLetter(char c) { return (static_cast<unsigned char>(c) & 0xC0) == 0x80; }
// The text with those letters as plain ones, for judging what it looks like.
std::string plain(const std::string& text) {
  std::string o;
  for (char c : text) {
    if (inLetter(c)) continue;
    o += static_cast<unsigned char>(c) >= 0xC0 ? 'X' : c;
  }
  return o;
}

// A callsign: an optional "XX/" before, a prefix (one or two letters, or a
// digit and a letter, or a letter and a digit), a digit, one to four
// letters, an optional "/X" after. "DL1ABC", "W1AW", "2E0ABC", "OH2XYZ/P".
bool isCallsign(std::string t, std::size_t* suffixLetters = nullptr) {
  const std::size_t slash = t.find('/');
  if (slash != std::string::npos) {
    // Keep the longer side.
    const std::string a = t.substr(0, slash), b = t.substr(slash + 1);
    t = a.size() >= b.size() ? a : b;
  }
  if (t.size() < 4 || t.size() > 8) return false;
  auto alpha = [](char c) { return c >= 'A' && c <= 'Z'; };
  auto digit = [](char c) { return c >= '0' && c <= '9'; };
  std::size_t i = 0;
  if (alpha(t[0]) && alpha(t[1])) i = 2;
  else if ((digit(t[0]) && alpha(t[1])) || (alpha(t[0]) && digit(t[1]) && t.size() > 4 && digit(t[2]))) i = 2;
  else if (alpha(t[0])) i = 1;
  else return false;
  if (i >= t.size() || !digit(t[i])) return false;
  ++i;
  if (i < t.size() && digit(t[i])) ++i;  // two-digit areas, e.g. "VK10ABC"? rare but valid
  const std::size_t letters = t.size() - i;
  if (letters < 1 || letters > 4) return false;
  for (; i < t.size(); ++i)
    if (!alpha(t[i])) return false;
  if (suffixLetters) *suffixLetters = letters;
  return true;
}

// Words, abbreviations and Q-codes of radio traffic, and common English,
// German and weather words. Upper case.
const std::set<std::string>& vocabulary() {
  static const std::set<std::string> v = {
      // amateur traffic
      "CQ", "DE", "QRZ", "QSL", "QTH", "QSO", "QRM", "QRN", "QSB", "QSY", "QRT", "QRP", "QRO", "QRV", "QRL", "QRX",
      "RST", "TNX", "TKS", "THX", "PSE", "ANT", "RIG", "PWR", "NAME", "TEST", "CONTEST", "5NN", "RPT", "SRI", "ABT",
      "AGN", "CUL", "BCNU", "COPY", "OVER", "INFO", "CALL", "FER", "WID", "HPE", "GUD", "VY", "DX", "UR", "TU", "ES",
      "OM", "GM", "GA", "GE", "GN", "HW", "HR", "OP", "BK", "KN", "SK", "AR", "FB", "YL", "WX", "OK", "HI", "NR", "73",
      "88", "PSK", "PSK31", "PSK63", "RTTY", "SSB", "FT8", "BPSK", "RYRY", "RYRYRY", "QRQ", "QRS", "EL", "ZL",
      // utility and naval Morse ("VVV RMX RMX DE ... QSA ?", "MX QTC" on a
      // user's recordings of 2026-12-01)
      "VVV", "QSA", "QTC", "QRU", "QSP", "QRK", "QTR", "QRG",
      // teletype stations' tapes ("CQ CQ CQ DE DDK2 DDH7 DDK9 FREQUENCIES 4583 KHZ 7646 KHZ")
      "KHZ", "MHZ", "FREQUENCIES", "FREQUENCY",
      // English
      "THE", "AND", "FOR", "YOU", "ARE", "WITH", "THIS", "THAT", "HAVE", "FROM", "HERE", "THERE", "WHAT", "WILL",
      "YOUR", "OUR", "NOT", "BUT", "ALL", "CAN", "WAS", "ONE", "HAS", "HOW", "NOW", "GOOD", "THANKS", "THANK",
      "HELLO", "MORNING", "EVENING", "NIGHT", "DAY", "TODAY", "NICE", "BEST", "REGARDS", "FINE", "VERY", "MUCH",
      "SIGNAL", "STRONG", "WEAK", "BAND", "RADIO", "STATION", "QUICK", "BROWN", "FOX", "JUMPS", "LAZY", "DOG",
      "TESTING", "WORKING", "RUNNING", "WATTS", "INTO", "ABOUT", "BACK", "SEE", "AGAIN", "BYE", "SOON",
      // weather and maritime
      "WEATHER", "REPORT", "FORECAST", "WIND", "WINDS", "SEA", "STATE", "GALE", "WARNING", "STORM", "NORTH", "SOUTH",
      "EAST", "WEST", "NORTHERLY", "SOUTHERLY", "EASTERLY", "WESTERLY", "VISIBILITY", "MODERATE", "POOR", "RAIN",
      "SHOWERS", "FOG", "CLOUD", "PRESSURE", "HIGH", "LOW", "SECURITE", "MAYDAY", "NAVTEX", "UTC", "GMT", "KNOTS",
      "BIGHT", "NUMBER", "AREA", "COAST", "ISSUED", "VALID", "UNTIL", "OCCASIONALLY", "LATER", "BECOMING",
      // German
      "UND", "DER", "DIE", "DAS", "WETTER", "BERICHT", "WETTERBERICHT", "NORD", "SUED", "OST", "SEE", "VORHERSAGE"};
  return v;
}

// "RYRYRY", as teletype stations test with, however long.
bool isRyry(const std::string& w) {
  if (w.size() < 4 || (w[0] != 'R' && w[0] != 'Y')) return false;
  const char other = w[0] == 'R' ? 'Y' : 'R';
  for (std::size_t i = 0; i < w.size(); ++i)
    if (w[i] != (i % 2 ? other : w[0])) return false;
  return true;
}

// A contest report: "5NN" or "599" (as people send 599 in contests, with
// cut numbers) followed by the serial number or zone, run together or not
// ("5NN15", "5NN2T", "599014"); and "ENN", 5NN made shorter still.
// `strong`: not "ENN", which noise keyed as Morse makes easily.
bool isContestReport(const std::string& w, bool* strong = nullptr) {
  if (strong) *strong = false;
  if (w == "ENN") return true;
  if (w.size() < 3 || w.size() > 8 || (w.compare(0, 3, "5NN") != 0 && w.compare(0, 3, "599") != 0)) return false;
  // The serial or zone after it: digits, or the letters sent for them (T
  // for 0, A for 1, U 2, V 3, E 5, B 7, D 8, N 9).
  for (std::size_t i = 3; i < w.size(); ++i)
    if (!std::isdigit(static_cast<unsigned char>(w[i])) && !std::strchr("TAUVEBDNO", w[i])) return false;
  if (strong) *strong = true;
  return true;
}

// Coded traffic in fewer words than plausibleText() judges: three groups of
// five figures or more among four words or more, most words five
// characters ("D599 25785 30547 03674 32261": a naval station's groups in
// one 36 s emission on a user's recording, which never reached six words).
// Random keying does not make groups of five figures.
bool shortGroups(const std::vector<std::string>& words) {
  if (words.size() < 4) return false;
  int figures = 0, five = 0;
  for (const auto& w : words) {
    five += w.size() == 5 ? 1 : 0;
    figures += w.size() == 5 && std::all_of(w.begin(), w.end(), [](char c) { return c >= '0' && c <= '9'; }) ? 1 : 0;
  }
  return figures >= 3 && five * 10 >= static_cast<int>(words.size()) * 7;
}

// A call in fewer words than plausibleText() judges: "CQ", "TEST" or "DE"
// with a callsign sent twice, every word known ("CQ F4AIF F4AIF TEST" on a
// user's recording, read clean in four words, was never shown; read worse,
// "E ATT TK F4AIF F4AIF TEST CN", it had passed). Noise keyed as Morse and
// other modes' signals do not make one callsign twice beside them.
bool shortCall(const std::vector<std::string>& words) {
  if (words.size() < 3) return false;
  bool call = false, twice = false;
  std::map<std::string, int> seen;
  for (const auto& w : words) {
    if (w == "CQ" || w == "TEST" || w == "DE") {
      call = true;
    } else if (isCallsign(w)) {
      twice = twice || ++seen[w] >= 2;
    } else if (!vocabulary().count(w) && !isContestReport(w)) {
      return false;
    }
  }
  return call && twice;
}

// Does decoded text read like something people send? Judged on the last 16
// whole words, once there are at least 6: a word counts when it is a
// callsign, a word of vocabulary() or a signal report ("599", "579", a
// contest's "5NN15").
// Plausible when at least 30 % of the words count and two different strong
// ones are among them (callsigns, "CQ", vocabulary words of three letters
// or more), or a callsign and "DE"; or when most words are groups of five
// characters (coded traffic).
//
// Without this, decoders fed signals of other modes (random-data FSK, one
// tone of an MFSK signal, BPSK carrying no Varicode) print letters that
// pass every per-character statistic: the program would label unknown
// military modems "CW" or "PSK63".
bool plausibleText(const std::string& text) {
  std::vector<std::string> words;
  std::string cur;
  for (char ch : plain(text)) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) || ch == '/') {
      cur += static_cast<char>(std::toupper(u));
    } else {
      if (!cur.empty()) words.push_back(cur);
      cur.clear();
    }
  }
  // `cur` (the word being received) is left out.
  if (words.size() > 16) words.erase(words.begin(), words.end() - 16);
  if (words.size() < 6) return shortCall(words) || shortGroups(words);
  int groups5 = 0;
  for (const auto& w : words) groups5 += w.size() == 5 ? 1 : 0;
  const bool codedTraffic = words.size() >= 6 && groups5 * 10 >= static_cast<int>(words.size()) * 7;
  std::set<std::string> strong;
  bool callsign = false, de = false;
  int counted = 0, garbage = 0;
  std::map<std::string, int> seen;
  for (const auto& w : words) ++seen[w];
  for (const auto& w : words) {
    bool known = false;
    std::size_t suffix = 0;
    if (isCallsign(w, &suffix)) {
      known = callsign = true;
      // Strong with the usual two or three letters after the digit, or when
      // repeated: one or four letters ("ET1N", "H5HEYN") is what noise keyed
      // as Morse makes, while a contest station ("HA8A") sends its call twice.
      if (suffix == 2 || suffix == 3 || seen[w] >= 2) strong.insert(w);
    } else if (vocabulary().count(w) || isRyry(w)) {
      known = true;
      if (w.size() >= 3 || w == "CQ") strong.insert(isRyry(w) ? "RYRY" : w);
      if (w == "DE") de = true;
    } else if (w.size() == 3 && w[0] >= '1' && w[0] <= '5' && w[1] >= '1' && w[1] <= '9' &&
               (w[2] == '9' || w[2] == 'N')) {
      known = true;  // RST report
      if (w == "5NN" || w == "599") strong.insert(w);
    } else if (bool s5 = false; isContestReport(w, &s5)) {
      // A contest exchange: a caller sends its call twice and the report
      // ("IP9M IP9M 5NN15" on a user's recording), nothing else.
      known = true;
      if (s5) strong.insert("5NN");
    }
    if (known) {
      ++counted;
    } else {
      // Letters and digits mixed in a word that is no callsign ("H5HEYN",
      // "NO0EO9"), or a run of letters no language has ("ENTTLFZ0ND8TOTNOH").
      bool letters = false, digits = false;
      for (char ch : w) (std::isdigit(static_cast<unsigned char>(ch)) ? digits : letters) = true;
      if ((letters && digits && w.size() >= 4) || w.size() > 12) ++garbage;
    }
  }
  if (codedTraffic) return true;  // groups of five may mix letters and digits
  if (garbage * 3 >= static_cast<int>(words.size())) return false;
  return (strong.size() >= 2 || (callsign && de)) && counted * 10 >= static_cast<int>(words.size()) * 3;
}

// Morse whose words need not be known ones, for an emission measured as a
// keyed tone (OOK): utility and net traffic is short codes, numbers and
// abbreviations ("RPT K", "R 853 K" on a user's recording), which
// plausibleText() refuses, while other modes' signals (FSK, MFSK, PSK) are
// not measured as OOK. Still at least 6 words, short ones as people's are,
// none what noise or random keying makes of Morse (long runs, letters and
// digits mixed, odd characters).
bool keyedText(const std::string& given) {
  const std::string text = plain(given);
  std::vector<std::string> words;
  std::string cur;
  for (char ch : text) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) || ch == '/') cur += static_cast<char>(std::toupper(u));
    else if (!cur.empty()) words.push_back(cur), cur.clear();
  }
  if (words.size() > 16) words.erase(words.begin(), words.end() - 16);
  if (words.size() < 6) return false;
  // Random keying (an OOK data signal) seldom pauses for 7 units, so what
  // a Morse decoder makes of it runs into long "words" ("TTWAEEEX",
  // "5TMCNL5EE63SEHEPEV5"); people's words are short.
  int garbage = 0, misread = 0, groups = 0, longer = 0, long7 = 0;
  std::size_t letters = 0;
  for (const auto& w : words) {
    bool alpha = false, digits = false;
    for (char ch : w) (std::isdigit(static_cast<unsigned char>(ch)) ? digits : alpha) = true;
    if (w.size() > 10) ++garbage;
    else if (alpha && digits && w.size() >= 5 && !isCallsign(w)) ++(w.size() <= 7 ? misread : garbage);
    if (!alpha && w.size() == 5) ++groups;
    if (w.size() >= 2) ++longer;
    if (w.size() >= 7) ++long7;
    letters += w.size();
  }
  // Five-figure groups (coded traffic) read with a figure or two wrong mix
  // letters in ("7432WA", "0TO616" among "53874 22636 26122" on a user's
  // recording): with three groups of five figures or more in the stretch,
  // which random keying does not make, one such word per two groups is not
  // garbage.
  if (groups >= 3) misread = std::max(0, misread - groups / 2);
  garbage += misread;
  // Characters other than letters, digits, '/' and spaces in the same
  // stretch of text (the decoder's '*' for what it could not read, and the
  // punctuation random timing makes).
  int odd = 0;
  {
    std::size_t seen = 0;
    for (auto it = text.rbegin(); it != text.rend() && seen < letters + words.size() + 8; ++it, ++seen) {
      const unsigned char u = static_cast<unsigned char>(*it);
      if (!std::isalnum(u) && *it != '/' && *it != ' ' && *it != '\n') ++odd;
    }
  }
  return garbage == 0 && long7 * 6 <= static_cast<int>(words.size()) &&
         letters <= 5 * words.size() && odd <= 1 && longer >= 2;
}

}  // namespace

bool looksLikeTraffic(const std::string& text) { return plausibleText(text); }
bool looksLikeKeyedText(const std::string& text) { return keyedText(text); }

// --- Candidates -------------------------------------------------------------

// One decoder trying an emission. Character decoders feed addChar(); the
// gate decides when the text is believed. Line decoders (ALE, whose frames
// are checked by Golay codes or a CRC) feed addLine(), which is believed at
// once.
struct Candidate {
  std::string name;
  int view = 0;  // which audio view of the session it listens to
  Gate gate;
  bool needPlausibleText = false;  // no error detection of its own (CW, PSK, RTTY)
  // Only real words let it pass (plausibleText): a 4:3 code detector runs
  // beside it, on FSK whose alternating tones (T-600's) a Morse decoder can
  // take for Morse sent by frequency shift, and print random letters.
  bool wordsOnly = false;
  // A Morse decoder carried over its station's pauses holds, before it
  // passes, the text of the earlier emissions as well (the detector ends an
  // emission at a pause): where each one's text starts in `text`, oldest
  // first; the emission of the session it is in starts at pieceStart. Once
  // it passes, each gets its own text (publishEarlier), so every piece of
  // the station is labelled, not only the one it passed in.
  struct Piece {
    uint64_t emission;
    std::size_t at;
    double freqHz, utc;
  };
  std::vector<Piece> earlier;
  std::size_t pieceStart = 0;
  // The emission is measured as a keyed tone: Morse may pass on its
  // decoder's confidence without known words (check(), keyedText()).
  bool keyedEvidence = false;
  bool passed = false;
  // The emission is measured as something this decoder is not for (Morse on
  // a telegraph): it does not pass meanwhile.
  bool notThis = false;
  double quality = 0;
  std::string text;  // held before the gate, then what has not been published
  // Pictures the lines holding "[picture]" are about, in their order.
  std::deque<std::shared_ptr<const FaxImage>> images;
  double pendingSince = -1;

  struct Mark {
    char c;
    bool bad;
    float conf;
  };
  std::deque<Mark> window;

  virtual ~Candidate() = default;
  virtual void process(const float* audio, std::size_t n) = 0;
  virtual void flush() = 0;
  // Whether the keying it hears has the timing of Morse (CW only).
  virtual bool keyingLooksLikeMorse() const { return false; }
  // Whether a picture is being received, or about to be (fax and SSTV only).
  virtual bool receivesPicture() const { return false; }
  // Its decoder has evidence enough of its own that this is its mode; or that
  // it is not, whatever the text looks like.
  virtual bool vouched() const { return false; }
  virtual bool refuted() const { return false; }
  // While it reads its station, whether or not the detector sees that: how many
  // seconds ago the last character read ended (-1: it is not reading).
  virtual double readAgo() const { return -1; }
  // Called before each block of audio with the UTC of its first sample.
  virtual void beforeAudio(double /*utc*/) {}

  void addChar(const char* s, float conf, bool bad) {
    if (!s[0]) return;
    const bool letter = cyrillic(s);
    if (letter) text += s;
    else
      for (const char* p = s; *p; ++p)
        if (*p != '\r') text.push_back(printable(*p) ? *p : '*');
    if (!passed && text.size() > kMaxHeldText) {
      std::size_t k = text.size() - kMaxHeldText;
      while (k < text.size() && inLetter(text[k])) ++k;
      text.erase(0, k);
      for (auto& piece : earlier) piece.at = piece.at > k ? piece.at - k : 0;
      pieceStart = pieceStart > k ? pieceStart - k : 0;
    }
    if (s[0] == ' ' || s[0] == '\n' || s[0] == '\r') return;
    window.push_back({letter ? s[1] : s[0], bad || (!letter && (!printable(s[0]) || s[0] == '*')), conf});
    if (window.size() > kWindow) window.pop_front();
    if (!passed) check();
  }
  void addLine(const std::string& line, double q) {
    if (notThis && !passed) return;
    text += line;
    text += '\n';
    quality = q;
    passed = true;
  }
  void check() {
    if (static_cast<int>(window.size()) < gate.minChars || notThis || refuted()) return;
    int bad = 0;
    double conf = 0;
    int shortChars = 0;
    std::set<char> distinct;
    std::map<char, int> count;
    for (const Mark& m : window) {
      bad += m.bad ? 1 : 0;
      conf += m.conf;
      if (!m.bad) distinct.insert(m.c), ++count[m.c];
      if (std::strchr("EISHT5", m.c)) ++shortChars;
    }
    const double n = static_cast<double>(window.size());
    conf /= n;
    int most = 0;
    for (const auto& [c, k] : count) most = std::max(most, k);
    // Text that reads as people's (callsigns, CQ, TEST, a report) may be
    // mostly short characters: a contest's "CQ II1X TEST" is 60 % E, I, S,
    // H, T and 5, more than noise keyed as Morse is allowed (on a user's
    // 40 m recordings, strong stations calling CQ were never read).
    const bool words = needPlausibleText && plausibleText(text);
    const bool usual = bad / n <= gate.maxBad && conf >= gate.minConf &&
                       static_cast<int>(distinct.size()) >= gate.minDistinct &&
                       (shortChars / n <= gate.maxShort || (words && shortChars / n <= kKeyedMaxShort)) &&
                       most <= gate.maxSame * n && (!needPlausibleText || words);
    // An emission measured as a keyed tone: real Morse traffic is often
    // short codes and many single E's or T's (a user's recording: "E RPTK E E
    // E E E TEJ R 853K", short characters 0.64, E half of them), which the
    // usual limits take for noise keyed as Morse; with that measurement and
    // a confident decoder they are wider, and no known words are needed.
    const bool keyed = !wordsOnly && keyedEvidence && keyingLooksLikeMorse() && bad / n <= gate.maxBad && conf >= kKeyedMinConf &&
                       static_cast<int>(distinct.size()) >= gate.minDistinct && shortChars / n <= kKeyedMaxShort &&
                       most <= kKeyedMaxSame * n && keyedText(text);
    const bool vouch = !wordsOnly && vouched() && bad / n <= gate.maxBad && conf >= kVouchedMinConf &&
                       static_cast<int>(distinct.size()) >= gate.minDistinct && most <= kKeyedMaxSame * n;
    if (usual || keyed || vouch) {
      passed = true;
      quality = gate.minConf > 0 ? conf : 1.0 - bad / n;
    }
  }
};

namespace {

// Morse: CwDecoder (core/src/cw.cpp), by maximum likelihood. Kept by
// frequency when its emission ends (park(), DecoderHost::parkCw): the
// detector ends an emission at a pause, so a station's transmission, or the
// two sides of a contact on one frequency, come as several emissions; the
// next one there continues with the speed, timing and levels learnt, and
// with the text read so far (and whether it passed its gate).
class CwCandidate : public Candidate {
 public:
  // (`searchHz`: how far from the centre the tone is looked for; 0: by the
  // emission's bandwidth.)
  CwCandidate(double rate, double audioCentre, double bandwidthHz, double searchHz = 0)
      : centre_(audioCentre), rate_(rate) {
    name = "CW";
    gate = {8, 0.25, 0.6, 5, 0.5};
    needPlausibleText = true;
    CwConfig c;
    c.sampleRate = rate;
    c.toneHz = audioCentre;
    // The emission's centre is the tone to a few hertz; both tones of Morse
    // sent by frequency shift may be one emission, 100 Hz either side.
    c.searchHz = searchHz > 0 ? searchHz : std::clamp(0.5 * bandwidthHz + 25.0, 45.0, 160.0);
    dec_ = std::make_unique<CwDecoder>(c);
  }
  void process(const float* a, std::size_t n) override {
    if (resumeFrom_ > 0) {
      // Continuing after a pause: audio the decoder heard already (the new
      // channel replays the time before its emission was confirmed) is
      // skipped, so nothing is read twice; a gap is bridged (beforeAudio).
      const double end = blockUtc_ + static_cast<double>(n) / rate_;
      if (end <= resumeFrom_) return;
      const auto skip = static_cast<std::size_t>(std::max(0.0, (resumeFrom_ - blockUtc_) * rate_));
      resumeFrom_ = 0;
      a += std::min(skip, n);
      n -= std::min(skip, n);
    }
    if (quiet_) {
      kept_.insert(kept_.end(), a, a + n);
      const auto most = static_cast<std::size_t>(kKeepSeconds * rate_);
      if (kept_.size() > most) kept_.erase(kept_.begin(), kept_.begin() + static_cast<std::ptrdiff_t>(kept_.size() - most));
      return;
    }
    dec_->process(a, n);
    drain();
    if (doubt_) judge();
  }
  // On top of a modem, with the station not seen, the decoder may come to read
  // the modem. One that has read its station listens on, but what it reads is
  // held back until its looks at the keying 4 s later still find Morse (a
  // weather report at a STANAG 4285's edge went on for two minutes unseen);
  // two that do not, or none for 8 s, and it is dropped. The decoder pauses
  // then (what is pending is decided, what was learnt is kept), and the audio
  // is only kept, the last few seconds, to go on from.
  void quiet(bool unseen) {
    if (unseen == unseen_) return;
    unseen_ = unseen;
    if (unseen) {
      const CwStatus st = dec_->status();
      looks_ = st.looks, misses_ = 0, doubtFrom_ = provenAt_ = dec_->streamSeconds();
      doubt_ = passed;
      if (!doubt_) pauseNow();
      return;
    }
    if (quiet_) {
      quiet_ = false;
      dec_->process(kept_.data(), kept_.size());
      kept_.clear();
    }
    release(1e300);
    doubt_ = false;
    drain();
  }
  // No longer quiet, without what was kept: the emission has ended.
  void wake() {
    quiet_ = unseen_ = false;
    kept_.clear();
    release(1e300);
    doubt_ = false;
  }
  // At the end of the emission: decides what is pending, keeps what was learnt.
  void flush() override {
    dec_->pause();
    drain();
  }
  bool keyingLooksLikeMorse() const override {
    const CwStatus st = dec_->status();
    return st.morse >= 5 && st.perMark >= 0.15;
  }
  // Its decoder's key-down tone, from the channel's centre (0 if not found).
  double toneOffsetHz() const {
    const CwStatus st = dec_->status();
    return st.toneHz > 0 ? st.toneHz - centre_ : 0.0;
  }
  // Continued in a channel centred `shiftHz` from the last one's centre;
  // its last audio ended at `lastUtc`.
  void resume(double shiftHz, double lastUtc) {
    wake();
    dec_->retune(shiftHz);
    resumeFrom_ = lastUtc;
  }
  // A lock's: the station is `offsetHz` from the channel's centre now
  // (CwDecoder::expectTone).
  void expectTone(double offsetHz) { dec_->expectTone(offsetHz); }
  // (CwDecoder::limitSearch)
  void limitSearch(double hz) { dec_->limitSearch(hz); }
  bool hasTone() const { return dec_->status().toneHz > 0; }
  // The gap until the new channel's first audio: a short one is filled with
  // silence (the decoder reads on as if there had been no pause), a longer
  // one ends the stretch (pause(): what is pending is decided).
  void beforeAudio(double utc) override {
    blockUtc_ = utc;
    if (resumeFrom_ <= 0 || utc < resumeFrom_) return;  // (an overlap: process() skips it)
    const double gap = utc - resumeFrom_;
    resumeFrom_ = 0;
    if (gap > 4.0) {
      dec_->pause();
      drain();
    } else if (gap > 0) {
      const std::vector<float> zeros(static_cast<std::size_t>(gap * rate_), 0.0f);
      dec_->process(zeros.data(), zeros.size());
      drain();
    }
  }
  // Parked: where its audio ended, in its decoder's stream time. The
  // decoder reads a few seconds behind the audio, so characters it decides
  // after the station's next emission began may still be the last one's.
  void parkedAt() { parkStream_ = dec_->streamSeconds(); }
  // Morse by frequency shift, this emission its key-up tone.
  bool keyUpTone() const { return dec_->status().ownToneIsSpace; }
  // A marker's station: its speed as learnt before (before any audio).
  void presetSpeed(double wpm) { dec_->presetSpeed(wpm); }
  // The speed now (0 until measured).
  double wpm() const { return dec_->status().wpm; }
  // Set by the host: another session reads the key-down tone.
  bool otherReadsIt = false;
  // Its decoder found Morse's timing, whatever the words: the keying fits it
  // far better than random data's timing or none (CwStatus::morse), and each
  // mark of it does its part (perMark: on the user's recordings 0.28 to 0.51
  // for Morse, also weak, in Russian and in letter groups, which fail every
  // word test; under 0.2 for data signals, modems' lines and fading carriers,
  // which can add up too in minutes). At the ends of the speed range, where
  // such things fit best, more is asked.
  // Or Morse sent by frequency shift with Morse's timing: two tones keyed in
  // turn, element by element.
  bool vouched() const override {
    const CwStatus st = dec_->status();
    if (st.chars < 12) return false;
    if (st.fskMorseTiming && st.timingFit >= 0.85) return true;
    const bool usual = st.wpm >= 9 && st.wpm <= 45;
    return st.bothMarks && st.morse >= (usual ? 20.0 : 80.0) && st.perMark >= (usual ? 0.23 : 0.3);
  }
  bool refuted() const override { return dec_->status().morse <= -15; }
  double readAgo() const override {
    if (quiet_ || (doubt_ && misses_ > 0)) return -1;
    const CwStatus st = dec_->status();
    if (st.lately < 5.0 || st.readTo <= 0 || st.shadow || (st.ownToneIsSpace && otherReadsIt)) return -1;
    return std::max(0.0, dec_->streamSeconds() - st.readTo);
  }

 private:
  void drain() {
    const CwStatus st = dec_->status();
    // The key-up tone of Morse by frequency shift when another session
    // reads the key-down one (the same text); a station's shadow.
    const bool silent = (st.ownToneIsSpace && otherReadsIt) || st.shadow;
    for (const auto& ch : dec_->take()) {
      if (silent) continue;
      if (doubt_ && ch.time > doubtFrom_) {
        held_.push_back(ch);
        continue;
      }
      addChar(ch.text.c_str(), ch.confidence, ch.text == "*");
      // Sent before the pause: the earlier emission's text (publishEarlier).
      if (!passed && !earlier.empty() && parkStream_ >= 0 && ch.time <= parkStream_) pieceStart = text.size();
    }
  }
  void pauseNow() {
    quiet_ = true;
    dec_->pause();
    drain();
  }
  // What was held back up to `stream` seconds is given out.
  void release(double stream) {
    std::size_t k = 0;
    for (; k < held_.size() && held_[k].time <= stream; ++k) addChar(held_[k].text.c_str(), held_[k].confidence, held_[k].text == "*");
    held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(k));
  }
  // Listening on, unseen: is it still the station?
  void judge() {
    const CwStatus st = dec_->status();
    const double now = dec_->streamSeconds();
    if (st.looks != looks_) {
      looks_ = st.looks;
      if (st.lastLook >= 1.0) {
        misses_ = 0;
        provenAt_ = now;
        release(now - 4.0);
      } else {
        ++misses_;
      }
    }
    if (misses_ < 2 && now - provenAt_ <= 8.0) return;
    held_.clear();
    pauseNow();
    held_.clear();
    doubt_ = false;
  }
  static constexpr double kKeepSeconds = 3.0;
  bool unseen_ = false;   // the detector has not seen the station for a while
  bool doubt_ = false;    // ... and the decoder listens on
  double doubtFrom_ = 0;  // stream time since when: what was sent before is the station's
  std::uint64_t looks_ = 0;
  int misses_ = 0;        // looks in a row that found no Morse
  double provenAt_ = 0;   // stream time of the last one that did
  std::vector<CwChar> held_;
  bool quiet_ = false;    // ... or pauses
  std::vector<float> kept_;
  double parkStream_ = -1;
  std::unique_ptr<CwDecoder> dec_;
  double centre_, rate_;
  double resumeFrom_ = 0;
  double blockUtc_ = 0;  // UTC of the block process() gets next
};

class PskCandidate : public Candidate {
 public:
  PskCandidate(double rate, psk::Mode mode, double audioCentre, const std::string& label) {
    name = label;
    // The decoder's quality (consistency of the phase changes) must be high
    // as well: BPSK carrying no Varicode still opens its squelch. QPSK's
    // quality (the fourth power of the phase change) reads much lower on a
    // weak signal its convolutional code still decodes cleanly (0.2-0.4 at
    // 3 kHz SNRs where BPSK of the same rate reads 0.8), so its squelch and
    // gate are lower; the text must still read like radio traffic.
    const bool qpsk = psk::IsQpsk(mode);
    gate = {8, 0.1, qpsk ? 0.25 : 0.5, 4, 1.0};
    needPlausibleText = true;
    dec_.Configure(rate, mode);
    dec_.Tune(audioCentre);
    dec_.SetAfc(true);
    if (qpsk) dec_.SetSquelch(0.25f);
    dec_.SetCharCallback([this](char c) {
      const char s[2] = {c, 0};
      addChar(s, dec_.Quality(), false);
    });
  }
  void process(const float* a, std::size_t n) override { dec_.Process(a, n, 1); }
  // QPSK: the Viterbi decoder still holds the last 32 symbols' bits.
  void flush() override { dec_.Flush(); }

 private:
  psk::Decoder dec_;
};

// SITOR-B with the NAVTEX message layer: named NAVTEX once a message
// header ("ZCZC B1B2B3B4") has been received.
class SitorCandidate : public Candidate, navtex::DecoderSink {
 public:
  SitorCandidate(double rate, double audioCentre) {
    name = "SITOR-B";
    gate = {10, 0.15, 0.0, 4, 1.0};
    navtex::DecoderConfig c;
    c.sampleRate = rate;
    c.minCentreHz = audioCentre - 250;
    c.maxCentreHz = audioCentre + 250;
    c.fixedCentreHz = audioCentre;
    dec_.configure(c);
    dec_.setSink(this);
  }
  void process(const float* a, std::size_t n) override { dec_.process(a, n); }
  void flush() override { dec_.flush(); }
  void onCharacter(const navtex::DecodedChar& c) override {
    if (c.inMessage) name = "NAVTEX";
    addChar(c.text, c.confidence, std::strcmp(c.text, "*") == 0);
  }

 private:
  navtex::NavtexDecoder dec_;
};

class RttyCandidate : public Candidate, navtex::DecoderSink {
 public:
  RttyCandidate(double rate, double baud, double shift, double audioCentre, const char* label) {
    name = label;
    gate = {10, 0.2, 0.0, 4, 1.0};
    needPlausibleText = true;
    navtex::FskConfig c;
    c.mode = navtex::FskMode::Rtty;
    c.sampleRate = rate;
    c.baud = baud;
    c.shiftHz = shift;
    c.minCentreHz = audioCentre - shift / 2 - 150;
    c.maxCentreHz = audioCentre + shift / 2 + 150;
    c.fixedCentreHz = audioCentre;
    dec_.configure(c);
    dec_.setSink(this);
  }
  void process(const float* a, std::size_t n) override { dec_.process(a, n); }
  void flush() override { dec_.flush(); }
  void onCharacter(const navtex::DecodedChar& c) override {
    addChar(c.text, c.confidence, std::strcmp(c.text, "*") == 0);
  }

 private:
  navtex::FskDecoder dec_;
};

class AleCandidate : public Candidate, navtex::AleSink {
 public:
  AleCandidate(double rate, bool g2, int viewIndex) {
    name = g2 ? "ALE 2G" : "ALE 3G";
    view = viewIndex;
    navtex::AleConfig c;
    c.sampleRate = rate;
    c.enable2g = g2;
    c.enable3g = !g2;
    c.enable4g = !g2;
    // 3G/4G: a burst whose preamble (a known sequence) was found but whose
    // data failed its CRC still identifies the waveform. The decoder tells
    // an intact burst (every received coded bit on the code word decoded:
    // encrypted by linking protection, or not made to the standard; so far
    // every real 3G/4G sample) from one too weak or damaged.
    c.showFailed = !g2;
    dec_.configure(c);
    dec_.setAleSink(this);
  }
  void process(const float* a, std::size_t n) override { dec_.process(a, n); }
  void flush() override { dec_.flush(); }
  void onAle(const navtex::AleEvent& e) override {
    if (e.kind != navtex::AleEvent::Frame2g && e.kind != navtex::AleEvent::Pdu && e.kind != navtex::AleEvent::Failed)
      return;
    name = e.generation == navtex::AleGeneration::G2 ? "ALE 2G"
           : e.generation == navtex::AleGeneration::G3 ? "ALE 3G"
                                                        : "ALE 4G";
    if (e.kind == navtex::AleEvent::Failed) {
      // (recognised: a burst whose structure is known but whose coding is
      // not public, such as STANAG 4538's BW5; the decoder says which.)
      std::string line = e.recognised ? std::string(e.text)
                         : std::string(e.waveform) +
                               (e.intact ? " burst received intact, data encrypted (linking protection) or not to the standard"
                                         : " burst, data not decoded (too weak or damaged)");
      addLine(line, 0.5 * e.quality);
    } else {
      addLine(e.text, e.quality);
    }
  }

 private:
  navtex::AleDecoder dec_;
};

// GMDSS digital selective calling: calls are reported only with their
// error-check character right, so each is believed at once.
class DscCandidate : public Candidate {
 public:
  DscCandidate(double rate, double audioCentre) : dec_(rate, audioCentre) { name = "DSC"; }
  void process(const float* a, std::size_t n) override {
    dec_.process(a, n);
    for (const auto& call : dec_.take()) addLine(call, 1.0);
  }
  void flush() override {}

 private:
  DscDecoder dec_;
};

// HFDL: every report is a PDU whose frame check is right. Listens to the
// view with the middle of the emission at 1800 Hz, where the subcarrier is.
class HfdlCandidate : public Candidate {
 public:
  explicit HfdlCandidate(double rate) : dec_(rate, 1800.0) {
    name = "HFDL";
    view = 1;
  }
  void process(const float* a, std::size_t n) override {
    dec_.process(a, n);
    for (const auto& pdu : dec_.take()) addLine(pdu, 1.0);
  }
  void flush() override {}

 private:
  HfdlDecoder dec_;
};

// Radiofax: named once the line rate is found (FaxDecoder), then every
// picture as it completes, and what there is of one when the emission ends.
class FaxCandidate : public Candidate {
 public:
  // In a session of ALE's width the signal's middle is at 1800 Hz in the
  // second view.
  FaxCandidate(double rate, double audioCentre, bool wide) : dec_(rate, wide ? 1800.0 : audioCentre) {
    name = "FAX";
    view = wide ? 1 : 0;
  }
  void process(const float* a, std::size_t n) override {
    dec_.process(a, n);
    if (dec_.recognised() && !named_) {
      named_ = true;
      char b[96];
      std::snprintf(b, sizeof b, "radiofax, %d lines a minute: receiving the picture", dec_.linesPerMinute());
      addLine(b, 1.0);
    }
    for (const auto& im : dec_.take()) picture(im);
  }
  void flush() override {
    if (auto im = dec_.finish()) picture(im);
  }
  bool receivesPicture() const override { return dec_.started(); }

 private:
  void picture(const std::shared_ptr<FaxImage>& im) {
    char b[160];
    std::snprintf(b, sizeof b, "[picture] %d lines at %d a minute, IOC %d%s", im->height, im->linesPerMinute, im->ioc,
                  im->phased ? "" : " (no phasing lines received: the picture is cut where reception began)");
    images.push_back(im);
    addLine(b, 1.0);
  }
  FaxDecoder dec_;
  bool named_ = false;
};

// SSTV: named when a picture's header (its parity right) or its train of
// sync pulses is found; then the picture.
class SstvCandidate : public Candidate {
 public:
  // (As FaxCandidate: in a session of ALE's width the signal's middle is
  // at 1800 Hz in the second view. SSTV's middle, between 1200 and 2300 Hz,
  // is 1750 Hz.)
  SstvCandidate(double rate, double audioCentre, bool wide) : dec_(rate, (wide ? 1800.0 : audioCentre) - 1750.0) {
    name = "SSTV";
    view = wide ? 1 : 0;
  }
  void process(const float* a, std::size_t n) override {
    dec_.process(a, n);
    const std::string mode = dec_.mode();
    if (!mode.empty() && mode != named_) {
      named_ = mode;
      addLine("SSTV " + mode + (dec_.fromHeader() ? " (from its header)" : " (from its sync pulses: reception began inside the picture)") +
                  ": receiving the picture",
              1.0);
    }
    for (const auto& im : dec_.take()) picture(im);
  }
  void flush() override {
    if (auto im = dec_.finish()) picture(im);
  }
  bool receivesPicture() const override { return !named_.empty(); }

 private:
  void picture(const std::shared_ptr<FaxImage>& im) {
    char b[160];
    std::snprintf(b, sizeof b, "[picture] %s, %d x %d", im->what.c_str(), im->width, im->height);
    images.push_back(im);
    addLine(b, 1.0);
    named_.clear();
  }
  SstvDecoder dec_;
  std::string named_;
};

// Time signal stations: named once their seconds are found; then every
// minute of a time code (DCF77, MSF) whose checks all pass.
class TimeCandidate : public Candidate {
 public:
  TimeCandidate(double rate, double audioCentre, bool wide) : dec_(rate, wide ? 1800.0 : audioCentre) {
    name = "TIME";
    view = wide ? 1 : 0;
  }
  void process(const float* a, std::size_t n) override {
    dec_.process(a, n);
    for (const auto& line : dec_.take()) addLine(line, 1.0);
  }
  void flush() override {}

 private:
  TimeSignalDecoder dec_;
};

// DRM: recognised by its OFDM guard interval (DrmDetector), not decoded.
class DrmCandidate : public Candidate {
 public:
  DrmCandidate(double rate, double audioCentre, bool aleViews, double widthHz)
      : det_(rate, aleViews ? 1800.0 : audioCentre), width_(widthHz) {
    // Narrower than broadcasting: the timing is DRM's, the system may not be.
    name = widthHz >= 3200 ? "DRM" : "DRM-type OFDM";
    view = aleViews ? 1 : 0;
  }
  void process(const float* a, std::size_t n) override {
    det_.process(a, n);
    if (det_.mode() && !named_) {
      named_ = true;
      const std::string mode(1, det_.mode());
      if (width_ >= 3200)
        addLine("DRM robustness mode " + mode + ": OFDM digital broadcasting; the programme is not decoded", 1.0);
      else
        addLine("OFDM with the timing of DRM's robustness mode " + mode + ", in about " +
                    std::to_string(static_cast<int>(width_ / 100) * 100) +
                    " Hz: the amateur WinDRM and EasyPal (digital pictures and files) use it, other systems may too; content not decoded",
                1.0);
    }
  }
  void flush() override {}

 private:
  DrmDetector det_;
  double width_;
  bool named_ = false;
};

// An AM station (double sideband with carrier, broadcasting): the detector
// found it, a carrier with alike sidebands either side (Detector, AM
// stations); named here. The programme is not decoded.
class AmCandidate : public Candidate {
 public:
  AmCandidate(double rate) : rate_(rate) { name = "AM"; }
  void station(double carrierHz, double sideHz) {
    carrierHz_ = carrierHz;
    sideHz_ = sideHz;
  }
  void process(const float*, std::size_t n) override {
    heard_ += static_cast<double>(n) / rate_;
    if (named_ || heard_ < 0.5) return;
    named_ = true;
    char b[200];
    std::snprintf(b, sizeof b,
                  "AM broadcast: carrier at %.2f kHz with alike sidebands either side (about %.1f kHz each); listen in AM",
                  carrierHz_ / 1e3, sideHz_ / 1e3);
    addLine(b, 1.0);
  }
  void flush() override {}

 private:
  double rate_, heard_ = 0, carrierHz_ = 0, sideHz_ = 0;
  bool named_ = false;
};

// Voice on a frequency the user set a sideband for ("Voice LSB"), where the
// voice finder has not recognised one (yet): said so, with the dial at that
// edge of its band.
class ChosenVoiceCandidate : public Candidate {
 public:
  ChosenVoiceCandidate(double rate, const std::string& mode) : rate_(rate), mode_(mode) { name = mode == "AM" ? "AM" : "Voice"; }
  void station(double loHz, double hiHz) {
    dialHz_ = mode_ == "USB" ? loHz - 200.0 : mode_ == "LSB" ? hiHz + 200.0 : 0.5 * (loHz + hiHz);
  }
  void process(const float*, std::size_t n) override {
    heard_ += static_cast<double>(n) / rate_;
    if (named_ || heard_ < 2.0) return;
    named_ = true;
    char b[200];
    std::snprintf(b, sizeof b, "Voice (%s), as you set it for this frequency: dial about %.1f kHz; listen in %s", mode_.c_str(), dialHz_ / 1e3, mode_.c_str());
    addLine(b, 1.0);
  }
  void flush() override {}

 private:
  double rate_, heard_ = 0, dialHz_ = 0;
  std::string mode_;
  bool named_ = false;
};

// Voice (SSB): recognised as speech by its pitch, pauses and moving
// spectrum, with its sideband when the edge left by the suppressed carrier
// shows it (core/src/voice.cpp). Nothing is decoded here.
class VoiceCandidate : public Candidate {
 public:
  VoiceCandidate(double rate, double audioCentre, double widthHz) : det_(rate, audioCentre, widthHz) { name = "Voice"; }
  void process(const float* a, std::size_t n) override {
    det_.process(a, n);
    if (det_.voice() && !named_) {
      named_ = true;
      const std::string side = det_.sideband();
      const VoiceMeasures& m = det_.measures();
      char detail[160];
      std::snprintf(detail, sizeof detail, " (voiced %.0f %%, pauses %.0f %%, spectral change %.2f)", 100 * m.voiced,
                    100 * m.pauses, m.flux);
      addLine("Voice (" + (side.empty() ? std::string("SSB, sideband not clear") : side) +
                  "): speech, by its pitch, pauses and moving spectrum" + detail,
              0.9);
    }
  }
  void flush() override {}

 private:
  VoiceDetector det_;
  bool named_ = false;
};

// A 7-bit constant-weight code (CIS-36-50 / CIS-50-50, the SITOR family of
// ARQ systems): recognised by the weight of its words, at a measured rate
// and shift. It names the code, not the system.
class ConstantWeightCandidate : public Candidate {
 public:
  ConstantWeightCandidate(double rate, double audioCentre, double baud, double shift) : baud(baud), det_(rate, audioCentre, baud, shift) {
    name = "4:3 code";
  }
  const double baud;
  void process(const float* a, std::size_t n) override {
    det_.process(a, n);
    const std::string found = det_.take();
    if (!found.empty()) addLine(found, 0.9);
  }
  void flush() override {}

 private:
  ConstantWeightDetector det_;
};

// A serial-tone modem recognised by the symbols it sends the same way every
// frame (SerialModemDetector): STANAG 4285's synchronisation, MIL-STD-188-
// 110A's probes. Believed at once, and named by what it found; the traffic
// is not decoded. It stops listening then (a broadcast runs for hours).
class SerialModemCandidate : public Candidate {
 public:
  SerialModemCandidate(double rate, double audioCentre) : det_(rate, audioCentre), rate_(rate), centre_(audioCentre) {
    name = "Serial modem";
  }
  void process(const float* a, std::size_t n) override {
    // STANAG 4285, once recognised: demodulated until its mode can be told
    // (Stanag4285Demodulator: 13 s for the long interleaver).
    if (demod_) {
      demod_->process(a, n);
      if (demod_->frames() >= Stanag4285Demodulator::kFramesNeeded) sayMode();
      return;
    }
    if (passed) return;
    det_.process(a, n);
    if (auto f = det_.take()) {
      name = f->mode;
      char b[480];
      if (f->byPreamble)
        std::snprintf(b, sizeof b, "%s recognised by %s: %s; carrier %+.0f Hz from the emission's centre; the traffic is not decoded",
                      f->mode.c_str(), f->detail.c_str(), f->preamble.c_str(), f->carrierHz - centre_);
      else
        std::snprintf(b, sizeof b,
                      "%s recognised by %s: score %.0f (%.0f times the median alignment's), carrier %+.0f Hz from the "
                      "emission's centre%s%s; the traffic is not decoded",
                      f->mode.c_str(), f->detail.c_str(), f->score, f->ratio, f->carrierHz - centre_,
                      f->preamble.empty() ? "" : "; its preamble: ", f->preamble.c_str());
      addLine(b, 0.9);
      if (f->mode == "STANAG 4285" && !modeTried_) {
        demod_ = std::make_unique<Stanag4285Demodulator>(rate_, f->carrierHz);
        if (!demod_->usable()) demod_.reset();
      }
    }
  }
  // At the end, what there is (the short interleaver's modes at least).
  void flush() override {
    if (demod_ && demod_->frames() >= Stanag4285Demodulator::kMinFrames) sayMode();
  }

 private:
  void sayMode() {
    modeTried_ = true;
    const Stanag4285Mode m = demod_->decide();
    demod_.reset();
    if (m.found()) addLine("STANAG 4285's data mode, found by decoding it: " + m.describe() + "; the traffic is not shown", 0.9);
  }
  SerialModemDetector det_;
  double rate_, centre_;
  std::unique_ptr<Stanag4285Demodulator> demod_;
  bool modeTried_ = false;
};

// Akula bursts: recognised by their published sync and end groups (the
// traffic is encrypted and not shown). Each report is believed at once.
class AkulaCandidate : public Candidate {
 public:
  AkulaCandidate(double rate, double audioCentre) : det_(rate, audioCentre) { name = "Akula"; }
  void process(const float* a, std::size_t n) override {
    det_.process(a, n);
    for (const auto& b : det_.take()) addLine(b, 1.0);
  }
  void flush() override {}

 private:
  AkulaDetector det_;
};

}  // namespace

// --- Sessions ---------------------------------------------------------------

// A serial modem's band measured as no known modulation is measured again, on
// what follows (it may have been in a fade): so many times in all.
constexpr int kMeasurements = 3;
// Telegraphs: looked for in emissions up to so wide (the band holding 99 % of
// their power); believed when the same was measured for so long; one known is
// looked for that long after it was last recognised, and given up when what
// is there has not been it for so long.
constexpr double kTelegraphBandHz = 1700.0;
constexpr double kTelegraphSureSeconds = 6.0;
constexpr double kTelegraphClearSeconds = 2.0;  // ... of a clear one (kTelegraphClear)
constexpr double kTelegraphClear = 0.88;
constexpr double kTelegraphKeepSeconds = 180.0;
constexpr double kTelegraphTestSeconds = 20.0;
constexpr double kModemBandHz = 1000.0;

// A serial modem's session begins as soon as the finder knows of the modem,
// often before its whole band was seen: undecided after kMoveAfterSeconds,
// with the band's middle further than kMoveHz from its channel's, it starts
// over there, afresh; kMoves times. (A MIL-STD-188-110A net on a user's
// recording, its session begun 190 Hz off, was recognised only so.)
constexpr double kMoveHz = 130.0;
constexpr double kMoveAfterSeconds = 5.0;
constexpr int kMoves = 2;

static bool isModem(const Emission& e) { return e.wide.id != 0 && e.wide.kind == WideSignal::Kind::Modem; }
static bool isTelegraph(const Emission& e) { return e.wide.id != 0 && e.wide.kind == WideSignal::Kind::Telegraph; }
// A 2G ALE call found by its eight tones: their middle is 1625 Hz above the dial.
static bool isAleCall(const Emission& e) { return e.wide.id != 0 && e.wide.kind == WideSignal::Kind::Ale; }
constexpr double kAleMiddleHz = 1625.0;
static double decodingBand(const Emission& e);
// A modem that is one for its decoders too: most of its power not in a line
// (a Morse beacon whose keying repeats, with its key clicks, was taken for a
// modem; its session, a Morse decoder's, must stay on the beacon).
static bool modemWide(const Emission& e) { return isModem(e) && decodingBand(e) >= kModemBandHz; }
// Too wide for a narrow mode's decoder, whatever the user named near it (a
// marker's decoder is for 1.5 kHz either side of it: a Morse marker took the
// STANAG 4285 its station was on top of, on a user's receiver).
static bool wideForNarrow(const Emission& e) { return modemWide(e) || (!e.overlaid && e.bandwidthHz() >= 2000.0); }
// A decoder of a mode a few hundred hertz wide at most.
static bool narrowMode(const std::string& n) {
  return n == "CW" || n == "SITOR-B" || n == "DSC" || n.rfind("PSK", 0) == 0 || n.rfind("QPSK", 0) == 0 || n.rfind("RTTY", 0) == 0;
}

struct DecoderHost::Session {
  Emission emission;
  int channel = -1;
  struct View {
    Nco nco;
    std::vector<float> audio;
  };
  std::vector<View> views;
  std::vector<std::unique_ptr<Candidate>> candidates;
  std::vector<std::string> plan;  // candidate kinds started (candidatesFor names)
  bool ale = false;
  double width = 0;
  Candidate* winner = nullptr;
  bool firstSent = false;
  double lastUtc = 0;
  std::unique_ptr<FeatureMeter> meter;  // on view 0
  std::unique_ptr<TelegraphMeter> telegraph;  // ... is it one (narrow emissions)?
  int telegraphLooks = 0;               // ... its looks noted so far (noteTelegraphs)
  bool telegraphic = false;             // begun for a telegraph known, on its middle
  double meterUtc = -1;                 // the first audio in it
  double audioCentre = 0;               // where the emission's middle lies in it
  int measurements = 0;                 // made so far (reportFeatures)
  bool measured = false;                // features reported, no more to come
  bool measuredTried = false;           // decoders for the measured parameters started (RTTY, PSK)
  double startedUtc = -1;               // first audio (up to 6.5 s before it was made)
  double madeUtc = 0;                   // when it was made
  double cpu = 0;                       // seconds of processing so far
  bool chosen = false;                  // its decoder is the one a window of the user names
  std::string marker;                   // ... a marker's window (its id), else ""
  double channelHz = 0;                 // the frequency its channel is centred on
  bool morseOnly = false;               // the Morse band service's: a Morse decoder only, outside maxSessions
  bool interference = false;            // labelled interference near the receiver: ends, no new session
};

// A Morse decoder whose emission ended (DecoderHost::parkCw).
struct DecoderHost::ParkedCw {
  double toneHz = 0;     // its key-down tone (RF)
  double channelHz = 0;  // the centre of the channel it listened to
  double lastUtc = 0;    // its last audio
  double untilUtc = 0;   // kept until
  uint64_t emissionId = 0;
  double emissionHz = 0;
  bool firstSent = false;
  std::string marker;    // a marker's: kept until its station comes back
  bool published = false;  // ... what it held published (after kParkSeconds)
  std::unique_ptr<Candidate> candidate;
};
// How long a Morse decoder waits for its station to come back, and how many wait.
constexpr double kParkSeconds = 90.0;
constexpr std::size_t kMaxParked = 64;

// The mode a window's or marker's voice decoder asks for: "Voice LSB" ->
// "LSB"; "" for "Voice" (as found) and for decoders of anything else.
static std::string chosenMode(const std::string& decoder) { return decoder.rfind("Voice ", 0) == 0 ? decoder.substr(6) : std::string(); }

// The family a decoder's name belongs to, for switching decoders off.
static std::string familyOf(const std::string& n) {
  if (n.find("PSK") != std::string::npos) return "PSK";
  if (n.rfind("RTTY", 0) == 0) return "RTTY";
  if (n.rfind("ALE", 0) == 0) return "ALE";
  if (n.rfind("DRM", 0) == 0) return "DRM";
  if (n.rfind("4:3 code", 0) == 0) return "4:3 code";
  if (n == "STANAG 4285" || n == "STANAG 4529" || n == "STANAG 4539" || n == "MIL-STD-188-110A") return "Serial modem";  // (what a "Serial modem" found)
  if (n == "Wideband data") return "Serial modem";
  if (n == "F1B") return "RTTY";
  if (n == "Interference") return "Interference";
  if (n == "NAVTEX") return "SITOR-B";
  if (n == "AM" || n.rfind("Voice", 0) == 0) return "Voice";  // (an AM station: switched off with voice)
  return n;
}

bool DecoderHost::disabled(const std::string& name) const { return cfg_.disabled.count(familyOf(name)) > 0; }

bool DecoderHost::knownInterference(double hz, double bwHz, double utc) const {
  if (!cfg_.interference || disabled("Interference") || ruleFor(hz)) return false;
  if (cfg_.frequencies && !cfg_.frequencies->lookup(hz - 100, hz + 100, 1, utc > 1e6 ? utc : -1).empty()) return false;
  return cfg_.interference->knownLine(hz, std::max(InterferenceModel::kExactToleranceHz, bwHz / 4));
}

void DecoderHost::setPolicy(const Config& p) {
  const bool rulesChanged = p.rules != cfg_.rules;
  const bool bandsChanged = p.disabled != cfg_.disabled || rulesChanged;
  const bool locksChanged = p.locks != cfg_.locks || p.disabled != cfg_.disabled;
  cfg_.rules = p.rules;
  cfg_.locks = p.locks;
  if (p.lockTiming) cfg_.lockTiming = p.lockTiming;
  if (rulesChanged) {
    // Sessions the old or new windows decide start again under the new ones
    // (from the emission's next update).
    for (auto it = sessions_.begin(); it != sessions_.end();) {
      auto next = std::next(it);
      // (A Morse decoder is kept for the emission's next session: a marker
      // saved or a window changed elsewhere does not lose its station's
      // tone, speed and levels.)
      if (it->second->chosen || ruleFor(it->second->emission)) endSession(it, true);
      it = next;
    }
  }
  cfg_.maxSessions = std::max(1, p.maxSessions);
  cfg_.measureUnknown = p.measureUnknown;
  cfg_.giveUpSeconds = p.giveUpSeconds;
  cfg_.minSnrDb = p.minSnrDb;
  cfg_.disabled = p.disabled;
  if (bandsChanged && centreSet_) {
    planFtx();
    planHfdl();
  }
  if (locksChanged) planLocks();
  enforce();
}

void DecoderHost::forgetLeft(uint64_t id) {
  const auto it = left_.find(id);
  if (it == left_.end()) return;
  ++leftBefore_[it->second];
  left_.erase(it);
}

void DecoderHost::ignore(uint64_t id) {
  left_[id] = 'i';
  auto it = byEmission_.find(id);
  if (it == byEmission_.end()) return;
  auto sit = sessions_.find(it->second);
  if (sit != sessions_.end()) endSession(sit);
}

void DecoderHost::prune(Session& s) {
  if (s.chosen) return;  // the user's choice, whatever is switched off
  for (auto c = s.candidates.begin(); c != s.candidates.end();) {
    if (disabled((*c)->name)) {
      if (s.winner == c->get()) s.winner = nullptr;
      c = s.candidates.erase(c);
    } else {
      ++c;
    }
  }
}

// A session doing a Morse decoder's work only: the band service's, or one
// whose winner is Morse (its other decoders were dropped). It does not count
// against maxSessions.
bool DecoderHost::light(const Session& s) const { return s.morseOnly || (s.winner && s.winner->name == "CW"); }

int DecoderHost::heavySessions() const {
  int n = 0;
  for (const auto& [id, s] : sessions_) n += light(*s) ? 0 : 1;
  return n;
}

int DecoderHost::lightSessions() const { return static_cast<int>(sessions_.size()) - heavySessions(); }

// The band service's session tried longest without reading Morse, if for
// kMinTrySeconds, makes room for another.
bool DecoderHost::evictUndecidedMorse() {
  auto oldest = sessions_.end();
  double oldestAge = kMinTrySeconds;
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
    const Session& s = *it->second;
    if (!s.morseOnly || s.winner || s.startedUtc < 0) continue;
    const double age = s.lastUtc - s.startedUtc;
    if (age >= oldestAge) oldest = it, oldestAge = age;
  }
  if (oldest == sessions_.end()) return false;
  left_[oldest->second->emission.id] = 'g';
  endSession(oldest);
  return true;
}

// A Morse station in a pause, the longest, gives its decoder to another;
// the decoder is parked, and resumes when the station is keyed again.
bool DecoderHost::evictPausedMorse() {
  auto best = sessions_.end();
  double longest = kPausedSeconds;
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
    const Session& s = *it->second;
    if (!light(s) || s.chosen) continue;
    const double paused = nowUtc_ - s.emission.endUtc;
    if (paused > longest) best = it, longest = paused;
  }
  if (best == sessions_.end()) return false;
  endSession(best, true);
  return true;
}

// A comb found: the steady lines measured before it, still on the air and
// on it, are labelled too, and their sessions end.
void DecoderHost::labelCombLines() {
  std::vector<MeasuredLine> lines;
  {
    std::lock_guard<std::mutex> l(linesMu_);
    // (Those gone from the air are forgotten.)
    measuredLines_.erase(std::remove_if(measuredLines_.begin(), measuredLines_.end(),
                                        [this](const MeasuredLine& m) { return !active_.count(m.id); }),
                         measuredLines_.end());
    if (!combsChanged_.exchange(false) || !cfg_.interference) return;
    lines = measuredLines_;
  }
  for (const auto& m : lines) {
    if (m.labelled || (left_.count(m.id) && left_[m.id] == 'x')) continue;
    InterferenceComb comb;
    if (!cfg_.interference->onComb(m.hz, &comb)) continue;
    const auto a = active_.find(m.id);
    emit(DecodeEvent{m.id, a->second.endUtc, "Interference", InterferenceModel::describe(comb), m.hz, 1.0, true, nullptr});
    left_[m.id] = 'x';
    auto b = byEmission_.find(m.id);
    if (b == byEmission_.end()) continue;
    auto it = sessions_.find(b->second);
    if (it != sessions_.end() && !it->second->winner) it->second->interference = true;
  }
  std::lock_guard<std::mutex> l(linesMu_);
  for (auto& m : measuredLines_)
    if (left_.count(m.id) && left_[m.id] == 'x') m.labelled = true;
}

void DecoderHost::enforce() {
  if (cfg_.interference) labelCombLines();
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    Session& s = *it->second;
    // Candidates of families now switched off go (a winner among them too).
    prune(s);
    char why = 0;
    const double age = s.startedUtc >= 0 ? s.lastUtc - s.startedUtc : 0;
    if (s.interference) why = 'x';  // interference near the receiver
    else if (s.candidates.empty() && s.measured) why = 'm';  // measured, nothing to decode it with
    else if (s.candidates.empty() && !cfg_.measureUnknown) why = 'm';
    else if (!s.winner && !s.chosen && !s.candidates.empty() && cfg_.giveUpSeconds > 0 && age > cfg_.giveUpSeconds &&
             (s.measured || s.morseOnly))
      why = 'g';
    if (why) {
      left_[s.emission.id] = why;
      auto next = std::next(it);
      endSession(it);
      it = next;
    } else {
      ++it;
    }
  }
  while (heavySessions() > cfg_.maxSessions && evictForDecodable()) {
  }
}

// On a busy band the sessions are all taken; without this the first
// emissions keep them (a carrier, a broadcaster's sideband tried as CW)
// and the later ones are never tried. The undecided session tried longest,
// if for kMinTrySeconds, makes room; it is given up.
bool DecoderHost::evictUndecided() {
  double minTry = kMinTrySeconds;
  if (cfg_.giveUpSeconds > 0) minTry = std::min(minTry, cfg_.giveUpSeconds);
  auto oldest = sessions_.end();
  double oldestAge = minTry;
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it) {
    const Session& s = *it->second;
    if (s.winner || s.chosen || s.startedUtc < 0 || s.morseOnly) continue;
    const double age = s.lastUtc - s.startedUtc;
    if (age >= oldestAge) oldest = it, oldestAge = age;
  }
  if (oldest == sessions_.end()) return false;
  left_[oldest->second->emission.id] = 'g';
  endSession(oldest);
  return true;
}

bool DecoderHost::evictAnyUnchosen() {
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it)
    if (!it->second->chosen && !it->second->winner && !it->second->morseOnly) {
      left_[it->second->emission.id] = 'g';
      endSession(it);
      return true;
    }
  return false;
}

const DecodeRule* DecoderHost::ruleFor(double hz) const {
  if (!cfg_.rules) return nullptr;
  const DecodeRule* best = nullptr;
  for (const auto& r : *cfg_.rules)
    if (hz >= r.loHz && hz <= r.hiHz && (!best || r.hiHz - r.loHz < best->hiHz - best->loHz)) best = &r;
  return best;
}

const DecodeRule* DecoderHost::ruleFor(const Emission& e) const {
  if (!cfg_.rules) return nullptr;
  const bool modem = wideForNarrow(e);
  const DecodeRule* best = nullptr;
  for (const auto& r : *cfg_.rules) {
    if (e.centreHz < r.loHz || e.centreHz > r.hiHz) continue;
    if (e.overlaid && r.hiHz - r.loHz > 1000.0 && !narrowMode(r.decoder)) continue;
    if (modem && narrowMode(r.decoder)) continue;
    if (!best || r.hiHz - r.loHz < best->hiHz - best->loHz) best = &r;
  }
  return best;
}

bool DecoderHost::excluded(double lo, double hi) const {
  const DecodeRule* r = ruleFor(0.5 * (lo + hi));
  return r && r->decoder == "none";
}

std::vector<std::string> DecoderHost::chosenDecoders() {
  return {"CW",     "PSK31",  "PSK63",   "PSK125",  "PSK250",  "PSK500", "QPSK31", "QPSK63",
          "QPSK125", "QPSK250", "QPSK500", "RTTY 45.45/170", "RTTY 50/450", "RTTY 50/85", "RTTY 75/850",
          "RTTY 100/850", "SITOR-B", "DSC", "ALE 2G", "ALE 3G/4G", "HFDL", "FAX", "SSTV", "TIME", "DRM", "Akula", "Serial modem", "Voice", "Voice USB", "Voice LSB", "Voice AM"};
}

bool DecoderHost::choosable(const std::string& n) {
  const auto list = chosenDecoders();
  if (std::find(list.begin(), list.end(), n) != list.end()) return true;
  double baud = 0, shift = 0;
  char rest = 0;
  return std::sscanf(n.c_str(), "RTTY %lf/%lf%c", &baud, &shift, &rest) == 2 && baud >= 30 && baud <= 300 &&
         shift >= 50 && shift <= 1100;
}

// The channel a decoder the user chose needs, beyond the emission's band.
static double chosenWidth(const std::string& n) {
  double baud = 0, shift = 0;
  if (std::sscanf(n.c_str(), "RTTY %lf/%lf", &baud, &shift) == 2) return shift + 400.0;
  if (n == "PSK500" || n == "QPSK500") return 1400;
  if (n == "PSK250" || n == "QPSK250") return 900;
  if (n == "FAX") return 1900;
  if (n == "SSTV") return 2200;
  if (n == "HFDL" || n == "DRM" || n == "Akula") return 2900;
  if (n == "Serial modem") return 3000;
  if (n.rfind("Voice", 0) == 0) return 3000;
  if (n == "SITOR-B" || n == "DSC") return 700;
  return 0;
}

// A lock's band: a Morse station's tone moves a few hertz from day to day
// (the detector puts 90 % of one station's emissions within 10 Hz of each
// other, on the user's recordings) and a little more with an old
// transmitter; the other decoders follow a signal only a little off.
double DecoderHost::lockWidth(const std::string& n) {
  if (n == "CW") return 300;
  if (n.rfind("ALE", 0) == 0) return 600;
  if (n == "PSK250" || n == "QPSK250" || n == "PSK500" || n == "QPSK500") return 400;
  return chosenWidth(n) >= 1900 ? 600 : 200;
}

bool DecoderHost::evictForDecodable() {
  for (auto it = sessions_.begin(); it != sessions_.end(); ++it)
    if (it->second->candidates.empty()) {
      left_[it->second->emission.id] = 'm';
      endSession(it);
      return true;
    }
  return false;
}


std::vector<std::string> DecoderHost::candidatesFor(double b) {
  std::vector<std::string> out;
  // Morse up to 700 Hz: the measured band of a strong, hard-keyed tone
  // (key clicks, the receiver's AGC pumping) is often several hundred hertz
  // wide; the decoder finds the tone itself, and its text gate keeps out
  // what other modes make of it.
  if (b <= 700) out.push_back("CW");
  // PSK (BPSK and QPSK, fldigi's modes). The measured band of a PSK signal
  // varies a lot with its level and the receiver; the symbol rate the
  // feature meter measures adds the decoders for that rate as well
  // (addMeasuredCandidates).
  if (b <= 250) {
    out.push_back("PSK31");
    out.push_back("PSK63");
    out.push_back("QPSK31");
    out.push_back("QPSK63");
    if (b >= 100) {
      out.push_back("PSK125");
      out.push_back("QPSK125");
    }
  }
  if (b >= 250 && b <= 800) {
    out.push_back("PSK250");
    out.push_back("QPSK250");
  }
  // (Below ALE's range: a session is either ALE, with its two audio views,
  // or not.)
  if (b >= 500 && b <= 1250) {
    out.push_back("PSK500");
    out.push_back("QPSK500");
  }
  // A keyed carrier: LF time stations, and the ticks of HF ones in a
  // narrow filter.
  if (b <= 700) out.push_back("TIME");  // (keying sidebands widen a strong one)
  if (b >= 200 && b <= 700) {
    out.push_back("SITOR-B");
    out.push_back("RTTY 45.45/170");
    out.push_back("DSC");
  }
  if (b >= 350 && b <= 900) out.push_back("RTTY 50/450");
  // Black to white is 800 Hz; a chart, mostly white, occupies less.
  if (b >= 500 && b < 1300) out.push_back("FAX");
  // 1200 Hz sync to 2300 Hz white.
  if (b >= 700 && b < 1300) out.push_back("SSTV");
  if (b >= 1300 && b <= 3600) {
    out.push_back("ALE 2G");
    out.push_back("ALE 3G/4G");
    if (b >= 1800) out.push_back("HFDL");  // (about 2.4 kHz wide)
    if (b <= 1900) out.push_back("FAX");   // (a strong one: its skirts count)
    if (b <= 2200) out.push_back("SSTV");
    out.push_back("TIME");                 // (an AM station's ticks)
    out.push_back("DRM");                  // (WinDRM, EasyPal: about 2.5 kHz)
  }
  // Serial-tone modems at 2400 Bd (STANAG 4285, 4539, MIL-STD-188-110A:
  // about 2.7 kHz; a weak one measures narrower) and STANAG 4529 at 1200 Bd
  // (1240 Hz).
  if (b >= 1000 && b <= 3600) out.push_back("Serial modem");
  // 500 Bd on a 1000 Hz shift occupies about 1.5 kHz (after ALE, which
  // decides the session's audio views).
  if (b >= 1100 && b <= 2200) out.push_back("Akula");
  // (Voice is found by the pipeline's VoiceFinder, in the whole band, with its
  // dial and sideband. The recogniser by pitch and pauses, "Voice", stays for
  // those who choose it: beside the finder it added the sidebands of
  // broadcasts and music as voices "with no clear sideband".)
  // Wider than every decoder above: DRM broadcasting (4.5 to 20 kHz).
  if (b > 3600) out.push_back("DRM");
  return out;
}

// The PSK decoder's mode for a candidate name ("PSK31" is BPSK31, as the
// mode is commonly called), false for other names.
static bool pskMode(const std::string& n, psk::Mode& mode) {
  static const std::pair<const char*, psk::Mode> kModes[] = {
      {"PSK31", psk::Mode::Bpsk31},   {"PSK63", psk::Mode::Bpsk63},   {"PSK125", psk::Mode::Bpsk125},
      {"PSK250", psk::Mode::Bpsk250}, {"PSK500", psk::Mode::Bpsk500}, {"QPSK31", psk::Mode::Qpsk31},
      {"QPSK63", psk::Mode::Qpsk63},  {"QPSK125", psk::Mode::Qpsk125}, {"QPSK250", psk::Mode::Qpsk250},
      {"QPSK500", psk::Mode::Qpsk500}};
  for (const auto& [name, m] : kModes)
    if (n == name) {
      mode = m;
      return true;
    }
  return false;
}

static std::unique_ptr<Candidate> makeCandidate(const std::string& n, double rate, double ac, double b) {
  if (n == "CW") return std::make_unique<CwCandidate>(rate, ac, b);
  psk::Mode mode;
  if (pskMode(n, mode)) return std::make_unique<PskCandidate>(rate, mode, ac, n);
  if (n == "SITOR-B") return std::make_unique<SitorCandidate>(rate, ac);
  if (n == "DSC") return std::make_unique<DscCandidate>(rate, ac);
  if (n == "Akula") return std::make_unique<AkulaCandidate>(rate, ac);
  if (n == "Serial modem") return std::make_unique<SerialModemCandidate>(rate, ac);
  if (n == "Voice") return std::make_unique<VoiceCandidate>(rate, ac, std::max(b, 1000.0));
  if (!chosenMode(n).empty()) return std::make_unique<ChosenVoiceCandidate>(rate, chosenMode(n));
  if (n == "AM") return std::make_unique<AmCandidate>(rate);
  if (n == "HFDL") return std::make_unique<HfdlCandidate>(rate);
  if (n == "FAX") return std::make_unique<FaxCandidate>(rate, ac, b >= 1300);
  if (n == "SSTV") return std::make_unique<SstvCandidate>(rate, ac, b >= 1300);
  if (n == "TIME") return std::make_unique<TimeCandidate>(rate, ac, b >= 1300);
  if (n == "DRM") return std::make_unique<DrmCandidate>(rate, ac, b >= 1300 && b <= 3600, b);
  double baud = 0, shift = 0;
  if (std::sscanf(n.c_str(), "RTTY %lf/%lf", &baud, &shift) == 2 && baud >= 30 && baud <= 300 && shift >= 50 && shift <= 1100)
    return std::make_unique<RttyCandidate>(rate, baud, shift, ac, n.c_str());
  if (std::sscanf(n.c_str(), "4:3 code %lf/%lf", &baud, &shift) == 2) return std::make_unique<ConstantWeightCandidate>(rate, ac, baud, shift);
  if (n == "ALE 2G") return std::make_unique<AleCandidate>(rate, true, 0);
  if (n == "ALE 3G/4G") return std::make_unique<AleCandidate>(rate, false, 1);
  return nullptr;
}

static std::atomic<int> gViewMisses{0};
int DecoderHost::viewMisses() { return gViewMisses.load(); }

// The band decoders are chosen and measured by: the one holding 99 % of
// the power (the detected band of a strong signal includes window skirts and
// key clicks).
static double decodingBand(const Emission& e) { return e.occupiedHz() > 0 ? e.occupiedHz() : e.bandwidthHz(); }

// Morse for an emission detected narrow whose 99 % band came out wide: that
// band is summed over the emission's life, and a moment of something wide
// at its start (a strong station's key clicks) left it at 1078 Hz around a
// Morse station detected 127 Hz wide on a user's contest recording, whose
// sessions got PSK500, fax, SSTV and voice decoders, never a Morse one.
// (Only Morse is added: taking the detected band for every decoder cost two
// thirds of the voice recognitions, whose emissions start narrow.) Up to
// 150 Hz detected and 1600 Hz of 99 % band: the contest recordings' Morse
// read this way was detected 31 to 140 Hz wide (half of it under 60 Hz),
// its 99 % band 700 to 1580 Hz. The narrow emissions of the busy 40 m voice
// recording, most of them inside voice signals, are detected wider (half
// over 136 Hz) and their 99 % band takes in the voice, up to 3 kHz: with
// 250 Hz and no upper limit, Morse decoders ran on 147 of them (2165 s of
// decoding, nothing read).
static bool narrowMorse(const Emission& e) {
  const double b = decodingBand(e);
  return e.bandwidthHz() > 0 && e.bandwidthHz() <= 150 && b > 700 && b <= 1600;
}

static bool isAle(const std::vector<std::string>& names) {
  return !names.empty() && names.front().rfind("ALE", 0) == 0;
}

// The decoders for a telegraph of a known rate and shift.
static std::vector<std::string> telegraphDecoders(const WideSignal& w) {
  char b[64];
  std::vector<std::string> out;
  // (On 170 Hz 50 Bd may be half of SITOR's 100, whose phasing has no single
  // bits; and 100 Bd twice RTTY's 50, with a stop bit of one and a half.)
  const bool hundred = (std::fabs(w.baud - 100.0) < 1.5 || std::fabs(w.baud - 50.0) < 0.8) && std::fabs(w.shiftHz - 170.0) < 20.0;
  if (hundred) out = {"SITOR-B", "DSC", "RTTY 50/170"};
  if (!hundred) {
    std::snprintf(b, sizeof b, "4:3 code %.4g/%.0f", w.baud, w.shiftHz);
    out.push_back(b);
  }
  std::snprintf(b, sizeof b, "RTTY %.4g/%.0f", w.baud, w.shiftHz);
  if (std::find(out.begin(), out.end(), b) == out.end()) out.push_back(b);
  return out;
}

void DecoderHost::startSession(const Emission& e) {
  // In a lock's band: the lock's decoder reads it.
  if (lockFor(e)) return;
  // Left before (given up, ignored, measured with nothing to decode it).
  auto left = left_.find(e.id);
  if (left != left_.end() && left->second != 'm') return;
  // In a pause: it gets a session when it is on the air again.
  if (nowUtc_ - e.endUtc > kPausedSeconds) return;
  // (Over a modem's whole band a weak one is below the noise, and still
  // recognised: the finder knows that it is there.)
  if (e.meanSnrDb < cfg_.minSnrDb - (isModem(e) || isAleCall(e) ? 10.0 : 0.0)) return;
  if (inFtxBand(e.loHz, e.hiHz)) return;
  // A window of the user's decides first: no session at all, or the
  // decoder it names and no other.
  const DecodeRule* rule = ruleFor(e);
  if (rule && rule->decoder == "none") return;
  const bool chosen = rule != nullptr;
  // Decoders are chosen by the band holding 99 % of the power (decodingBand).
  const double b = decodingBand(e);
  std::vector<std::string> names;
  double hintWidth = 0;
  if (chosen) {
    names = {rule->decoder};
    hintWidth = chosenWidth(rule->decoder);
  } else if (e.carrierHz > 0) {
    // An AM station (the detector found its carrier and both sidebands):
    // named, nothing else (each sideband looks like SSB voice).
    if (!disabled("AM")) names = {"AM"};
  } else if (isTelegraph(e)) {
    names = telegraphDecoders(e.wide);
    names.erase(std::remove_if(names.begin(), names.end(), [this](const std::string& n) { return disabled(n); }), names.end());
    hintWidth = e.wide.shiftHz + 500.0;
  } else if (isAleCall(e) && !disabled("ALE 2G")) {
    names = {"ALE 2G"};
  } else {
  names = candidatesFor(b);
  // On top of a modem: Morse (the detector found it by its keying). What
  // else a channel there holds is the modem, and no measure of it either.
  if (e.overlaid) names = {"CW"};
  if (narrowMorse(e) && std::find(names.begin(), names.end(), "CW") == names.end()) names.push_back("CW");  // (last: an ALE session stays one)
  names.erase(std::remove_if(names.begin(), names.end(), [this](const std::string& n) { return disabled(n); }), names.end());
  // Measured before, and still nothing to decode it with: not again.
  if (left != left_.end() && names.empty()) return;
  // A listed HFDL channel is decoded all the time (HfdlBand): not twice.
  if (inHfdlBand(e.loHz, e.hiHz)) names.erase(std::remove(names.begin(), names.end(), "HFDL"), names.end());
  // Decoders a frequency list names for this frequency, whatever the
  // bandwidth says (not into an ALE session, which has its own audio views).
  if (cfg_.frequencies && !isAle(names)) {
    for (const auto& l : cfg_.frequencies->lookup(e.loHz, e.hiHz, 3, e.startUtc > 1e6 ? e.startUtc : -1)) {
      std::string hint;
      if (l.mode == "NAVTEX / SITOR-B") hint = "SITOR-B", hintWidth = std::max(hintWidth, 600.0);
      else if (l.mode == "DSC-HF") hint = "DSC", hintWidth = std::max(hintWidth, 600.0);
      else if (l.mode == "CW" || l.mode.rfind("PSK", 0) == 0 || l.mode.rfind("QPSK", 0) == 0) hint = l.mode;
      else if (l.mode == "Time signal") hint = "TIME";
      else if (l.mode.rfind("RTTY", 0) == 0 && l.baud >= 30 && l.baud <= 300 && l.shiftHz >= 50 && l.shiftHz <= 1100) {
        char name[48];
        std::snprintf(name, sizeof name, "RTTY %g/%g", l.baud, l.shiftHz);
        hint = name;
        hintWidth = std::max(hintWidth, l.shiftHz + 400.0);
      }
      if (!hint.empty() && !disabled(hint) && std::find(names.begin(), names.end(), hint) == names.end()) names.push_back(hint);
    }
  }
  // Not in an emission detected much wider than a serial modem: one at its
  // edge would name the whole (a 17.7 kHz emission on a user's recording
  // was named for a STANAG 4285 at its edge).
  if (e.bandwidthHz() > 4000) names.erase(std::remove(names.begin(), names.end(), "Serial modem"), names.end());
  // A serial modem's whole band (2.7 kHz), measured narrower when weak.
  if (std::find(names.begin(), names.end(), "Serial modem") != names.end()) hintWidth = std::max(hintWidth, 3000.0);
  }
  // No decoder for it: still measured (FeatureMeter), if it fits a channel
  // and leaves a quarter of the sessions for emissions that can be decoded.
  if (names.empty() && (!cfg_.measureUnknown || b > 2600 || 4 * heavySessions() >= 3 * cfg_.maxSessions)) return;
  // Full: an emission that can be decoded takes the place of one that is
  // only being measured, or of one tried long enough without a result;
  // else it waits.
  // (One the user gave a decoder takes the place of any undecided one.)
  bool morseOnly = e.overlaid && !chosen;
  if (morseOnly && lightSessions() >= cfg_.maxSessions && !evictPausedMorse() && !evictUndecidedMorse()) return;
  if (!morseOnly && heavySessions() >= cfg_.maxSessions &&
      (names.empty() || (!evictForDecodable() && !evictUndecided() && !(chosen && evictAnyUnchosen())))) {
    // The Morse band service: one Morse may be, a decoder of its own
    // (no other decoders, no measuring), outside maxSessions.
    if (chosen || std::find(names.begin(), names.end(), "CW") == names.end()) return;
    if (lightSessions() >= cfg_.maxSessions && !evictPausedMorse() && !evictUndecidedMorse()) return;
    morseOnly = true;
    names = {"CW"};
  }
  // Part of a wider emission being decoded (one tone of an 8FSK signal,
  // keying sidebands): that session has it.
  for (const auto& [id, o] : sessions_)
    if (!chosen && !e.overlaid && !o->emission.wide.broad() && o->emission.bandwidthHz() > 3.0 * b && e.centreHz > o->emission.loHz - 150 &&
        e.centreHz < o->emission.hiHz + 150)
      return;
  // Conversely, a new wide emission takes over undecided narrow ones inside
  // it. (Not one on the air well before it: a burst over a station is not
  // the station; the detector keeps them apart. Nor when a modem's session
  // starts over: a Morse beacon on a modem it was taken for, its session
  // begun since, lost its decoder so.)
  const bool again = moved_.count(e.id) > 0;
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    const Emission& o = it->second->emission;
    if (!again && !o.overlaid && !it->second->winner && !e.wide.broad() && b > 3.0 * o.bandwidthHz() && o.centreHz > e.loHz - 150 && o.centreHz < e.hiHz + 150 &&
        o.startUtc > e.startUtc - 1.0) {
      auto next = std::next(it);
      dropSession(it);
      it = next;
    } else {
      ++it;
    }
  }

  auto s = std::make_unique<Session>();
  s->emission = e;
  s->madeUtc = nowUtc_;
  s->chosen = chosen;
  s->telegraphic = isTelegraph(e) && !chosen;
  if (rule) s->marker = rule->marker;
  s->ale = isAle(names);
  // Audio views: the emission centred at `audioCentre` (ALE: 2G tones are
  // centred at 1625 Hz, the 3G/4G carrier is at 1800 Hz).
  std::vector<double> centres = s->ale ? std::vector<double>{1625.0, 1800.0} : std::vector<double>{cfg_.audioCentre};
  // The decoders; one that listens to the second view (HFDL, a wide FAX,
  // SSTV, TIME or DRM: the emission's middle at 1800 Hz) gets it in any
  // session. (Without it, one chosen for a window read past the end of the
  // views and the program crashed, 2026-11-20.)
  std::vector<std::unique_ptr<Candidate>> made;
  for (const auto& n : names)
    if (auto c = makeCandidate(n, rate_, centres.front(), b)) made.push_back(std::move(c));
  for (const auto& c : made)
    if (c->view == 1 && centres.size() == 1) centres.push_back(1800.0);
  for (auto& c : made)
    if (auto* as = dynamic_cast<ChosenVoiceCandidate*>(c.get())) as->station(e.loHz, e.hiHz);
    else if (c->name == "AM") static_cast<AmCandidate*>(c.get())->station(e.carrierHz, 0.5 * e.bandwidthHz());
  // A Morse decoder kept from an emission that ended here continues.
  if (!s->ale)
    for (auto& c : made)
      if (c->name == "CW") {
        auto parked = takeParkedCw(e, b, s->marker);
        // A marker's station without a decoder kept: one at the speed it
        // was read at before.
        if (!parked && !s->marker.empty()) {
          auto known = markerWpm_.find(s->marker);
          const double wpm = known != markerWpm_.end() ? known->second : rule ? rule->wpm : 0.0;
          if (wpm > 0) static_cast<CwCandidate*>(c.get())->presetSpeed(wpm);
        }
        if (parked) {
          static_cast<CwCandidate*>(parked->candidate.get())->resume(e.centreHz - parked->channelHz, parked->lastUtc);
          c = std::move(parked->candidate);
          // What it holds unpublished is the earlier emissions' text.
          if (!c->passed) c->earlier.push_back({parked->emissionId, c->pieceStart, parked->emissionHz, parked->lastUtc});
        }
        c->pieceStart = c->text.size();
        break;
      }
  // The channel's flat passband stays inside (100 Hz, 2 * centre - 100 Hz)
  // of the audio. (Its 300 Hz raised-cosine skirts reach a little below
  // 0 Hz, where they fold back attenuated: harmless for these decoders.)
  // Narrow emissions get room to drift and for the wider candidates they
  // may grow into.
  const double maxWidth = 2.0 * (*std::min_element(centres.begin(), centres.end()) - 100.0);
  s->width = s->ale ? std::min(maxWidth, 3000.0) : std::min(maxWidth, std::max({b + 600.0, 1200.0, hintWidth}));
  // SSTV's sync pulses are 300 Hz below its black, where little of its
  // power is: the emission's centre is the picture's, and the channel must
  // reach down to them.
  if (!s->ale && std::find(names.begin(), names.end(), "SSTV") != names.end()) s->width = std::min(maxWidth, std::max(s->width, 2000.0));
  for (double ac : centres) {
    Session::View v;
    v.nco.setStep(2.0 * kPi * ac / rate_);
    s->views.push_back(std::move(v));
  }
  for (auto& c : made) {
    if (c->view >= static_cast<int>(s->views.size())) {  // (cannot happen: see above)
      ++gViewMisses;
      continue;
    }
    // The user said what it is: its text need not read like traffic.
    if (chosen) c->needPlausibleText = false;
    s->candidates.push_back(std::move(c));
  }
  s->plan = names;
  s->morseOnly = morseOnly;
  // (The band service's sessions are not measured: on a contest band that
  // would cost more than their decoders.)
  s->audioCentre = centres.front();
  if (!morseOnly) s->meter = std::make_unique<FeatureMeter>(rate_, s->audioCentre, 8.0, s->width);
  if (!morseOnly && !e.overlaid && !isModem(e) && e.carrierHz <= 0 && b <= kTelegraphBandHz && !disabled("RTTY"))
    s->telegraph = std::make_unique<TelegraphMeter>(rate_, s->audioCentre, s->width);
  const double width = s->width;
  // ALE is centred on the middle of its band (the 2G tones span 750-2500 Hz
  // around 1625 Hz; the power-weighted centre wanders with the symbols, and
  // the decoder tolerates only about +-120 Hz).
  // (A serial modem's: the middle of the band the finder has for it.)
  const double centre = modemWide(e)                      ? 0.5 * (e.loHz + e.hiHz)
                        : isAleCall(e) && s->ale       ? e.wide.dialHz + kAleMiddleHz
                        : s->telegraphic               ? 0.5 * (e.wide.loHz + e.wide.hiHz)
                        : s->ale && e.occupiedHz() > 0 ? 0.5 * (e.occLoHz + e.occHiHz)
                                                          : e.centreHz;
  s->channelHz = centre;
  const int channel = s->channel = ch_.addChannel(centre - centre_, width);
  byEmission_[e.id] = channel;
  sessions_.emplace(channel, std::move(s));
  // From before the emission was confirmed (the session must exist first:
  // the replay arrives through channelSamples).
  // (A telegraph's, begun over on its middle, from as far back as is kept; an
  // ALE session too: a call may be three seconds long, and was seen as one of
  // its tones first; one with an SSTV decoder too: a picture's header is one
  // tone, and names the mode. Not a known modem's: what was there before it
  // only confuses the recogniser of its probes.)
  const bool sstv = std::find(names.begin(), names.end(), "SSTV") != names.end();
  ch_.replay(channel, e.overlaid || isTelegraph(e) || isAleCall(e) || ((sessions_.at(channel)->ale || sstv) && !e.wide.id) ? std::clamp(nowUtc_ - e.startUtc + 0.3, kPreRollSeconds, kOverlaidPreRollSeconds) : kPreRollSeconds);
}

// Publishes the winner's text: everything when `all`, else complete lines,
// chunks of kChunk characters, or text that has waited long enough.
static void takeText(Candidate& c, bool all, double now, std::vector<std::string>& out) {
  while (!c.text.empty()) {
    std::size_t cut = std::string::npos;
    const std::size_t nl = c.text.find('\n');
    if (nl != std::string::npos) cut = nl;
    else if (c.text.size() >= kChunk) {
      const std::size_t sp = c.text.rfind(' ', kChunk);
      cut = sp != std::string::npos && sp > kChunk / 2 ? sp : kChunk;
      while (cut > 1 && cut < c.text.size() && inLetter(c.text[cut])) --cut;
    } else if (all) {
      cut = c.text.size();
    } else if (c.pendingSince >= 0 && now - c.pendingSince >= kPendingSeconds) {
      // Waited long enough: up to the last space, keeping a word being
      // received for the next piece.
      const std::size_t sp = c.text.rfind(' ');
      cut = sp != std::string::npos && sp > 0 ? sp : c.text.size();
      c.pendingSince = now;
    }
    if (cut == std::string::npos) break;
    std::string piece = c.text.substr(0, cut);
    // The separator cut at (a space or a line end) goes; a character cut
    // at stays for the next piece.
    const bool separator = cut < c.text.size() && (c.text[cut] == ' ' || c.text[cut] == '\n');
    c.text.erase(0, std::min(c.text.size(), cut + (separator ? 1 : 0)));
    while (!piece.empty() && piece.back() == ' ') piece.pop_back();
    while (!piece.empty() && piece.front() == ' ') piece.erase(0, 1);
    if (!piece.empty()) out.push_back(piece);
  }
  c.pendingSince = c.text.empty() ? -1 : (c.pendingSince < 0 ? now : c.pendingSince);
}

// A Morse decoder that passed after its station's pauses: the text it read
// in the earlier emissions goes to them, each its first (publishEarlier's
// pieces are those emissions' identification), before the rest is published
// for the session's own.
static void publishEarlier(Candidate& c, const std::function<void(const DecodeEvent&)>& emitFn) {
  if (!c.passed || c.earlier.empty()) return;
  for (std::size_t i = 0; i < c.earlier.size(); ++i) {
    const std::size_t from = std::min(c.earlier[i].at, c.text.size());
    const std::size_t to = std::min(i + 1 < c.earlier.size() ? c.earlier[i + 1].at : c.pieceStart, c.text.size());
    std::string piece = to > from ? c.text.substr(from, to - from) : std::string();
    while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\n')) piece.pop_back();
    while (!piece.empty() && (piece.front() == ' ' || piece.front() == '\n')) piece.erase(0, 1);
    if (!piece.empty())
      emitFn(DecodeEvent{c.earlier[i].emission, c.earlier[i].utc, c.name, piece, c.earlier[i].freqHz, c.quality, true, nullptr});
  }
  c.text.erase(0, std::min(c.pieceStart, c.text.size()));
  c.pieceStart = 0;
  c.earlier.clear();
}

// A piece of the winner's text as an event, with the picture it is about.
// Where what a session reads is sent: its emission's middle; 2G ALE, the middle
// of its eight tones, 1625 Hz above the dial (its power's wanders with them).
static double placeOf(const Emission& e, double channelHz, const Candidate& c) {
  if (c.name != "ALE 2G") return e.centreHz;
  return isAleCall(e) ? e.wide.dialHz + kAleMiddleHz : channelHz;
}

static DecodeEvent pieceEvent(Candidate& c, uint64_t id, double utc, const std::string& piece, double freq, bool first) {
  DecodeEvent e{id, utc, c.name, piece, freq, c.quality, first, nullptr};
  if (!c.images.empty() && piece.find("[picture]") != std::string::npos) {
    e.image = c.images.front();
    c.images.pop_front();
  }
  return e;
}

// --- FT8 / FT4 --------------------------------------------------------------

struct DecoderHost::FtxBand {
  double dialHz = 0;
  bool ft4 = false;
  bool wspr = false;         // a WSPR sub-band: 2-minute slots
  int channel = -1;
  Nco nco;
  double slotSeconds = 15;
  // Seconds of audio before and after the slot that are decoded with it.
  // The slots follow this PC's clock; a PC without internet (no time
  // synchronisation) can be seconds off, and SDRconnect's IQ arrives late,
  // so a slot's signals may begin seconds before or after where the clock
  // puts them. With FT8's margins they are found from about 6.7 s early to
  // 7.8 s late (FT4: 2.5 s early to 4.7 s late); no signal can be decoded in
  // two neighbouring slots.
  double before = 0, after = 0;
  long long slot = -1;       // the next slot to decode (UTC / slotSeconds)
  std::vector<float> audio;  // from audioUtc on, continuous (gaps as zeros)
  double audioUtc = 0;
  std::set<uint64_t> emissionsReported;
};

// A listed HFDL channel inside the band: decoded all the time, like the
// FT8 sub-bands, since its bursts are short and often too weak or too
// close together for the detector to hand each to a session in time.
struct DecoderHost::HfdlBand {
  double dialHz = 0;
  int channel = -1;
  Nco nco;
  std::unique_ptr<HfdlDecoder> dec;
  std::vector<float> audio;
  std::set<uint64_t> emissionsReported;
};

// --- Locks -------------------------------------------------------------------

// A lock's decoder reads from kLockLeadSeconds before the emission that
// opens it began (the detector's start of a weak one is a little late), out
// of the audio kept while nothing was in its band (the last
// kLockKeepSeconds), and stops kLockHoldSeconds after the last emission in
// its band ended (deciding what it still holds). Back after more than
// kLockRetoneSeconds, its Morse decoder's tone goes to where the detector
// has the station now.
constexpr double kLockLeadSeconds = 0.5;
constexpr double kLockKeepSeconds = 7.0;
constexpr double kLockHoldSeconds = 1.5;
constexpr double kLockRetoneSeconds = 30.0;
constexpr double kOverlaidSearchHz = 45.0;

struct DecoderHost::LockBand {
  DecodeLock lock;
  double width = 0;         // the band its emissions are in
  double channelWidth = 0;  // its channel's
  double audioCentre = 0;   // where the lock's frequency lies in its audio
  int channel = -1;         // -1: outside the receiver's band (or switched off)
  double channelAt = 0;     // the receiver's centre its channel was made for
  double channelMade = 0;   // ... and its width then
  struct View {
    Nco nco;
    std::vector<float> audio;
    std::deque<float> kept;  // while closed: the channel's latest audio
  };
  std::vector<View> views;
  std::unique_ptr<Candidate> dec;
  double keptEndUtc = -1;   // just after the last kept sample (the next samples should begin there, else what was kept goes)
  bool open = false;
  double closedUtc = -1;
  // The emissions in its band, noted before each block (noteLockEmissions).
  struct Seen {
    uint64_t id;
    double startUtc, endUtc, seenUtc, centreHz;
    bool ended, overlaid;
  };
  std::vector<Seen> seen;
  uint64_t reading = 0;     // the emission whose text it reads now (0: none yet)
  double readingHz = 0;
  std::set<uint64_t> sent;  // emissions given text (the first piece is their identification)
  double lastUtc = 0, startedUtc = -1;
  double wpmReported = 0;   // Morse: the speed last reported (Config::lockTiming)
  double cpu = 0;
};

class DecoderHost::FtxWorker {
 public:
  struct Job {
    double dialHz;
    bool ft4;
    double slotUtc;
    std::vector<float> audio;
    bool wspr = false;
  };
  struct Result {
    double dialHz;
    bool ft4;
    double slotUtc;
    FtxMessage msg;
    bool wspr = false;
  };

  FtxWorker() : thread_([this] { run(); }) {}
  ~FtxWorker() {
    {
      std::lock_guard<std::mutex> l(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    thread_.join();
  }
  void submit(Job j) {
    {
      std::lock_guard<std::mutex> l(mu_);
      jobs_.push_back(std::move(j));
    }
    cv_.notify_all();
  }
  std::vector<Result> take() {
    std::lock_guard<std::mutex> l(mu_);
    std::vector<Result> r;
    r.swap(results_);
    return r;
  }
  void wait() {
    std::unique_lock<std::mutex> l(mu_);
    idle_.wait(l, [this] { return jobs_.empty() && !busy_; });
  }
  void addUsage(std::map<std::string, double>& seconds) {
    std::lock_guard<std::mutex> l(mu_);
    if (ftxSeconds_ > 0) seconds["FT8/FT4 sub-bands"] += ftxSeconds_;
    if (wsprSeconds_ > 0) seconds["WSPR sub-bands"] += wsprSeconds_;
  }

 private:
  void run() {
    std::unique_lock<std::mutex> l(mu_);
    for (;;) {
      cv_.wait(l, [this] { return stop_ || !jobs_.empty(); });
      if (stop_) return;
      Job j = std::move(jobs_.front());
      jobs_.pop_front();
      busy_ = true;
      l.unlock();
      const auto t0 = std::chrono::steady_clock::now();
      auto took = [&t0] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); };
      if (j.wspr) {
        // (audioHz: the signal's middle; score: its SNR in 2500 Hz.)
        auto msgs = wsprDecode(j.audio, 12000);
        l.lock();
        wsprSeconds_ += took();
        for (auto& m : msgs) {
          FtxMessage f;
          f.text = m.text();
          f.audioHz = m.audioHz;
          f.dtSeconds = m.dtSeconds;
          f.score = static_cast<int>(std::lround(m.snrDb));
          results_.push_back({j.dialHz, false, j.slotUtc, std::move(f), true});
        }
        busy_ = false;
        if (jobs_.empty()) idle_.notify_all();
        continue;
      }
      // One decoder per sub-band: its callsign hash table follows the band.
      const long long key = std::llround(j.dialHz) * 2 + (j.ft4 ? 1 : 0);
      auto& dec = decoders_[key];
      if (!dec) dec = std::make_unique<FtxDecoder>(j.ft4);
      auto msgs = dec->decodeSlot(j.audio.data(), j.audio.size());
      l.lock();
      ftxSeconds_ += took();
      for (auto& m : msgs) results_.push_back({j.dialHz, j.ft4, j.slotUtc, std::move(m)});
      busy_ = false;
      if (jobs_.empty()) idle_.notify_all();
    }
  }

  std::mutex mu_;
  std::condition_variable cv_, idle_;
  std::deque<Job> jobs_;
  std::vector<Result> results_;
  std::map<long long, std::unique_ptr<FtxDecoder>> decoders_;  // worker thread only
  bool busy_ = false, stop_ = false;
  double ftxSeconds_ = 0, wsprSeconds_ = 0;  // processing time spent, under mu_
  std::thread thread_;
};

// --- Host -------------------------------------------------------------------

namespace {

// What one job of runPending() produces, handed on when all are done.
struct JobOutput {
  std::map<std::string, double> busy;
  double inside = 0;
  std::vector<DecodeEvent> events;
  std::vector<std::pair<uint64_t, EmissionFeatures>> features;
};
thread_local JobOutput* tlJob = nullptr;

}  // namespace

std::map<std::string, double>& DecoderHost::busyMap() { return tlJob ? tlJob->busy : busy_; }
double& DecoderHost::insideTime() { return tlJob ? tlJob->inside : inside_; }

void DecoderHost::runPending() {
  if (pending_.empty()) return;
  if (!locks_.empty()) noteLockEmissions();
  std::vector<std::pair<int, std::vector<Chunk>>> jobs;
  jobs.reserve(pending_.size());
  for (auto& p : pending_) jobs.emplace_back(p.first, std::move(p.second));
  pending_.clear();
  std::vector<JobOutput> out(jobs.size());
  const auto t0 = std::chrono::steady_clock::now();
  // The maps are only read meanwhile; each job changes its own session.
  pool_->run(jobs.size(), [&](std::size_t i) {
    tlJob = &out[i];
    const int id = jobs[i].first;
    auto hit = hfdl_.find(id);
    auto sit = sessions_.find(id);
    auto lit = lockChannels_.find(id);
    for (const Chunk& c : jobs[i].second) {
      if (hit != hfdl_.end()) hfdlSamples(*hit->second, c.samples.data(), c.samples.size(), c.firstSample);
      else if (sit != sessions_.end()) sessionSamples(*sit->second, c.samples.data(), c.samples.size(), c.firstSample);
      else if (lit != lockChannels_.end()) lockSamples(*lit->second, c.samples.data(), c.samples.size(), c.firstSample);
    }
    tlJob = nullptr;
  });
  noteTelegraphs();
  noteNotVoice();
  inside_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  for (JobOutput& o : out) {
    for (const auto& [k, v] : o.busy) busy_[k] += v;
    for (const auto& [id, f] : o.features)
      if (featuresFn_) featuresFn_(id, f);
    for (const DecodeEvent& e : o.events) deliver(e);
  }
  // A lock's Morse decoder that has its station's speed (reading Morse, not
  // something else in its band): kept for the next run.
  if (cfg_.lockTiming)
    for (auto& [id, b] : locks_) {
      if (!b->open || !b->dec || b->dec->name != "CW") continue;
      const auto* cw = static_cast<const CwCandidate*>(b->dec.get());
      const double wpm = cw->wpm();
      if (wpm > 0 && (cw->vouched() || cw->keyingLooksLikeMorse()) && std::fabs(wpm - b->wpmReported) >= 1.5) {
        b->wpmReported = wpm;
        cfg_.lockTiming(id, wpm);
      }
    }
}

DecoderHost::DecoderHost(Channelizer& channelizer, const Config& config)
    : ch_(channelizer), cfg_(config), rate_(channelizer.channelRate()) {
  // Room for a 1200 Hz channel above 100 Hz, and below 6 kHz.
  cfg_.audioCentre = std::clamp(cfg_.audioCentre, 700.0, 2500.0);
  // ft8_lib wants exactly 12 kHz; a rate that is not a multiple of a divisor
  // of 12 kHz gives channels slightly off it (Channelizer).
  if (rate_ != 12000.0) cfg_.ftx = false;
  if (cfg_.ftx) worker_ = std::make_unique<FtxWorker>();
  ch_.setHistorySeconds(kOverlaidPreRollSeconds);
  pool_ = std::make_unique<WorkerPool>(WorkerPool::threadsFor(cfg_.threads));
  ch_.setBlockDoneCallback([this] { runPending(); });
}

DecoderHost::~DecoderHost() {
  ch_.setBlockDoneCallback(nullptr);
  for (auto& [id, s] : sessions_) ch_.removeChannel(id);
  for (auto& [id, b] : ftx_) ch_.removeChannel(id);
  for (auto& [id, b] : hfdl_) ch_.removeChannel(id);
  for (auto& [id, b] : lockChannels_) ch_.removeChannel(id);
}

double DecoderHost::utcOf(uint64_t sample) const {
  return utcFn_ ? utcFn_(sample) : static_cast<double>(sample) / ch_.inputRate();
}

void DecoderHost::emit(const DecodeEvent& e) {
  if (tlJob) tlJob->events.push_back(e);
  else deliver(e);
}

void DecoderHost::deliver(const DecodeEvent& e) {
  if (e.decoder == "ALE 2G") aleRead_.insert(e.emissionId);
  if (decodeFn_) decodeFn_(e);
}

void DecoderHost::setCentre(double hz) {
  if (centreSet_ && hz == centre_) return;
  centreSet_ = true;
  while (!sessions_.empty()) endSession(sessions_.begin());
  expireParked(1e300);
  byEmission_.clear();
  for (const auto& [id, e] : active_) forgetLeft(id);
  active_.clear();
  centre_ = hz;
  planFtx();
  planHfdl();
  planLocks();
}

std::vector<double> DecoderHost::hfdlChannels() const {
  std::vector<double> out;
  for (const auto& [id, b] : hfdl_) out.push_back(b->dialHz);
  return out;
}

bool DecoderHost::inHfdlBand(double lo, double hi) const {
  for (const auto& [id, b] : hfdl_)
    if (hi >= b->dialHz + 200 && lo <= b->dialHz + 2700) return true;
  return false;
}

// One channel per frequency the lists give for HFDL (the dial frequency of
// an upper-sideband receiver: the subcarrier is 1440 Hz above), at most 16.
void DecoderHost::planHfdl() {
  runPending();
  for (auto& [id, b] : hfdl_) ch_.removeChannel(id);
  hfdl_.clear();
  if (!centreSet_ || !cfg_.frequencies || disabled("HFDL")) return;
  const double reach = 0.45 * ch_.inputRate();
  double last = -1;
  for (const auto& l : cfg_.frequencies->entries()) {
    if (l.mode != "HFDL" || l.hz == last) continue;
    if (l.hz + 150.0 - centre_ < -reach || l.hz + 2900.0 - centre_ > reach) continue;
    if (excluded(l.hz, l.hz + 2900.0)) continue;
    if (hfdl_.size() >= 16) break;
    last = l.hz;
    auto b = std::make_unique<HfdlBand>();
    b->dialHz = l.hz;
    // The channel is centred on the subcarrier; shifted up by 1800 Hz it
    // is audio with the subcarrier at 1800 Hz.
    b->nco.setStep(2.0 * kPi * 1800.0 / rate_);
    b->dec = std::make_unique<HfdlDecoder>(rate_, 1800.0);
    b->channel = ch_.addChannel(l.hz + 1440.0 - centre_, 3000.0);
    hfdl_.emplace(b->channel, std::move(b));
  }
}

void DecoderHost::hfdlSamples(HfdlBand& b, const cfloat* samples, std::size_t n, uint64_t firstSample) {
  const auto t0 = std::chrono::steady_clock::now();
  struct Account {
    std::map<std::string, double>& busy;
    double& inside;
    std::chrono::steady_clock::time_point t0;
    ~Account() {
      const double d = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      busy["HFDL channels"] += d;
      inside += d;
    }
  } account{busyMap(), insideTime(), t0};
  b.audio.resize(n);
  for (std::size_t i = 0; i < n; ++i) b.audio[i] = (samples[i] * b.nco.next()).real();
  b.dec->process(b.audio.data(), n);
  const auto pdus = b.dec->take();
  if (pdus.empty()) return;
  const double utc = utcOf(firstSample) + static_cast<double>(n) / rate_;
  const double freq = b.dialHz + 1440.0;
  for (const auto& text : pdus) {
    // The emission it belongs to: one over the subcarrier that was on the
    // air within the burst's length.
    uint64_t id = 0;
    for (const auto& [eid, e] : active_)
      if (freq >= e.loHz - 100 && freq <= e.hiHz + 100 && utc + 1 >= e.startUtc && utc <= e.endUtc + 6) {
        id = eid;
        break;
      }
    const bool first = id ? b.emissionsReported.insert(id).second : true;
    emit({id, utc, "HFDL", text, freq, 1.0, first, nullptr});
  }
}

// --- Locks -------------------------------------------------------------------

std::vector<std::string> DecoderHost::lockDecoders() {
  std::vector<std::string> out;
  for (const auto& n : chosenDecoders())
    if (lockable(n)) out.push_back(n);
  return out;
}

// Decoders that read text (or pictures): the ones that only name what they
// hear (voice, a time signal, DRM, a serial modem's kind) do so once.
bool DecoderHost::lockable(const std::string& n) {
  return choosable(n) && n.rfind("Voice", 0) != 0 && n != "TIME" && n != "DRM" && n != "Akula" && n != "Serial modem";
}

DecoderHost::LockBand* DecoderHost::lockFor(const Emission& e) const {
  LockBand* best = nullptr;
  for (const auto& [id, b] : locks_) {
    if (b->channel < 0 || !b->dec) continue;
    const double off = std::fabs(e.centreHz - b->lock.hz);
    if (off > 0.5 * b->width) continue;
    // Not something much wider that covers it (a voice, a radar's sweep, a
    // broadcast, a wideband modem): the lock's decoder would read that.
    if (e.wide.broad() || e.bandwidthHz() > std::max(1000.0, b->channelWidth)) continue;
    if (!best || off < std::fabs(e.centreHz - best->lock.hz)) best = b.get();
  }
  return best;
}

void DecoderHost::planLocks() {
  runPending();
  std::map<std::string, const DecodeLock*> want;
  if (cfg_.locks)
    for (const auto& l : *cfg_.locks)
      if (!l.id.empty() && l.hz > 0 && lockable(l.decoder)) want[l.id] = &l;
  auto dropChannel = [this](LockBand& b) {
    if (b.channel < 0) return;
    pending_.erase(b.channel);
    lockChannels_.erase(b.channel);
    ch_.removeChannel(b.channel);
    b.channel = -1;
  };
  // Gone, or given another decoder: what its decoder holds is published.
  for (auto it = locks_.begin(); it != locks_.end();) {
    auto w = want.find(it->first);
    if (w == want.end() || w->second->decoder != it->second->lock.decoder) {
      closeLock(*it->second);
      dropChannel(*it->second);
      it = locks_.erase(it);
    } else {
      ++it;
    }
  }
  const double reach = 0.45 * ch_.inputRate();
  for (const auto& [id, l] : want) {
    auto& slot = locks_[id];
    const bool fresh = !slot;
    if (fresh) slot = std::make_unique<LockBand>();
    LockBand& b = *slot;
    const double movedHz = fresh ? 0.0 : l->hz - b.lock.hz;
    b.lock = *l;
    b.width = l->widthHz > 0 ? std::clamp(l->widthHz, 20.0, 3000.0) : lockWidth(l->decoder);
    // Its audio as a session's: the lock's frequency at audioCentre (ALE:
    // the 2G tones around 1625 Hz, the 3G/4G carrier at 1800 Hz; a decoder
    // of the second view gets the middle at 1800 Hz there).
    const bool ale = l->decoder.rfind("ALE", 0) == 0;
    std::vector<double> centres = ale ? std::vector<double>{1625.0, 1800.0} : std::vector<double>{cfg_.audioCentre};
    const double maxWidth = 2.0 * (*std::min_element(centres.begin(), centres.end()) - 100.0);
    b.channelWidth = ale ? std::min(maxWidth, 3000.0) : std::min(maxWidth, std::max({b.width + 600.0, 1200.0, chosenWidth(l->decoder)}));
    const bool inside = centreSet_ && !disabled(l->decoder) && l->hz - 0.5 * b.channelWidth - centre_ >= -reach &&
                        l->hz + 0.5 * b.channelWidth - centre_ <= reach;
    if (!inside) {
      closeLock(b);
      dropChannel(b);
      continue;
    }
    // (Made again for another receiver centre, frequency or width: the decoder stays.)
    if (b.channel >= 0 && (b.channelAt != centre_ || movedHz != 0 || b.channelMade != b.channelWidth)) dropChannel(b);
    if (!b.dec) {
      // Morse: the tone looked for over the whole band. (Not at the speed
      // read last: on the user's recording of 2026-12-14 that was the
      // weak station's partner's, 23 WPM to its 20, and its first words
      // came out worse than with the speed measured from them.)
      if (l->decoder == "CW") {
        b.dec = std::make_unique<CwCandidate>(rate_, centres.front(), b.width, 0.5 * b.width);
      } else {
        b.dec = makeCandidate(l->decoder, rate_, centres.front(), std::max(b.width, chosenWidth(l->decoder)));
      }
      if (!b.dec) continue;
      adoptDecoder(b);
      if (b.dec->view == 1 && centres.size() == 1) centres.push_back(1800.0);
      b.views.clear();
      for (double ac : centres) {
        LockBand::View v;
        v.nco.setStep(2.0 * kPi * ac / rate_);
        b.views.push_back(std::move(v));
      }
      b.audioCentre = centres.front();
      if (b.dec->view >= static_cast<int>(b.views.size())) {  // (cannot happen: see above)
        ++gViewMisses;
        b.dec.reset();
        continue;
      }
    } else if (movedHz != 0 && b.dec->name == "CW") {
      // Its frequency changed: the station stays where it is in the audio.
      auto* cw = static_cast<CwCandidate*>(b.dec.get());
      if (cw->hasTone()) cw->expectTone(cw->toneOffsetHz() - movedHz);
    }
    if (b.channel < 0) {
      b.channel = ch_.addChannel(l->hz - centre_, b.channelWidth);
      b.channelAt = centre_;
      b.channelMade = b.channelWidth;
      b.keptEndUtc = -1;
      for (auto& v : b.views) v.kept.clear();
      lockChannels_[b.channel] = &b;
    }
  }
}

void DecoderHost::adoptDecoder(LockBand& b) {
  const bool cw = b.dec && b.dec->name == "CW";
  bool adopted = false;
  auto emitFn = [this](const DecodeEvent& ev) { emit(ev); };
  // Sessions of emissions in its band end: the lock reads them from now on.
  // A Morse decoder reading one (the winner, else one trying) goes on in the
  // lock with what it learnt, its text so far published first.
  for (auto it = sessions_.begin(); it != sessions_.end();) {
    auto next = std::next(it);
    Session& s = *it->second;
    if (s.ale || s.emission.wide.broad() || std::fabs(s.emission.centreHz - b.lock.hz) > 0.5 * b.width) {
      it = next;
      continue;
    }
    if (cw && !adopted) {
      auto c = std::find_if(s.candidates.begin(), s.candidates.end(), [&](const std::unique_ptr<Candidate>& x) {
        return x->name == "CW" && (!s.winner || s.winner == x.get());
      });
      if (c != s.candidates.end()) {
        Candidate& d = **c;
        if (d.passed) {
          publishEarlier(d, emitFn);
          std::vector<std::string> pieces;
          takeText(d, true, s.lastUtc, pieces);
          for (auto& p : pieces) {
            emit(pieceEvent(d, s.emission.id, s.lastUtc, p, placeOf(s.emission, s.channelHz, d), !s.firstSent));
            s.firstSent = true;
          }
        }
        static_cast<CwCandidate*>(c->get())->resume(b.lock.hz - s.channelHz, s.lastUtc);
        b.dec = std::move(*c);
        s.candidates.erase(c);
        if (s.winner == b.dec.get()) s.winner = nullptr;
        if (s.firstSent) b.sent.insert(s.emission.id);
        b.reading = s.emission.id;
        b.readingHz = s.emission.centreHz;
        b.lastUtc = s.lastUtc;
        adopted = true;
      }
    }
    endSession(it);
    it = next;
  }
  if (!cw || adopted) return;
  // Or a Morse decoder parked there (its station off the air now): the one
  // that read it, then the nearest.
  auto best = parkedCw_.end();
  auto off = [&](const ParkedCw& p) { return std::fabs(p.toneHz - b.lock.hz); };
  for (auto it = parkedCw_.begin(); it != parkedCw_.end(); ++it) {
    if (off(**it) > 0.5 * b.width) continue;
    if (best == parkedCw_.end() || (*it)->candidate->passed > (*best)->candidate->passed ||
        ((*it)->candidate->passed == (*best)->candidate->passed && off(**it) < off(**best)))
      best = it;
  }
  if (best == parkedCw_.end()) return;
  ParkedCw& p = **best;
  Candidate& d = *p.candidate;
  if (d.passed) {
    publishEarlier(d, emitFn);
    std::vector<std::string> pieces;
    takeText(d, true, p.lastUtc, pieces);
    for (auto& piece : pieces) {
      emit(pieceEvent(d, p.emissionId, p.lastUtc, piece, p.emissionHz, !p.firstSent));
      p.firstSent = true;
    }
  }
  static_cast<CwCandidate*>(p.candidate.get())->resume(b.lock.hz - p.channelHz, p.lastUtc);
  if (p.firstSent) b.sent.insert(p.emissionId);
  b.reading = p.emissionId;
  b.readingHz = p.emissionHz;
  b.lastUtc = p.lastUtc;
  b.closedUtc = p.lastUtc;
  b.dec = std::move(p.candidate);
  parkedCw_.erase(best);
}

void DecoderHost::closeLock(LockBand& b) {
  if (b.open && b.dec) {
    // What it still holds is decided (Morse: pause(); it keeps the tone,
    // speed and levels for the next time).
    b.dec->flush();
    publishLock(b, true, b.lastUtc);
  }
  b.open = false;
  b.closedUtc = b.lastUtc;
  for (auto& v : b.views) v.kept.clear();
}

void DecoderHost::publishLock(LockBand& b, bool all, double utc) {
  if (!b.dec) return;
  Candidate& c = *b.dec;
  // The user said what it is: everything it reads is published.
  c.passed = true;
  publishEarlier(c, [this](const DecodeEvent& ev) { emit(ev); });
  std::vector<std::string> pieces;
  takeText(c, all, utc, pieces);
  if (pieces.empty()) return;
  // (Its own measure: the confidence over its latest characters.)
  if (!c.window.empty()) {
    double conf = 0;
    for (const auto& m : c.window) conf += m.conf;
    c.quality = conf / static_cast<double>(c.window.size());
  }
  for (auto& piece : pieces) {
    const bool first = b.reading != 0 && b.sent.insert(b.reading).second;
    DecodeEvent ev = pieceEvent(c, b.reading, utc, piece, b.reading ? b.readingHz : b.lock.hz, first);
    ev.lock = b.lock.id;
    emit(ev);
  }
}

void DecoderHost::noteLockEmissions() {
  for (auto& [id, b] : locks_) b->seen.clear();
  for (const auto& [eid, e] : active_)
    if (LockBand* b = lockFor(e)) b->seen.push_back({eid, e.startUtc, e.endUtc, e.seenUtc, e.centreHz, e.ended, e.overlaid});
}

void DecoderHost::lockSamples(LockBand& b, const cfloat* samples, std::size_t n, uint64_t firstSample) {
  struct Account {
    LockBand& b;
    std::map<std::string, double>& busy;
    double& inside;
    std::chrono::steady_clock::time_point t0;
    ~Account() {
      const double d = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      busy[b.open ? "locks" : "locks, waiting"] += d;
      inside += d;
      b.cpu += d;
    }
  } account{b, busyMap(), insideTime(), std::chrono::steady_clock::now()};
  if (!b.dec || n == 0) return;
  const double utc = utcOf(firstSample), end = utc + static_cast<double>(n) / rate_;
  if (b.startedUtc < 0) b.startedUtc = utc;
  // (A gap in the samples: what was kept is not the audio just before these.)
  if (b.keptEndUtc >= 0 && std::fabs(utc - b.keptEndUtc) > 0.02)
    for (auto& v : b.views) v.kept.clear();
  for (auto& v : b.views) {
    v.audio.resize(n);
    for (std::size_t i = 0; i < n; ++i) v.audio[i] = (samples[i] * v.nco.next()).real();
  }
  // Who is in its band (or ended within the hold), and the one nearest the
  // tone it follows: its text is that emission's.
  double tone = b.lock.hz;
  auto* cw = b.dec->name == "CW" ? static_cast<CwCandidate*>(b.dec.get()) : nullptr;
  if (cw && cw->hasTone()) tone = b.lock.hz + cw->toneOffsetHz();
  const LockBand::Seen* near = nullptr;
  double from = 1e300;
  for (const auto& x : b.seen) {
    if (x.ended && x.endUtc < utc - kLockHoldSeconds) continue;
    from = std::min(from, x.startUtc);
    if (!near || std::fabs(x.centreHz - tone) < std::fabs(near->centreHz - tone)) near = &x;
  }
  if (near) {
    b.reading = near->id;
    b.readingHz = near->centreHz;
    // On top of a modem, the station's partner is close to its tone; what
    // is further off is the modem.
    if (cw) {
      cw->limitSearch(near->overlaid ? kOverlaidSearchHz : 1e9);
      cw->quiet(near->overlaid && b.open && utc - near->seenUtc > kOverlaidQuietSeconds);
    }
  } else if (cw) {
    cw->wake();
  }
  Candidate& c = *b.dec;
  auto& kept = b.views[static_cast<std::size_t>(c.view)].kept;
  if (near && !b.open) {
    b.open = true;
    // A Morse decoder without a tone yet, or back after a long time: the
    // tone where the detector has the station now.
    if (cw) {
      const double off = near->centreHz - b.lock.hz;
      if (!cw->hasTone() || (b.closedUtc >= 0 && utc - b.closedUtc > kLockRetoneSeconds && std::fabs(cw->toneOffsetHz() - off) > 4.0))
        cw->expectTone(off);
    }
    // From just before the emission began, out of what was kept.
    if (!kept.empty()) {
      const double keptStart = b.keptEndUtc - static_cast<double>(kept.size()) / rate_;
      const double begin = std::max(keptStart, from - kLockLeadSeconds);
      const auto skip = static_cast<std::size_t>(std::clamp((begin - keptStart) * rate_, 0.0, static_cast<double>(kept.size())));
      if (skip < kept.size()) {
        const std::vector<float> before(kept.begin() + static_cast<std::ptrdiff_t>(skip), kept.end());
        c.beforeAudio(keptStart + static_cast<double>(skip) / rate_);
        c.process(before.data(), before.size());
      }
    }
    for (auto& v : b.views) v.kept.clear();
  }
  if (b.open) {
    c.beforeAudio(utc);
    c.process(b.views[static_cast<std::size_t>(c.view)].audio.data(), n);
    b.keptEndUtc = end;
  } else {
    // Nothing in its band: the audio is only kept, the last few seconds.
    const auto keep = static_cast<std::size_t>(kLockKeepSeconds * rate_);
    for (auto& v : b.views) {
      v.kept.insert(v.kept.end(), v.audio.begin(), v.audio.end());
      if (v.kept.size() > keep) v.kept.erase(v.kept.begin(), v.kept.begin() + static_cast<std::ptrdiff_t>(v.kept.size() - keep));
    }
    b.keptEndUtc = end;
  }
  b.lastUtc = end;
  if (b.open && !near) closeLock(b);
  else if (b.open) publishLock(b, false, end);
}

std::vector<DecoderHost::Band> DecoderHost::ftxBands() const {
  std::vector<Band> out;
  for (const auto& [id, b] : ftx_) out.push_back({b->dialHz, b->ft4, b->wspr});
  return out;
}

bool DecoderHost::inFtxBand(double lo, double hi) const {
  for (const auto& [id, b] : ftx_)
    if (b->wspr ? (lo >= b->dialHz + 1350 && hi <= b->dialHz + 1650) : (lo >= b->dialHz - 50 && hi <= b->dialHz + 3050)) return true;
  return false;
}

void DecoderHost::planFtx() {
  for (auto& [id, b] : ftx_) ch_.removeChannel(id);
  ftx_.clear();
  if (!cfg_.ftx) return;
  const double reach = 0.45 * ch_.inputRate();
  auto add = [&](double dialKhz, bool ft4, bool wspr) {
    if (disabled(wspr ? "WSPR" : ft4 ? "FT4" : "FT8")) return;
    const double dial = dialKhz * 1000.0;
    if (dial - centre_ < -reach || dial + 3000.0 - centre_ > reach) return;
    if (excluded(dial, dial + 3000.0)) return;  // a window of the user's: no processing
    auto b = std::make_unique<FtxBand>();
    b->dialHz = dial;
    b->ft4 = ft4;
    b->wspr = wspr;
    b->slotSeconds = wspr ? 120.0 : ft4 ? 7.5 : 15.0;
    // The margin before is a whole number of symbols (32 of FT8's 0.16 s, 42
    // of FT4's 0.048 s), so the decoder's time grid falls where it would
    // without it and signals near their slot's start are analysed as before.
    // (FT4: a signal of 5.04 s in 7.5 s slots leaves room for about 2 s each
    // side.)
    b->before = wspr ? 0.0 : ft4 ? 42 * 0.048 : 32 * 0.16;
    b->after = wspr ? 0.0 : ft4 ? 2.0 : 4.5;
    // Channel centred 1500 Hz above the dial; shifting it up by 1500 Hz
    // puts the dial at 0 Hz, as in a USB receiver.
    b->nco.setStep(2.0 * kPi * 1500.0 / rate_);
    b->channel = ch_.addChannel(dial + 1500.0 - centre_, 2900.0);
    ftx_.emplace(b->channel, std::move(b));
  };
  for (double f : ft8DialFrequenciesKhz()) add(f, false, false);
  for (double f : ft4DialFrequenciesKhz()) add(f, true, false);
  // WSPR: 2-minute slots, signals 1400 to 1600 Hz above the dial.
  for (double f : wsprDialFrequenciesKhz()) add(f, false, true);
}

void DecoderHost::emissionStarted(const Emission& e) {
  active_[e.id] = e;
  nowUtc_ = std::max(nowUtc_, e.endUtc);
  // What the frequency lists give here, at once and for every emission
  // (measured or not); the measured features, when they come, carry it too.
  if (cfg_.frequencies && featuresFn_) {
    EmissionFeatures f;
    for (const auto& l : cfg_.frequencies->lookup(e.loHz, e.hiHz, 3, e.startUtc > 1e6 ? e.startUtc : -1)) f.listed.push_back({l.hz, l.label, l.mode, l.source});
    if (!f.listed.empty()) featuresFn_(e.id, f);
  }
  if (nameWide(e) || nameVoice(e)) return;
  tellAle(e);
  if (cfg_.enable) startSession(e);
  nameTelegraph(e);
}

// The amateur bands of Region 1 (and 60 m): no reduced or full carriers
// there; a line on someone's dial is someone tuning up.
static bool amateurBand(double hz) {
  static const std::pair<double, double> kBands[] = {{1.81e6, 2.0e6},    {3.5e6, 3.8e6},     {5.3515e6, 5.3665e6}, {7.0e6, 7.2e6},  {10.1e6, 10.15e6},
                                                     {14.0e6, 14.35e6},  {18.068e6, 18.168e6}, {21.0e6, 21.45e6},    {24.89e6, 24.99e6}, {28.0e6, 29.7e6}};
  return std::any_of(std::begin(kBands), std::end(kBands), [&](const auto& b) { return hz >= b.first && hz <= b.second; });
}

bool DecoderHost::nameVoice(const Emission& e, bool ending) {
  const bool station = e.wide.id == 0 && e.carrierHz > 0;
  if (!station && (e.wide.id == 0 || e.wide.kind != WideSignal::Kind::Voice)) {
    if (ending) voiceNamed_.erase(e.id);
    return false;
  }
  const DecodeRule* rule = ruleFor(e);
  // (A window with a decoder for something else: the user knows better.)
  if (rule && rule->decoder != "none" && rule->decoder.rfind("Voice", 0) != 0) return false;
  auto drop = [this, &e] {
    auto it = byEmission_.find(e.id);
    if (it == byEmission_.end()) return;
    auto sit = sessions_.find(it->second);
    if (sit != sessions_.end()) dropSession(sit);
  };
  if (!cfg_.enable || disabled("Voice") || (rule && rule->decoder == "none")) {
    drop();
    return true;
  }
  std::string mode = station || e.wide.side == 'B' ? "AM" : e.wide.side == 'U' ? "USB" : "LSB";
  std::string designator = station || e.wide.side == 'B' ? "A3E" : e.wide.designator;
  double dial = station ? e.carrierHz : e.wide.dialHz;
  const std::string chosen = rule ? chosenMode(rule->decoder) : std::string();
  if (!chosen.empty() && chosen != mode) {
    // Nothing found on the side the user says it is: its dial is at that
    // side's edge of the band.
    // ... or at the window's, when it was made as wide as a voice.
    const bool made = rule->hiHz - rule->loHz <= 6000.0;
    dial = chosen == "USB" ? (made ? rule->loHz : e.wide.loHz - 150.0) : chosen == "LSB" ? (made ? rule->hiHz : e.wide.hiHz + 150.0) : 0.5 * (e.wide.loHz + e.wide.hiHz);
    if (station) dial = e.carrierHz;
    mode = chosen;
    designator = mode == "AM" ? "A3E" : "J3E";
  }
  if (designator != "A3E" && (amateurBand(dial) || (cfg_.interference && cfg_.interference->onComb(dial)))) designator = "J3E";
  const std::string label = mode == "AM" ? "AM" : "Voice";
  VoiceNamed& n = voiceNamed_[e.id];
  const bool news = !n.told || n.mode != mode || n.designator != designator || std::fabs(n.dialHz - dial) > 40.0;
  if (news && (!n.told || e.endUtc >= n.utc + 3.0 || ending)) {
    drop();  // (it may have begun as a piece of it, with a session)
    EmissionFeatures f;
    f.valid = true;
    f.voiceMode = mode;
    f.designator = designator;
    f.dialHz = dial;
    f.carrierDb = station ? 0.0 : e.wide.carrierDb;
    f.pitchHz = e.wide.pitchHz;
    f.modeChosen = !chosen.empty();
    f.seconds = std::max(0.0, e.endUtc - e.startUtc);
    f.band99Hz = e.occupiedHz();
    if (cfg_.frequencies)
      for (const auto& l : cfg_.frequencies->lookup(e.loHz, e.hiHz, 3, e.startUtc > 1e6 ? e.startUtc : -1)) f.listed.push_back({l.hz, l.label, l.mode, l.source});
    if (featuresFn_) featuresFn_(e.id, f);
    char b[240];
    if (station && chosen.empty()) {
      std::snprintf(b, sizeof b, "AM broadcast: carrier at %.2f kHz with alike sidebands either side (about %.1f kHz each); listen in AM", dial / 1e3,
                    0.5 * e.bandwidthHz() / 1e3);
    } else {
      const char* how = !chosen.empty()                          ? ", as you set it for this frequency"
                        : designator == "A3E"                    ? ": the voice is on both sides of its carrier"
                        : designator == "R3E"                    ? ": a reduced carrier on the dial"
                        : designator == "H3E"                    ? ": a full carrier on the dial"
                                                                 : "";
      std::snprintf(b, sizeof b, "Voice (%s), dial %.2f kHz, %s%s; listen in %s", mode.c_str(), dial / 1e3, designator.c_str(), how, mode.c_str());
    }
    emit(DecodeEvent{e.id, e.endUtc, label, b, e.centreHz, 1.0, !n.told || n.label != label, nullptr});
    n = {true, e.endUtc, dial, label, mode, designator};
  }
  if (ending) voiceNamed_.erase(e.id);
  return true;
}

bool DecoderHost::nameWide(const Emission& e, bool ending) {
  if (!e.wide.broad() || e.wide.kind == WideSignal::Kind::Unknown) return false;
  // A window of the user's with a decoder is for a station in it, not for
  // what is many times as wide; one without any is kept.
  const DecodeRule* rule = ruleFor(e.centreHz);
  if (!cfg_.enable || disabled(e.wide.label()) || (rule && rule->decoder == "none")) return true;
  WideNamed& n = wideNamed_.try_emplace(e.id, WideNamed{e.endUtc, false}).first->second;
  if (!n.told && (ending || e.endUtc >= n.since + 1.0)) {
    n.told = true;
    // (It may have begun as a block without a name, with a session.)
    auto it = byEmission_.find(e.id);
    if (it != byEmission_.end()) {
      auto sit = sessions_.find(it->second);
      if (sit != sessions_.end()) dropSession(sit);
    }
    if (featuresFn_ && e.wide.kind != WideSignal::Kind::Drm) {
      EmissionFeatures f;
      f.valid = true;
      if (e.wide.kind == WideSignal::Kind::Radar) f.modulation = "sweep";
      f.frameMs = e.wide.periodMs;
      f.seconds = std::max(0.0, e.endUtc - e.startUtc);
      f.band99Hz = e.occupiedHz();
      if (cfg_.frequencies)
        for (const auto& l : cfg_.frequencies->lookup(e.loHz, e.hiHz, 3, e.startUtc > 1e6 ? e.startUtc : -1)) f.listed.push_back({l.hz, l.label, l.mode, l.source});
      featuresFn_(e.id, f);
    }
    const double width = e.occupiedHz() > 0 ? e.occupiedHz() : e.bandwidthHz();
    const double middle = e.occupiedHz() > 0 ? 0.5 * (e.occLoHz + e.occHiHz) : e.centreHz;
    emit(DecodeEvent{e.id, e.endUtc, e.wide.label(), e.wide.text(width), middle, 1.0, true, nullptr});
  }
  if (ending) wideNamed_.erase(e.id);
  return true;
}

void DecoderHost::emissionUpdated(const Emission& e) {
  active_[e.id] = e;
  nowUtc_ = std::max(nowUtc_, e.endUtc);
  // Once a second: sessions measured with nothing to decode them, given
  // up, of decoders switched off, end.
  if (e.endUtc > lastEnforce_ + 1.0) {
    lastEnforce_ = e.endUtc;
    enforce();
  }
  if (nameWide(e) || nameVoice(e)) return;
  tellAle(e);
  auto it = byEmission_.find(e.id);
  if (it == byEmission_.end()) {
    // Too narrow or too wide when it started, or no room then.
    if (cfg_.enable) startSession(e);
    return;
  }
  auto sit = sessions_.find(it->second);
  if (sit == sessions_.end()) return;
  Session& s = *sit->second;
  s.emission = e;
  // Recognised as a telegraph since it began: its session starts over on the
  // middle of the two tones, with the decoders for its rate and shift (unless
  // one of them reads it already).
  if (isTelegraph(e) && !s.telegraphic && !s.chosen && (!s.winner || s.winner->name == "CW" || s.winner->name == "TIME")) {
    if (!becomeTelegraphic(s)) {
      for (auto& c : s.candidates) c->notThis = !c->passed;
      endSession(sit);
      if (cfg_.enable) startSession(e);
      nameTelegraph(e);
      return;
    }
  }
  // (Its rate is known better now, or is another: T-600 idles at 36 Bd and
  // sends at 50.)
  if (isTelegraph(e) && s.telegraphic && !s.winner) {
    bool lacks = false;
    for (const std::string& n : telegraphDecoders(e.wide)) lacks = lacks || (!disabled(n) && std::find(s.plan.begin(), s.plan.end(), n) == s.plan.end());
    if (lacks) {
      endSession(sit);
      if (cfg_.enable) startSession(e);
      nameTelegraph(e);
      return;
    }
  }
  nameTelegraph(e);
  // Recognised as a 2G ALE call since it began: its session starts over on the
  // middle of the tones, unless it is there already.
  if (isAleCall(e) && !s.chosen && !disabled("ALE 2G") && (!s.winner || s.winner->name == "CW") &&
      (!s.ale || std::fabs(s.channelHz - e.wide.dialHz - kAleMiddleHz) > 60.0)) {
    for (auto& c : s.candidates) c->notThis = !c->passed;
    endSession(sit);
    if (cfg_.enable) startSession(e);
    return;
  }
  // Grown much wider than a serial modem: one at its edge would name the
  // whole (startSession).
  if (!s.winner && e.bandwidthHz() > 4000)
    s.candidates.erase(std::remove_if(s.candidates.begin(), s.candidates.end(),
                                      [](const std::unique_ptr<Candidate>& c) { return c->name == "Serial modem"; }),
                       s.candidates.end());
  // The key-up tone of Morse by frequency shift stays silent while another
  // session reads the key-down tone (often only one of the two tones is
  // detected as an emission).
  for (auto& c : s.candidates)
    if (c->name == "CW") {
      auto* cw = static_cast<CwCandidate*>(c.get());
      if (!cw->keyUpTone()) continue;
      const double down = s.channelHz + cw->toneOffsetHz();
      bool other = false;
      for (const auto& [id, o] : sessions_)
        if (o.get() != &s && std::fabs(o->channelHz - down) < 25.0)
          for (const auto& oc : o->candidates) other = other || oc->name == "CW";
      cw->otherReadsIt = other;
    }
  // A decoder chosen for a station here, and the emission turns out to be a
  // modem: it is not the station.
  if (s.chosen && wideForNarrow(e) && !s.candidates.empty() && narrowMode(s.candidates.front()->name)) {
    endSession(sit);
    if (cfg_.enable) startSession(e);
    return;
  }
  // (Counted from when the session was made: its audio may begin 6.5 s before,
  // and both moves went before the band's middle was settled.)
  if (modemWide(e) && !s.winner && !s.chosen && s.startedUtc >= 0 && s.lastUtc - s.madeUtc >= kMoveAfterSeconds - kPreRollSeconds &&
      std::fabs(0.5 * (e.loHz + e.hiHz) - s.channelHz) > kMoveHz && moved_[e.id] < kMoves) {
    ++moved_[e.id];
    endSession(sit);
    if (cfg_.enable) startSession(e);
    return;
  }
  // Found to be an AM station after it began (the detector needs a few
  // seconds to see both sidebands alike): its session starts over as one,
  // unless something was decoded in it or the user chose its decoder.
  if (e.carrierHz > 0 && !s.chosen && std::find(s.plan.begin(), s.plan.end(), "AM") == s.plan.end() &&
      (!s.winner || s.winner->name == "Voice") && !disabled("AM")) {
    endSession(sit);
    if (cfg_.enable) startSession(e);
    return;
  }
  // (A session of the user's choice keeps its decoder.)
  // Undecided and its bandwidth now calls for other decoders: add them
  // (none is removed, so a bandwidth wavering at a boundary costs nothing);
  // between narrow modes and ALE, start over with the right channel.
  if (!s.winner && !s.chosen && !e.overlaid && !s.telegraphic && !isAleCall(e)) {
    const double occ = decodingBand(e);
    auto want = candidatesFor(occ);
    if (narrowMorse(e) && std::find(want.begin(), want.end(), "CW") == want.end()) want.push_back("CW");
    if (e.bandwidthHz() > 4000) want.erase(std::remove(want.begin(), want.end(), "Serial modem"), want.end());
    // (Decoders switched off are not wanted: counted as missing, they
    // would start the session over and over.)
    want.erase(std::remove_if(want.begin(), want.end(), [this](const std::string& n) { return disabled(n); }), want.end());
    // (Not for an emission now wider than every decoder but DRM: its
    // session has DRM already, and a bandwidth wavering around 3.6 kHz
    // would start it over and over.)
    const bool onlyDrm = want.size() == 1 && want[0] == "DRM";
    if (!want.empty() && !onlyDrm && isAle(want) != s.ale) {
      endSession(sit);
      if (cfg_.enable) startSession(e);
      return;
    }
    // Grown beyond what the session's channel passes (it began as a
    // narrow one: the header tone of an SSTV picture, a fax's white), with
    // decoders wanted that are not in it: start over on the whole of it.
    // (The new session hears the 0.75 s before now again; with an SSTV
    // decoder, the emission from its start.)
    if (!s.ale && occ + 200.0 > s.width) {
      bool missing = false;
      for (const auto& n : want) missing = missing || std::find(s.plan.begin(), s.plan.end(), n) == s.plan.end();
      if (missing) {
        endSession(sit);
        if (cfg_.enable) startSession(e);
        return;
      }
    }
    for (const auto& n : want) {
      if (std::find(s.plan.begin(), s.plan.end(), n) != s.plan.end() || disabled(n)) continue;
      if (occ + 200.0 > s.width) continue;
      auto c = makeCandidate(n, rate_, cfg_.audioCentre, occ);
      // Morse joining late (the emission began wider, with a strong
      // station's key clicks): the Morse decoder kept for its station
      // continues here, as it would have at the start.
      if (c && n == "CW") {
        if (auto parked = takeParkedCw(e, occ, s.marker)) {
          static_cast<CwCandidate*>(parked->candidate.get())->resume(s.channelHz - parked->channelHz, parked->lastUtc);
          c = std::move(parked->candidate);
          if (!c->passed) c->earlier.push_back({parked->emissionId, c->pieceStart, parked->emissionHz, parked->lastUtc});
        }
        c->pieceStart = c->text.size();
        // (The audio the meter kept starts when the session did, or its
        // last measurement.)
        if (s.meterUtc >= 0) c->beforeAudio(s.meterUtc);
      }
      // (A candidate for a view this session lacks never joins it.)
      if (c && c->view < static_cast<int>(s.views.size())) {
        // From the start of the session, while the meter keeps its audio.
        if (c->view == 0 && s.meter && !s.meter->audio().empty())
          c->process(s.meter->audio().data(), s.meter->audio().size());
        s.candidates.push_back(std::move(c));
      }
      s.plan.push_back(n);
    }
  }
  if (s.winner) {
    publishEarlier(*s.winner, [this](const DecodeEvent& ev) { emit(ev); });
    std::vector<std::string> pieces;
    takeText(*s.winner, false, s.lastUtc, pieces);
    // (The first is the emission's identification here too: published only
    // as later text, an emission whose winner's first piece came out here
    // was never labelled.)
    for (auto& p : pieces) {
      emit(pieceEvent(*s.winner, e.id, s.lastUtc, p, placeOf(e, s.channelHz, *s.winner), !s.firstSent));
      s.firstSent = true;
    }
  }
}

// A 2G ALE call of which nothing could be read, at its end: what it is, and its
// dial.
void DecoderHost::nameAle(const Emission& e) {
  tellAle(e);
  const bool sure = aleSure(e), read = aleRead_.erase(e.id) > 0;
  aleTold_.erase(e.id);
  if (read || !sure || !cfg_.enable || disabled("ALE 2G")) return;
  const DecodeRule* rule = ruleFor(e);
  if (rule && rule->decoder != "ALE 2G") return;
  emit(DecodeEvent{e.id, e.endUtc, "ALE 2G", e.wide.text(0), e.wide.dialHz + kAleMiddleHz, 0.5, true, nullptr});
  aleRead_.erase(e.id);
}

// A session whose channel is on a telegraph's middle already goes on, with
// the decoders for its rate and shift (those it lacks hear what the meter has
// kept of it); the others go. False: it has to begin again.
bool DecoderHost::becomeTelegraphic(Session& s) {
  const WideSignal& w = s.emission.wide;
  const double off = 0.5 * (w.loHz + w.hiHz) - s.channelHz;
  if (s.winner || s.ale || std::fabs(off) > 40.0 || w.shiftHz + 300.0 > s.width) return false;
  const std::vector<std::string> want = telegraphDecoders(w);
  // (Those that take the tones' middle as given, if it was not right.)
  if (std::fabs(off) > 8.0) {
    auto fixed = [](const std::string& n) { return n.rfind("RTTY", 0) == 0 || n.rfind("4:3 code", 0) == 0; };
    s.candidates.erase(std::remove_if(s.candidates.begin(), s.candidates.end(), [&](const std::unique_ptr<Candidate>& c) { return fixed(c->name); }),
                       s.candidates.end());
    s.plan.erase(std::remove_if(s.plan.begin(), s.plan.end(), fixed), s.plan.end());
  }
  s.candidates.erase(std::remove_if(s.candidates.begin(), s.candidates.end(),
                                    [&](const std::unique_ptr<Candidate>& c) {
                                      const std::string f = familyOf(c->name);
                                      // (A 4:3 code at another rate is none: SITOR's every second bit passed for one.)
                                      if (const auto* code = dynamic_cast<const ConstantWeightCandidate*>(c.get()))
                                        return std::fabs(code->baud - w.baud) > 0.02 * w.baud || std::find(want.begin(), want.end(), "SITOR-B") != want.end();
                                      return f != "RTTY" && f != "SITOR-B" && f != "DSC";
                                    }),
                     s.candidates.end());
  for (const std::string& n : want) {
    if (disabled(n) || std::find(s.plan.begin(), s.plan.end(), n) != s.plan.end()) continue;
    if (auto c = makeCandidate(n, rate_, cfg_.audioCentre + off, decodingBand(s.emission))) {
      if (s.meter && !s.meter->audio().empty()) c->process(s.meter->audio().data(), s.meter->audio().size());
      s.candidates.push_back(std::move(c));
    }
    s.plan.push_back(n);
  }
  s.telegraphic = true;
  return true;
}

std::vector<std::pair<uint64_t, double>> DecoderHost::beingRead() const {
  std::vector<std::pair<uint64_t, double>> out;
  for (const auto& [id, s] : sessions_) {
    const double ago = s->winner ? s->winner->readAgo() : -1;
    if (ago >= 0) out.emplace_back(s->emission.id, s->lastUtc - ago);
  }
  for (const auto& [id, b] : locks_) {
    const double ago = b->open && b->reading && b->dec ? b->dec->readAgo() : -1;
    if (ago >= 0 && std::any_of(b->seen.begin(), b->seen.end(), [&](const LockBand::Seen& e) { return e.id == b->reading && !e.ended; }))
      out.emplace_back(b->reading, b->lastUtc - ago);
  }
  return out;
}

std::vector<WideSignal> DecoderHost::telegraphs() const {
  std::vector<WideSignal> out;
  for (const KnownTelegraph& t : telegraphs_) out.push_back(t.signal);
  return out;
}

void DecoderHost::noteNotVoice() {
  notVoice_.clear();
  for (const auto& [id, s] : sessions_)
    if (std::any_of(s->candidates.begin(), s->candidates.end(), [](const auto& c) { return c->receivesPicture(); }))
      notVoice_.emplace_back(s->channelHz - 1200.0, s->channelHz + 1200.0);
    else if (s->winner && s->winner->name == "Akula") akulaAt_[std::lround(s->channelHz / 1000.0)] = nowUtc_;
  for (auto it = akulaAt_.begin(); it != akulaAt_.end();) {
    if (std::fabs(nowUtc_ - it->second) > 90.0) {
      it = akulaAt_.erase(it);
      continue;
    }
    notVoice_.emplace_back(1000.0 * static_cast<double>(it->first) - 1200.0, 1000.0 * static_cast<double>(it->first) + 1200.0);
    ++it;
  }
}

void DecoderHost::noteTelegraphs() {
  double now = nowUtc_;
  for (auto& [id, sp] : sessions_) {
    Session& s = *sp;
    if (!s.telegraph || s.startedUtc < 0) continue;
    now = std::max(now, s.lastUtc);
    if (s.telegraph->looks() == s.telegraphLooks) continue;
    s.telegraphLooks = s.telegraph->looks();
    const Telegraph& t = s.telegraph->now();
    const double hz = s.channelHz + t.centreHz;
    if (t.found() && s.telegraph->sureSeconds() >= (t.agree >= kTelegraphClear ? kTelegraphClearSeconds : kTelegraphSureSeconds)) {
      KnownTelegraph* known = nullptr;
      bool taken = false;
      for (KnownTelegraph& k : telegraphs_) {
        const double at = 0.5 * (k.signal.loHz + k.signal.hiHz);
        const bool middle = std::fabs(at - hz) <= std::max(30.0, 0.25 * k.signal.shiftHz);
        if (middle && std::fabs(k.signal.shiftHz - t.shiftHz) <= 10.0 + 0.2 * t.shiftHz) known = &k;
        // (The same one's keying sidebands, taken for the tones.)
        else if (middle && t.shiftHz > k.signal.shiftHz && std::fabs(t.baud - k.signal.baud) < 0.02 * t.baud) taken = true;
        // (Another one's tones: one of two telegraphs side by side.)
        else if (hz - 0.5 * t.shiftHz < k.signal.hiHz && hz + 0.5 * t.shiftHz > k.signal.loHz && s.lastUtc - k.signal.heardUtc < 10.0) taken = true;
      }
      if (!known && taken) continue;
      if (!known) {
        telegraphs_.emplace_back();
        known = &telegraphs_.back();
        known->signal.id = (uint64_t(2) << 40) + nextTelegraph_++;
        known->signal.kind = WideSignal::Kind::Telegraph;
        known->signal.sinceUtc = s.emission.startUtc;
      }
      WideSignal& w = known->signal;
      auto usual = [](std::map<int, double>& seen, double v) {
        double most = 0;
        int at = 0;
        for (auto& [k, n] : seen) n *= 0.95;
        seen[static_cast<int>(std::lround(v * 100))] += 1.0;
        for (const auto& [k, n] : seen)
          if (n > most) most = n, at = k;
        return at / 100.0;
      };
      w.baud = usual(known->rates, t.baud), w.shiftHz = usual(known->shifts, t.shiftHz);
      // (Its tones' own width: a bit's worth either side, 25 Hz at least.)
      const double side = 0.5 * w.shiftHz + std::max(25.0, 0.6 * w.baud);
      const double middle = w.heardUtc > 0 ? 0.5 * (w.loHz + w.hiHz) + 0.2 * (hz - 0.5 * (w.loHz + w.hiHz)) : hz;
      w.loHz = middle - side, w.hiHz = middle + side;
      w.heardUtc = s.lastUtc;
      known->idle = t.idle;
      known->agree = t.agree;
    } else if (s.telegraphic && s.lastUtc - s.startedUtc > kTelegraphTestSeconds) {
      // What is there now is not it, for so long.
      telegraphs_.erase(std::remove_if(telegraphs_.begin(), telegraphs_.end(),
                                       [&](const KnownTelegraph& k) { return k.signal.id == s.emission.wide.id && s.lastUtc - k.signal.heardUtc > kTelegraphTestSeconds; }),
                        telegraphs_.end());
    }
  }
  telegraphs_.erase(std::remove_if(telegraphs_.begin(), telegraphs_.end(), [&](const KnownTelegraph& k) { return now - k.signal.heardUtc > kTelegraphKeepSeconds; }),
                    telegraphs_.end());
}

void DecoderHost::nameTelegraph(const Emission& e) {
  if (!isTelegraph(e) || !cfg_.enable || disabled("F1B")) return;
  auto it = byEmission_.find(e.id);
  const auto sit = it == byEmission_.end() ? sessions_.end() : sessions_.find(it->second);
  if (sit == sessions_.end() || !sit->second->telegraphic) return;
  const KnownTelegraph* k = nullptr;
  for (const KnownTelegraph& t : telegraphs_)
    if (t.signal.id == e.wide.id) k = &t;
  if (!k) return;
  const bool first = !telegraphNamed_.count(e.id);
  TelegraphNamed& n = telegraphNamed_[e.id];
  const bool other = std::fabs(n.baud - k->signal.baud) > 0.02 * n.baud || std::fabs(n.shiftHz - k->signal.shiftHz) > 0.1 * n.shiftHz;
  if (!first && !other && !(n.idle && !k->idle)) return;
  n = {k->signal.baud, k->signal.shiftHz, k->idle && (first || n.idle)};
  if (sit->second->winner) return;  // (read by a decoder: that says more)
  char b[200];
  std::snprintf(b, sizeof b, "F1B %.4g Bd, shift %.0f Hz: a telegraph, its two tones keyed in turn; %s", n.baud, n.shiftHz,
                k->idle ? "idling, no traffic" : "sending, content not read");
  emit(DecodeEvent{e.id, e.endUtc, "F1B", b, 0.5 * (k->signal.loHz + k->signal.hiHz), k->agree, first, nullptr});
}

void DecoderHost::emissionEnded(const Emission& e) {
  nameWide(e, true);
  nameVoice(e, true);
  telegraphNamed_.erase(e.id);
  moved_.erase(e.id);
  auto it = byEmission_.find(e.id);
  if (it != byEmission_.end()) {
    auto sit = sessions_.find(it->second);
    if (sit != sessions_.end()) {
      sit->second->emission = e;
      endSession(sit, true);
    }
  }
  nameAle(e);
  expireParked(e.endUtc);
  // Kept a while for FT8 decodes that arrive after the emission ended.
  active_[e.id] = e;
  for (auto a = active_.begin(); a != active_.end();) {
    if (a->second.ended && e.endUtc - a->second.endUtc > 60) {
      for (auto& [cid, b] : ftx_) b->emissionsReported.erase(a->first);
      for (auto& [cid, b] : hfdl_) b->emissionsReported.erase(a->first);
      forgetLeft(a->first);
      a = active_.erase(a);
    } else {
      ++a;
    }
  }
}

void DecoderHost::dropSession(std::map<int, std::unique_ptr<Session>>::iterator it) {
  pending_.erase(it->first);
  ch_.removeChannel(it->first);
  byEmission_.erase(it->second->emission.id);
  sessions_.erase(it);
}

// What is known of a 2G ALE call by what it is.
static void aleFeatures(EmissionFeatures& f, double dialHz) {
  f.valid = true;
  f.modulation = "MFSK";
  f.tones = 8;
  f.toneHz.clear();
  for (int k = 0; k < 8; ++k) f.toneHz.push_back(250.0 * k - 875.0);
  f.toneSpacingHz = 250.0;
  f.symbolRate = 125.0;
  f.dialHz = dialHz;
}

// Found by its tones alone, a short one may be a wide signal's fading: a call
// for sure once something is read of it, or after 8 s.
bool DecoderHost::aleSure(const Emission& e) const {
  return isAleCall(e) && (aleRead_.count(e.id) || e.endUtc - std::max(e.startUtc, e.wide.sinceUtc) >= 8.0);
}

void DecoderHost::tellAle(const Emission& e) {
  if (!aleSure(e) || !featuresFn_ || disabled("ALE 2G") || !aleTold_.insert(e.id).second) return;
  EmissionFeatures f;
  aleFeatures(f, e.wide.dialHz);
  f.seconds = std::max(0.0, e.endUtc - e.startUtc);
  f.band99Hz = e.occupiedHz();
  if (cfg_.frequencies)
    for (const auto& l : cfg_.frequencies->lookup(e.loHz, e.hiHz, 3, e.startUtc > 1e6 ? e.startUtc : -1)) f.listed.push_back({l.hz, l.label, l.mode, l.source});
  featuresFn_(e.id, f);
}

void DecoderHost::reportFeatures(Session& s, bool last) {
  if (!s.meter || s.measured) return;
  const Emission& e = s.emission;
  EmissionFeatures f = s.meter->measure(decodingBand(e));
  ++s.measurements;
  const bool again = !last && f.modulation.empty() && !s.winner && e.bandwidthHz() >= kModemBandHz && e.bandwidthHz() <= 4000.0 &&
                     s.measurements < kMeasurements;
  s.measured = !again;
  if (f.valid && f.modulation == "OOK") markKeyed(s);
  s.meter.reset();
  s.meterUtc = -1;
  if (again) s.meter = std::make_unique<FeatureMeter>(rate_, s.audioCentre, 8.0, s.width);
  // A telegraph's rate and shift are known better than from these seconds.
  if (isTelegraph(e) && e.wide.baud > 0) {
    f.modulation = "FSK";
    f.tones = 2;
    f.toneHz = {-0.5 * e.wide.shiftHz, 0.5 * e.wide.shiftHz};
    f.toneSpacingHz = e.wide.shiftHz;
    f.symbolRate = e.wide.baud;
  }
  if (aleSure(e)) aleFeatures(f, e.wide.dialHz);
  if (s.measurements > 1 && f.modulation.empty()) return;  // (no better than the first)
  // The learned model's opinion of the family (a prediction, kept apart
  // from the measurements).
  if (f.valid && FamilyModel::builtin().loaded()) {
    const FamilyPrediction p = FamilyModel::builtin().predict(f.vector);
    f.predicted = p.family;
    f.predictedConfidence = p.confidence;
    f.predictedSure = p.sure;
    f.modelVersion = FamilyModel::builtin().version();
  }
  // What the frequency lists give here; a catalogued mode they name goes
  // first among the consistent ones (the list is evidence that the mode is
  // used here, the measurements that this emission could be it).
  if (cfg_.frequencies)
    for (const auto& l : cfg_.frequencies->lookup(e.loHz, e.hiHz, 3, e.startUtc > 1e6 ? e.startUtc : -1)) f.listed.push_back({l.hz, l.label, l.mode, l.source});
  std::vector<ConsistentMode> consistent;
  for (const auto& m : Catalogue::builtin().match(f, 64)) {
    ConsistentMode c{m.mode, m.provenance, m.partial, m.frame, false, m.burst};
    for (const auto& l : f.listed) c.listed = c.listed || (!l.mode.empty() && l.mode == m.mode);
    consistent.push_back(std::move(c));
  }
  // As probabilities (Catalogue::score): the likeliest modes, at least 3 %
  // (with what agreed, where the parameters are consistent), and the chance
  // that it is none of the catalogue's.
  std::vector<std::string> listedModes;
  for (const auto& l : f.listed)
    if (!l.mode.empty()) listedModes.push_back(l.mode);
  const CatalogueScore score = Catalogue::builtin().score(f, e.centreHz, listedModes, 5);
  for (const auto& m : score.modes) {
    if (m.probability < 0.03) continue;
    ConsistentMode c;
    const auto it = std::find_if(consistent.begin(), consistent.end(), [&](const ConsistentMode& x) { return x.mode == m.mode; });
    if (it != consistent.end()) c = *it;
    else c.mode = m.mode;
    c.probability = m.probability;
    f.consistent.push_back(std::move(c));
  }
  f.unknownProbability = score.none;
  // A steady narrow line (on without a break over 8 s, not keyed, not FSK,
  // nothing decoded): the interference model learns it, and one on a comb
  // of them is labelled; its session ends (enforce), and the emission gets
  // no other. Measured first, always: a comb 6 Hz below every 4 kHz on the
  // user's recordings passes as close to stations on round frequencies (the
  // 10 MHz standard frequency, naval Morse at 10332 kHz), which keying or a
  // listing tell apart. Not where a frequency list names a station (within
  // 100 Hz).
  bool listedHere = false;
  for (const auto& l : f.listed) listedHere = listedHere || std::fabs(l.hz - e.centreHz) <= 100;
  if (cfg_.interference && !disabled("Interference") && f.valid && !s.winner && !s.chosen && e.bandwidthHz() <= 150 && !listedHere &&
      f.seconds >= 7.5 && f.offFraction < 0.1 && f.modulation != "OOK" && f.modulation != "FSK" && f.modulation != "MFSK") {
    if (cfg_.interference->observeLine(e.centreHz, s.lastUtc)) combsChanged_ = true;
    InterferenceComb comb;
    const bool on = cfg_.interference->onComb(e.centreHz, &comb);
    if (on) {
      emit(DecodeEvent{e.id, s.lastUtc, "Interference", InterferenceModel::describe(comb), e.centreHz, 1.0, true, nullptr});
      s.interference = true;
      s.winner = nullptr;
      s.candidates.clear();
    }
    std::lock_guard<std::mutex> l(linesMu_);
    measuredLines_.push_back({e.id, e.centreHz, on});
  }
  if (!f.valid) return;
  if (tlJob) tlJob->features.emplace_back(e.id, std::move(f));
  else if (featuresFn_) featuresFn_(e.id, f);
}

// Measured as a keyed tone: its CW candidate may pass without known words
// (keyedText), checked at once on what it has.
void DecoderHost::markKeyed(Session& s) {
  // PSK decoders cannot read a keyed tone; they ran on every narrow
  // emission (on a contest band, as much processing as the Morse decoders).
  if (!s.winner)
    s.candidates.erase(std::remove_if(s.candidates.begin(), s.candidates.end(),
                                      [](const std::unique_ptr<Candidate>& c) { return familyOf(c->name) == "PSK" && !c->passed; }),
                       s.candidates.end());
  for (auto& c : s.candidates)
    if (c->name == "CW" && !c->keyedEvidence) {
      c->keyedEvidence = true;
      if (!c->passed) c->check();
    }
}

// RTTY is sent at many rates and shifts (45.45, 50, 75, 100 Bd; 85, 170,
// 450, 850 Hz...): on a measured 2-FSK signal, RTTY decoders at its shift
// and at its measured rate (or, if that is unclear, the common rates) join
// the session's other candidates.
void DecoderHost::addMeasuredCandidates(Session& s) {
  s.measuredTried = true;
  if (s.winner || s.ale || s.chosen || s.telegraphic || !s.meter) return;
  const Emission& e = s.emission;
  const EmissionFeatures f = s.meter->measure(decodingBand(e));
  if (f.valid && f.modulation == "OOK") markKeyed(s);
  auto snap = [](double v, std::initializer_list<double> to, double tol) {
    double best = v, err = tol;  // the nearest within the tolerance
    for (double t : to)
      if (std::fabs(v - t) / t <= err) best = t, err = std::fabs(v - t) / t;
    return best;
  };
  // Single-carrier PSK at one of fldigi's rates: BPSK and QPSK at that rate.
  if (f.modulation == "PSK" && f.symbolRate > 0) {
    double baud = 0;
    for (double r : {31.25, 62.5, 125.0, 250.0, 500.0})
      if (std::fabs(f.symbolRate - r) <= 0.03 * r) baud = r;
    if (baud == 0 || 2.4 * baud + 200 > s.width) return;
    const std::string rate = baud == 31.25 ? "31" : baud == 62.5 ? "63" : std::to_string(static_cast<int>(baud));
    for (const std::string& name : {"PSK" + rate, "QPSK" + rate}) {
      if (std::find(s.plan.begin(), s.plan.end(), name) != s.plan.end()) continue;
      if (auto c = makeCandidate(name, rate_, cfg_.audioCentre, 0)) {
        // From the start of the session: the audio the meter kept.
        c->process(s.meter->audio().data(), s.meter->audio().size());
        s.candidates.push_back(std::move(c));
      }
      s.plan.push_back(name);
    }
    return;
  }
  if (f.modulation != "FSK" || f.toneSpacingHz < 60 || f.toneSpacingHz > 1100) return;
  const double shift = std::round(snap(f.toneSpacingHz, {85, 170, 200, 400, 425, 450, 500, 850, 1000}, 0.07));
  // The measured rate, and the common ones (measurements early in a
  // transmission can be off by a factor of two).
  std::vector<double> bauds = {45.45, 50, 75, 100};
  if (f.symbolRate >= 40 && f.symbolRate <= 160) {
    const double b = snap(f.symbolRate, {45.45, 50, 56.88, 75, 100, 110, 150}, 0.03);
    if (std::find(bauds.begin(), bauds.end(), b) == bauds.end()) bauds.insert(bauds.begin(), b);
  }
  if (shift + 300 > s.width) return;
  // The constant-weight code of T-600 at the measured rate (36, 50, 75, 100
  // or 150 Bd) and at 50 and 100 Bd (the rate read after 3 s is often off),
  // but not where SITOR is (100 Bd on 170 Hz, which has its own decoder).
  {
    std::vector<double> rates = {50, 100};
    const double m = f.symbolRate > 0 ? snap(f.symbolRate, {36, 50, 75, 100, 150}, 0.04) : 0;
    if (m == 36 || m == 75 || m == 150) rates.insert(rates.begin(), m);
    for (double b : rates) {
      // (Where SITOR may be, neither its rate nor half of it.)
      if ((b == 100 || b == 50) && std::fabs(f.toneSpacingHz - 170) <= 15) continue;
      char name[48];
      std::snprintf(name, sizeof name, "4:3 code %g/%.0f", b, shift);
      if (std::find(s.plan.begin(), s.plan.end(), name) != s.plan.end()) continue;
      auto c = std::make_unique<ConstantWeightCandidate>(rate_, cfg_.audioCentre, b, f.toneSpacingHz);
      c->process(s.meter->audio().data(), s.meter->audio().size());
      s.candidates.push_back(std::move(c));
      s.plan.push_back(name);
      for (auto& cw : s.candidates)
        if (cw->name == "CW") cw->wordsOnly = true;
    }
  }
  for (double baud : bauds) {
    char name[48];
    std::snprintf(name, sizeof name, "RTTY %g/%g", std::round(baud * 100) / 100, shift);
    if (std::find(s.plan.begin(), s.plan.end(), name) != s.plan.end()) continue;
    auto c = std::make_unique<RttyCandidate>(rate_, baud, shift, cfg_.audioCentre, name);
    // From the start of the session: the audio the meter kept.
    c->process(s.meter->audio().data(), s.meter->audio().size());
    s.candidates.push_back(std::move(c));
    s.plan.push_back(name);
  }
}

void DecoderHost::parkCw(Session& s) {
  for (auto& c : s.candidates) {
    if (c->name != "CW" || (s.winner && s.winner != c.get())) continue;
    auto p = std::make_unique<ParkedCw>();
    p->channelHz = s.channelHz;
    p->toneHz = s.channelHz + static_cast<CwCandidate*>(c.get())->toneOffsetHz();
    p->lastUtc = s.lastUtc;
    p->untilUtc = s.lastUtc + kParkSeconds;
    p->emissionId = s.emission.id;
    p->emissionHz = s.emission.centreHz;
    p->firstSent = s.firstSent;
    p->marker = s.marker;
    if (!s.marker.empty()) {
      p->untilUtc = 1e300;
      noteMarkerSpeed(s.marker, c->passed, static_cast<CwCandidate*>(c.get())->wpm());
    }
    static_cast<CwCandidate*>(c.get())->parkedAt();
    p->candidate = std::move(c);
    parkedCw_.push_back(std::move(p));
    break;
  }
  if (parkedCw_.size() > kMaxParked) expireParked(1e300, 1);
}

// A marker's Morse decoder that has read its station: its speed is kept
// for the next decoder there (this run) and reported (to be kept in the
// marker).
void DecoderHost::noteMarkerSpeed(const std::string& marker, bool passed, double wpm) {
  if (marker.empty() || !passed || wpm <= 0) return;
  markerWpm_[marker] = wpm;
  if (cfg_.markerTiming) cfg_.markerTiming(marker, wpm);
}

// Morse decoders whose station has not come back: what they still hold is
// read out and published (`count`: at most this many, oldest first, to make
// room: never a marker's). `now` 1e300 (a retune, the end): all of them. A
// marker's stays parked however long its station is off; after
// kParkSeconds what it holds is published (its tone, speed and levels kept).
void DecoderHost::expireParked(double now, std::size_t count) {
  const bool makeRoom = count != static_cast<std::size_t>(-1), all = now >= 1e299 && !makeRoom;
  auto publish = [this](ParkedCw& p) {
    p.candidate->flush();
    if (!p.candidate->passed) return;
    publishEarlier(*p.candidate, [this](const DecodeEvent& ev) { emit(ev); });
    std::vector<std::string> pieces;
    takeText(*p.candidate, true, p.lastUtc, pieces);
    for (auto& piece : pieces) {
      emit(pieceEvent(*p.candidate, p.emissionId, p.lastUtc, piece, p.emissionHz, !p.firstSent));
      p.firstSent = true;
    }
  };
  for (auto it = parkedCw_.begin(); it != parkedCw_.end() && count > 0;) {
    ParkedCw& p = **it;
    const bool marker = !p.marker.empty();
    if (marker && !all) {
      if (!makeRoom && !p.published && now > p.lastUtc + kParkSeconds) {
        publish(p);
        p.published = true;
      }
      ++it;
      continue;
    }
    if (!all && !makeRoom && p.untilUtc >= now) {
      ++it;
      continue;
    }
    publish(p);
    it = parkedCw_.erase(it);
    --count;
  }
}

std::unique_ptr<DecoderHost::ParkedCw> DecoderHost::takeParkedCw(const Emission& e, double b, const std::string& marker) {
  expireParked(e.startUtc);
  // A marker's station: its own decoder, kept however long it was off, if
  // its tone is near (another station in the marker's window gets a new
  // one, at the marker's speed).
  if (!marker.empty()) {
    auto best = parkedCw_.end();
    for (auto it = parkedCw_.begin(); it != parkedCw_.end(); ++it)
      if ((*it)->marker == marker && std::fabs((*it)->toneHz - e.centreHz) <= std::max(150.0, 0.5 * b) &&
          (best == parkedCw_.end() || std::fabs((*it)->toneHz - e.centreHz) < std::fabs((*best)->toneHz - e.centreHz)))
        best = it;
    if (best != parkedCw_.end()) {
      auto p = std::move(*best);
      parkedCw_.erase(best);
      return p;
    }
  }
  const double reach = std::max(25.0, 0.5 * b);
  // By the tone it last followed, or by its station's frequency (the
  // emission it was in: a strong station's power-weighted centre moves with
  // its key clicks, and its next piece was read from scratch). By the
  // emission's frequency only while the tone is within 100 Hz of it: a
  // decoder that went over to another station 500 Hz away, taken back to
  // the first one's frequency, went on reading the other, and the first
  // station was never read (a user's 40 m recording).
  auto distance = [&](const ParkedCw& p) {
    const double byTone = std::fabs(p.toneHz - e.centreHz);
    return std::fabs(p.toneHz - p.emissionHz) <= 100.0 ? std::min(byTone, std::fabs(p.emissionHz - e.centreHz)) : byTone;
  };
  // Of those as near (within 10 Hz of the nearest), the one that knows its
  // station best: passed, then one that found it is Morse sent by
  // frequency shift. Both tones of such a station are emissions, each with
  // a decoder, and both decoders wait at the key-down tone; the one that
  // found the pair reads the station, the other may never pass (on a
  // user's 4538 kHz recording, the station's text then stayed unread).
  auto evidence = [](const ParkedCw& p) {
    const auto* cw = static_cast<const CwCandidate*>(p.candidate.get());
    return p.candidate->passed ? 2 : (cw->keyUpTone() || cw->vouched()) ? 1 : 0;
  };
  double nearest = reach;
  for (const auto& p : parkedCw_) nearest = std::min(nearest, distance(*p));
  auto best = parkedCw_.end();
  for (auto it = parkedCw_.begin(); it != parkedCw_.end(); ++it) {
    if (distance(**it) > std::min(reach, nearest + 10.0)) continue;
    if (best == parkedCw_.end() || evidence(**it) > evidence(**best) ||
        (evidence(**it) == evidence(**best) && distance(**it) < distance(**best)))
      best = it;
  }
  if (best == parkedCw_.end()) return nullptr;
  auto p = std::move(*best);
  parkedCw_.erase(best);
  return p;
}

void DecoderHost::endSession(std::map<int, std::unique_ptr<Session>>::iterator it, bool park) {
  // Its samples of this block first (sessions' iterators stay valid).
  runPending();
  Session& s = *it->second;
  if (s.meter && !s.measured && s.meter->seconds() >= 1.5) reportFeatures(s, true);
  // The Morse decoder kept for the next emission here is not flushed: its
  // station usually comes back within seconds, and the decoder continues as
  // if it had not paused (a word is not cut at the detector's pause).
  auto kept = [&](const Candidate* c) { return park && c->name == "CW" && (!s.winner || s.winner == c); };
  for (auto& c : s.candidates)
    if (!kept(c.get())) c->flush();
  Candidate* w = s.winner;
  if (!w)
    for (auto& c : s.candidates)
      if (c->passed) {
        w = c.get();
        break;
      }
  if (w) {
    publishEarlier(*w, [this](const DecodeEvent& ev) { emit(ev); });
    std::vector<std::string> pieces;
    takeText(*w, !kept(w), s.lastUtc, pieces);
    for (auto& p : pieces) {
      emit(pieceEvent(*w, s.emission.id, s.lastUtc, p, placeOf(s.emission, s.channelHz, *w), !s.firstSent));
      s.firstSent = true;
    }
  }
  if (park) parkCw(s);
  ch_.removeChannel(it->first);
  byEmission_.erase(s.emission.id);
  sessions_.erase(it);
}

void DecoderHost::channelSamples(int id, const cfloat* samples, std::size_t n, uint64_t firstSample) {
  auto fit = ftx_.find(id);
  if (fit != ftx_.end()) {
    ftxSamples(*fit->second, samples, n, firstSample);
    return;
  }
  // Sessions and HFDL channels: kept until the block ends (runPending).
  if (hfdl_.count(id) || sessions_.count(id) || lockChannels_.count(id))
    pending_[id].push_back({std::vector<cfloat>(samples, samples + n), firstSample});
}

void DecoderHost::sessionSamples(Session& s, const cfloat* samples, std::size_t n, uint64_t firstSample) {
  using Clock = std::chrono::steady_clock;
  const auto t0 = Clock::now();
  auto lap = [](Clock::time_point& t) {
    const auto now = Clock::now();
    const double d = std::chrono::duration<double>(now - t).count();
    t = now;
    return d;
  };
  auto at = t0;
  s.lastUtc = utcOf(firstSample) + static_cast<double>(n) / rate_;
  if (s.startedUtc < 0) s.startedUtc = s.lastUtc;
  for (auto& v : s.views) {
    v.audio.resize(n);
    for (std::size_t i = 0; i < n; ++i) v.audio[i] = (samples[i] * v.nco.next()).real();
  }
  auto& busy = busyMap();
  busy["channels of signals"] += lap(at);
  for (auto& c : s.candidates) {
    c->beforeAudio(utcOf(firstSample));
    if (c->name == "CW") static_cast<CwCandidate*>(c.get())->quiet(s.emission.overlaid && s.lastUtc - s.emission.seenUtc > kOverlaidQuietSeconds);
    c->process(s.views[static_cast<std::size_t>(c->view)].audio.data(), n);
    busy["decoder " + familyOf(c->name)] += lap(at);
  }
  // The meter measures from the emission's start: what the pre-roll brings
  // from before it is the noise before the signal.
  const bool started = s.lastUtc >= s.emission.startUtc - 0.15;
  struct Account {
    Session& s;
    std::map<std::string, double>& busy;
    double& inside;
    Clock::time_point t0, at;
    ~Account() {
      const auto now = Clock::now();
      busy[s.candidates.empty() ? "measuring signals no decoder fits" : "measuring signals"] +=
          std::chrono::duration<double>(now - at).count();
      const double all = std::chrono::duration<double>(now - t0).count();
      s.cpu += all;
      inside += all;
    }
  } account{s, busy, insideTime(), t0, at};
  if (s.telegraph && started) {
    s.telegraph->process(s.views[0].audio.data(), n);
    const bool is = s.telegraph->now().found();
    for (auto& c : s.candidates)
      if (c->name == "CW" || c->name == "TIME" || familyOf(c->name) == "PSK") c->notThis = is;
  }
  if (s.meter && !s.measured && started) {
    if (s.meterUtc < 0) s.meterUtc = s.lastUtc;
    s.meter->add(s.views[0].audio.data(), n);
    if (!s.measuredTried && s.meter->seconds() >= 3.0) {
      addMeasuredCandidates(s);
      prune(s);
    }
    if (s.meter->full()) reportFeatures(s);
  }

  if (!s.winner) {
    for (auto& c : s.candidates)
      if (c->passed) {
        s.winner = c.get();
        break;
      }
    if (s.winner) {
      // Keep the winner, drop the others.
      for (auto& c : s.candidates)
        if (c.get() == s.winner) {
          auto keep = std::move(c);
          s.candidates.clear();
          s.candidates.push_back(std::move(keep));
          break;
        }
    }
  }
  if (s.winner) {
    publishEarlier(*s.winner, [this](const DecodeEvent& ev) { emit(ev); });
    std::vector<std::string> pieces;
    takeText(*s.winner, false, s.lastUtc, pieces);
    for (auto& p : pieces) {
      emit(pieceEvent(*s.winner, s.emission.id, s.lastUtc, p, placeOf(s.emission, s.channelHz, *s.winner), !s.firstSent));
      s.firstSent = true;
    }
  }
}

void DecoderHost::ftxSamples(FtxBand& b, const cfloat* samples, std::size_t n, uint64_t firstSample) {
  const auto clock0 = std::chrono::steady_clock::now();
  struct Account {
    std::map<std::string, double>& busy;
    double& inside;
    bool wspr;
    std::chrono::steady_clock::time_point t0;
    ~Account() {
      const double d = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      busy[wspr ? "WSPR sub-bands" : "FT8/FT4 sub-bands"] += d;
      inside += d;
    }
  } account{busy_, inside_, b.wspr, clock0};
  const double t0 = utcOf(firstSample);
  for (std::size_t i = 0; i < n; ++i) {
    const double t = t0 + static_cast<double>(i) / rate_;
    // A gap longer than a slot (lost IQ, a pause): what was before it is
    // decoded if it can be, and the band starts again.
    if (b.slot >= 0 && t > b.audioUtc + static_cast<double>(b.audio.size()) / rate_ + b.slotSeconds) {
      submitSlot(b);
      b.slot = -1;
    }
    if (b.slot < 0) {
      // The first slot: the one we are in, unless joined more than half a
      // second into it (transmissions started before we listened; WSPR's
      // start 1 s into theirs), then the next.
      b.slot = static_cast<long long>(std::floor(t / b.slotSeconds));
      if (t - static_cast<double>(b.slot) * b.slotSeconds > (b.wspr ? 1.0 : 0.5)) ++b.slot;
      b.audio.clear();
      b.audioUtc = t;
    }
    const double at = std::round((t - b.audioUtc) * rate_);
    const float v = (samples[i] * b.nco.next()).real();
    if (at >= 0) {
      const auto k = static_cast<std::size_t>(at);
      if (k >= b.audio.size()) b.audio.resize(k + 1, 0.0f);
      b.audio[k] = v;
    }
    // The slot and the margin after it are in: decode it, and keep only
    // what the next slot's margin before it needs.
    if (t >= static_cast<double>(b.slot + 1) * b.slotSeconds + b.after) {
      submitSlot(b);
      ++b.slot;
      const double keepFrom = static_cast<double>(b.slot) * b.slotSeconds - b.before;
      const double drop = std::floor((keepFrom - b.audioUtc) * rate_);
      if (drop > 0) {
        const auto d = std::min(b.audio.size(), static_cast<std::size_t>(drop));
        b.audio.erase(b.audio.begin(), b.audio.begin() + static_cast<std::ptrdiff_t>(d));
        b.audioUtc += static_cast<double>(d) / rate_;
      }
    }
  }
}

void DecoderHost::submitSlot(FtxBand& b) {
  // FT8: 79 symbols of 0.16 s from 0.5 s into the slot end at 13.1 s, but
  // the last 7 are a sync pattern (the data ends at 12.0 s); FT4: 105 of
  // 0.048 s end at 5.5 s, its last 4 sync symbols at 5.3 s. A slot cut short
  // (the end of a recording) is decoded if it holds all the data.
  // WSPR: 162 symbols of 0.683 s from 1 s end at 111.6 s (the last two
  // carry tail bits of the code, which the decoder can do without).
  if (!worker_ || b.slot < 0) return;
  const double need = b.wspr ? 110.3 : b.ft4 ? 5.35 : 12.1;
  const double slotUtc = static_cast<double>(b.slot) * b.slotSeconds;
  const double audioEnd = b.audioUtc + static_cast<double>(b.audio.size()) / rate_;
  if (audioEnd < slotUtc + need) return;
  // The slot with its margins; what was not heard (before we listened, or
  // past the end of a recording) is silence.
  const double start = slotUtc - b.before;
  std::vector<float> audio(static_cast<std::size_t>(std::llround((b.before + b.slotSeconds + b.after) * rate_)), 0.0f);
  const long long offset = std::llround((start - b.audioUtc) * rate_);
  for (std::size_t k = 0; k < audio.size(); ++k) {
    const long long src = offset + static_cast<long long>(k);
    if (src >= 0 && src < static_cast<long long>(b.audio.size())) audio[k] = b.audio[static_cast<std::size_t>(src)];
  }
  // (The decoder's time offsets count from the start of the audio.)
  worker_->submit({b.dialHz, b.ft4, start, std::move(audio), b.wspr});
}

void DecoderHost::poll() {
  if (!worker_) return;
  for (auto& r : worker_->take()) {
    // Tone 0 at audioHz; the signal's centre is 3.5 (FT8) or 1.5 (FT4)
    // tone spacings above.
    // (WSPR's audioHz is its middle.)
    const double spacing = r.ft4 ? 20.833 : 6.25;
    const double freq = r.dialHz + r.msg.audioHz + (r.wspr ? 0.0 : (r.ft4 ? 1.5 : 3.5) * spacing);
    const double utc = r.slotUtc + r.msg.dtSeconds;
    uint64_t id = 0;
    for (const auto& [eid, e] : active_)
      if (freq >= e.loHz - 10 && freq <= e.hiHz + 10 && utc + (r.wspr ? 112 : 13) >= e.startUtc && utc <= e.endUtc + 3) {
        id = eid;
        break;
      }
    FtxBand* band = nullptr;
    for (auto& [cid, b] : ftx_)
      if (b->dialHz == r.dialHz && b->ft4 == r.ft4 && b->wspr == r.wspr) band = b.get();
    bool first = true;
    if (band && id) first = band->emissionsReported.insert(id).second;
    std::string text = r.msg.text;
    if (r.wspr) text += " (SNR " + std::to_string(r.msg.score) + " dB)";
    emit({id, utc, r.wspr ? "WSPR" : r.ft4 ? "FT4" : "FT8", text, freq, 1.0, first, nullptr});
  }
}

void DecoderHost::flush() {
  runPending();
  while (!sessions_.empty()) endSession(sessions_.begin());
  for (auto& [id, b] : locks_) closeLock(*b);
  expireParked(1e300);
  for (auto& [id, b] : ftx_) {
    submitSlot(*b);
    b->slot = -1;
    b->audio.clear();
  }
  if (worker_) worker_->wait();
  poll();
}

DecoderHost::Usage DecoderHost::usage() const {
  Usage u;
  u.seconds = busy_;
  u.inside = inside_;
  if (worker_) worker_->addUsage(u.seconds);
  for (const auto& [id, s] : sessions_) {
    SessionInfo i;
    i.emissionId = s->emission.id;
    i.centreHz = s->emission.centreHz;
    i.channelHz = s->channelHz;
    i.widthHz = s->emission.bandwidthHz();
    i.snrDb = s->emission.meanSnrDb;
    i.state = s->winner ? "decoding" : s->candidates.empty() ? "measuring" : "trying";  // (the band service's: its decoder is CW)
    if (s->winner) i.decoder = s->winner->name;
    else
      for (const auto& c : s->candidates) i.decoder += (i.decoder.empty() ? "" : ", ") + c->name;
    i.ageSeconds = s->startedUtc >= 0 ? s->lastUtc - s->startedUtc : 0;
    i.cpuSeconds = s->cpu;
    u.sessions.push_back(i);
  }
  for (const auto& [id, b] : locks_) {
    if (b->channel < 0) continue;
    SessionInfo i;
    i.emissionId = b->open ? b->reading : 0;
    i.centreHz = b->open ? b->readingHz : b->lock.hz;
    i.channelHz = b->lock.hz;
    i.widthHz = b->width;
    i.state = b->open ? "locked" : "waiting";
    i.decoder = b->lock.decoder;
    i.ageSeconds = b->startedUtc >= 0 ? b->lastUtc - b->startedUtc : 0;
    i.cpuSeconds = b->cpu;
    i.lock = id;
    u.sessions.push_back(i);
  }
  auto count = [&u](char why, int n) { (why == 'g' ? u.givenUp : why == 'i' ? u.ignored : u.measuredOnly) += n; };
  for (const auto& [why, n] : leftBefore_) count(why, n);
  for (const auto& [id, why] : left_) count(why, 1);
  u.leftKept = left_.size();
  for (const auto& [id, e] : active_) {
    auto l = left_.find(id);
    if (l != left_.end() && !byEmission_.count(id)) u.leftRecent.emplace_back(id, l->second);
  }
  return u;
}

}  // namespace hfc
