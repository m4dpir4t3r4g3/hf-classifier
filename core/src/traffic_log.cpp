#include "hfc/traffic_log.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <set>
#include <sstream>

#include "hfc/json.hpp"

namespace hfc {

namespace {

bool digit(char c) { return c >= '0' && c <= '9'; }
bool allDigits(const std::string& s) { return !s.empty() && std::all_of(s.begin(), s.end(), digit); }
bool starts(const std::string& s, const char* p) { return s.rfind(p, 0) == 0; }

// Letters, a Cyrillic one (two bytes in UTF-8) counted as one.
std::size_t lengthOf(const std::string& s) {
  return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
}

// Figures as they are sent: T and O for 0 in a group with a figure in it.
std::string figures(const std::string& s) {
  if (std::none_of(s.begin(), s.end(), digit)) return s;
  std::string o = s;
  for (char& c : o)
    if (c == 'T' || c == 'O') c = '0';
  return o;
}

// Words of procedure and of contacts, never a callsign.
const std::set<std::string>& words() {
  static const std::set<std::string> w = {
      "ABT",  "AGE",  "AGN",  "ALL",  "AND",  "ANT",  "ARE",  "BEST", "BTU",  "CFM",  "CPY",  "CUL",  "CUAGN", "CQ",   "DEAR", "DLR",
      "DR",   "FER",  "FINE", "FOR",  "FREQ", "FROM", "GOOD", "GUD",  "HAVE", "HERE", "HI",   "HOPE", "HPE",   "HR",   "HVE",  "HW",
      "INFO", "LID",  "MNI",  "MSG",  "NAME", "NICE", "NIL",  "NOT",  "NOW",  "NR",   "OK",   "OM",   "OP",    "PSE",  "PWR",  "QRK",
      "QRL",  "QRM",  "QRN",  "QRP",  "QRQ",  "QRS",  "QRT",  "QRU",  "QRV",  "QRX",  "QRZ",  "QSA",  "QSB",   "QSK",  "QSL",  "QSO",
      "QSP",  "QSV",  "QSX",  "QSY",  "QTC",  "QTH",  "QTR",  "QYT",  "RCVR", "REST", "RIG",  "RPT",  "RST",   "RYRY", "SML",  "SRI",
      "SVC",  "TEMP", "TEST", "THE",  "THIS", "TKS",  "TNX",  "TU",   "UFB",  "UR",   "VERY", "VIA",  "VVV",   "WID",  "WITH", "WKD",
      "WRK",  "WX",   "XMAS", "YES",  "YOU",  "YOUR", "ENN",  "TTT",  "EEE",  "73",   "88"};
  return w;
}

// Words of weather forecasts in Russian, as Morse has them (X for the soft
// sign, W for V), and in English.
const std::set<std::string>& weatherWords() {
  static const std::set<std::string> w = {
      "PROGNOZ", "POGODY", "POGODA", "METEO", "WETER", "WETRA", "SILOJ", "PORYWY", "PORYWAMI", "PEREMENNYE", "PEREMENNYJ", "SEWERNYJ", "ZAPADNYJ",
      "WOSTO\xD0\xA7NYJ", "\xD0\xAEVNYJ", "OBLA\xD0\xA7NOSTX", "WIDIMOSTX", "TUMAN", "TUMANE", "SNEG", "SNEGE", "DOVDX", "DOVDE", "OSADKI", "METELX",
      "BALLA", "BALLOW", "WOLNENIE", "WYSOTA", "TEMPERATURA", "GRADUSOW", "GRADUSA", "OBLEDENENIE", "FORECAST", "WEATHER", "WIND", "WINDS", "GALE",
      "VISIBILITY", "KNOTS", "SEA", "SWELL", "ROUGH", "MODERATE", "RAIN", "FOG", "BEAUFORT"};
  return w;
}

// Something a station may be called: three to six letters and figures, a
// letter among them, not a word of procedure nor all one character.
bool callLike(const std::string& s) {
  const std::size_t n = lengthOf(s);
  if (n < 3 || n > 6 || words().count(s)) return false;
  bool letter = false, same = true;
  std::size_t figure = 0;
  for (char c : s) {
    const bool l = (c >= 'A' && c <= 'Z') || (static_cast<unsigned char>(c) & 0x80);
    if (!l && !digit(c)) return false;
    letter = letter || l;
    figure += digit(c);
    same = same && c == s.front();
  }
  if (!letter || same) return false;
  // (Made of E, T, I and 5 only: noise read as Morse.)
  return s.find_first_not_of("ETI5HS") != std::string::npos && 2 * figure <= n + 1;
}

struct Token {
  std::string s;        // "=" and "<AR>" are tokens of their own
  bool prosign = false;
};

std::vector<Token> tokens(const std::string& text) {
  std::vector<Token> out;
  std::string cur;
  auto push = [&] {
    // A station running AR into the callsign after it: "=ARRMIK".
    if (!cur.empty() && !out.empty() && out.back().s == "=" && starts(cur, "AR") && lengthOf(cur) >= 6 && cur != "ARRIVE") {
      out.push_back({"<AR>", true});
      cur = cur.substr(2);
    }
    if (!cur.empty()) out.push_back({cur, false});
    cur.clear();
  };
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '<') {
      const std::size_t e = text.find('>', i);
      if (e != std::string::npos && e - i <= 4) {
        push();
        out.push_back({text.substr(i, e - i + 1), true});
        i = e;
        continue;
      }
    }
    if (c == '=') {
      push();
      out.push_back({"=", true});
    } else if (static_cast<unsigned char>(c) & 0x80 || std::isalnum(static_cast<unsigned char>(c))) {
      cur += c;
    } else if (c == '/' && !cur.empty()) {
      cur += c;
    } else {
      push();
    }
  }
  push();
  return out;
}

// How far two callsigns are apart: 1 if one character was read wrong,
// left out or put in.
bool oneOff(const std::string& a, const std::string& b) {
  if (a == b) return true;
  const std::string& s = a.size() < b.size() ? a : b;
  const std::string& l = a.size() < b.size() ? b : a;
  if (l.size() - s.size() > 1) return false;
  std::size_t i = 0;
  while (i < s.size() && s[i] == l[i]) ++i;
  return s.size() == l.size() ? s.compare(i + 1, std::string::npos, l, i + 1, std::string::npos) == 0
                              : s.compare(i, std::string::npos, l, i + 1, std::string::npos) == 0;
}

// What noise (or a modem) read as Morse is made of: E, T, I, S, H and 5.
std::size_t noisy(const std::string& s) {
  return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), [](char c) { return std::string("ETISH5").find(c) != std::string::npos; }));
}

// "D R A Y D R A Y": a callsign in single letters, once or repeated.
std::string spelt(const std::vector<Token>& t, std::size_t i) {
  std::string s;
  for (; i < t.size() && !t[i].prosign && t[i].s.size() == 1; ++i) s += t[i].s;
  for (std::size_t times : {3, 2})
    if (s.size() >= 3 * times && s.size() % times == 0) {
      const std::string one = s.substr(0, s.size() / times);
      bool all = true;
      for (std::size_t k = 1; k < times; ++k) all = all && s.compare(k * one.size(), one.size(), one) == 0;
      if (all) return one;
    }
  return s.size() <= 6 ? s : std::string();
}

struct Call {
  int total = 0;      // times it was named
  int named = 0;      // ... as the one calling, called or signing
  int sure = 0;       // ... in a place only a callsign can have
  int addressee = 0;  // "FOR X"
  int answers = 0;    // "X R 376"
  int order = 0;
};

void readMorse(const std::string& text, TrafficEntry& e) {
  const std::vector<Token> t = tokens(text);
  const std::size_t n = t.size();
  auto word = [&](std::size_t i) -> std::string { return i < n && !t[i].prosign ? t[i].s : std::string(); };
  // A text in words has long ones, and those of five and six letters in it are
  // no callsigns: "M/S TA0 DE SROKA RAJONAH" in a weather report ("MORE 1
  // SROKA" misread).
  const auto wordy = [&](std::size_t i, std::size_t least) {
    return i < n && !t[i].prosign && lengthOf(t[i].s) >= least && std::none_of(t[i].s.begin(), t[i].s.end(), digit) &&
           t[i].s.find_first_of("*/?.,-") == std::string::npos && 5 * noisy(t[i].s) <= 4 * lengthOf(t[i].s);
  };
  int longWords = 0;
  for (std::size_t i = 0; i < n; ++i) longWords += wordy(i, 7);
  auto plain = [&](std::size_t i) { return longWords >= 2 && wordy(i, 5); };
  auto isCall = [&](std::size_t i) { return i < n && !t[i].prosign && callLike(t[i].s) && !plain(i); };
  std::map<std::string, Call> calls;
  int order = 0;
  auto note = [&](const std::string& c, int Call::*role, bool sure) {
    Call& k = calls[c];
    if (!k.total) k.order = order++;
    ++k.total;
    ++(k.*role);
    if (sure) ++k.sure;
  };
  std::vector<std::string> numbers, mentioned;
  auto numberIn = [&](std::vector<std::string>& numbers, std::string s) {
    s = figures(s);
    if (!allDigits(s) || s.size() > 4) return;
    while (s.size() > 1 && s[0] == '0') s.erase(0, 1);
    if (s != "0" && std::find(numbers.begin(), numbers.end(), s) == numbers.end()) numbers.push_back(s);
  };
  auto number = [&](const std::string& s) { numberIn(numbers, s); };
  int clear = 0, tests = 0, shipGroups = 0;
  int longer = 0, jumbled = 0, readable = 0;  // tokens of 3 and more; long ones of letters and figures mixed, or of noise; plain words
  std::size_t letters = 0, vowels = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const std::string& w = t[i].s;
    if (t[i].prosign) continue;
    const std::string next = word(i + 1);
    if (w == "DE") {
      if (plain(i + 1)) continue;
      // (The callsign may be sent twice or three times: once here.)
      if (i > 0 && isCall(i - 1)) note(word(i - 1), &Call::named, true);
      if (isCall(i + 1)) note(next, &Call::named, true);
      else if (const std::string c = spelt(t, i + 1); callLike(c)) note(c, &Call::named, true);
      if (i > 0 && word(i - 1) == "VVV") ++tests;
      continue;
    }
    if (w == "FOR") {
      // Addressees, until something else; "RCD 88" may come apart.
      std::size_t k = i + 1;
      while (k < n && !t[k].prosign) {
        std::string c = t[k].s;
        std::size_t used = 1;
        if (lengthOf(c) == 3 && std::none_of(c.begin(), c.end(), digit) && word(k + 1).size() == 2 && (digit(word(k + 1)[0]) || digit(word(k + 1)[1]))) c += word(k + 1), used = 2;
        if (!callLike(c) || plain(k)) break;
        note(c, &Call::addressee, true);
        k += used;
      }
      continue;
    }
    if (isCall(i)) {
      const bool five = lengthOf(w) == 5 && std::none_of(w.begin(), w.end(), digit);  // (as likely a group of five)
      const std::string after = figures(word(i + 2));
      if (next == "R" && allDigits(after) && after.size() <= 4) {
        note(w, &Call::answers, true);
        number(after);
      } else if (next == "K" && (i + 2 >= n || t[i + 2].prosign || word(i + 2).size() > 1) && i > 0 && (t[i - 1].prosign || !five)) {
        note(w, &Call::named, t[i - 1].prosign);
      } else if (next == "RPT" || next == "NR" || next == "QSL" || next == "QRU" || next == "QTC" || next == "QSA" || next == "QRV" ||
                 (next == "OK" && !five)) {
        note(w, &Call::named, next == "RPT" || next == "QTC");
      }
    }
    // ("NR 5" may be another message this one speaks of: the message's own
    // only where nothing else numbers it.)
    if ((w == "NR" || w == "QTC" || w == "QSL") && !next.empty()) numberIn(w == "NR" ? mentioned : numbers, next);
    // A radiogram's heading: number, groups, day, time, number again.
    if (i + 4 < n) {
      const std::string a = figures(w), b = figures(word(i + 1)), c = figures(word(i + 2)), d = figures(word(i + 3));
      const bool whole = allDigits(a) && a.size() <= 4 && allDigits(b) && b.size() <= 3 && allDigits(c) && c.size() <= 2 &&
                         std::atoi(c.c_str()) >= 1 && std::atoi(c.c_str()) <= 31 && allDigits(d) && d.size() == 4 &&
                         std::atoi(d.c_str()) < 2400;
      if (whole && (figures(word(i + 4)) == a || t[i + 4].s == "=")) {
        number(a);
        if (i > 0 && isCall(i - 1) && word(i - 1) != "QTC") note(word(i - 1), &Call::named, true);
      }
    }
    // Groups of five, and among them a ship's weather report (WMO FM 13):
    // day, hour and wind's unit; 99 and the latitude; quadrant, longitude.
    const std::string g = figures(w);
    const std::size_t len = lengthOf(w);
    const auto nFigures = static_cast<std::size_t>(std::count_if(w.begin(), w.end(), digit));
    if (len >= 3) ++longer;
    if (len >= 5 && ((nFigures > 0 && nFigures + 2 < len && len > nFigures + 1) || 2 * noisy(w) > len + 2)) ++jumbled;
    if (len >= 4 && len != 5 && nFigures == 0 && 5 * noisy(w) <= 4 * len) ++readable;
    if (len >= 4 && nFigures == 0) {
      letters += len;
      for (const char* v : {"A", "E", "I", "O", "U", "Y", "\xD0\xAE", "\xD0\xAF"})
        for (std::size_t p = w.find(v); p != std::string::npos; p = w.find(v, p + 1)) ++vowels;
    }
    if (len == 5) {
      const int figuresIn = static_cast<int>(std::count_if(g.begin(), g.end(), digit));
      if (figuresIn >= 4 ? noisy(w) < 5 || allDigits(g) : figuresIn == 0 && !words().count(w) && noisy(w) <= 3) ++e.groups;
      const std::string la = figures(word(i + 1)), lo = figures(word(i + 2));
      if (allDigits(g) && la.size() == 5 && allDigits(la) && starts(la, "99") && lo.size() == 5 && allDigits(lo) &&
          (lo[0] == '1' || lo[0] == '3' || lo[0] == '5' || lo[0] == '7')) {
        const int day = std::atoi(g.substr(0, 2).c_str()), hour = std::atoi(g.substr(2, 2).c_str());
        const double lat = std::atoi(la.c_str() + 2) / 10.0, lon = std::atoi(lo.c_str() + 1) / 10.0;
        if (day >= 1 && day <= 31 && hour < 24 && lat <= 90 && lon <= 180) {
          char b[96];
          std::snprintf(b, sizeof b, "%.1f %c %.1f %c, day %d, %02d UTC", lat, lo[0] == '1' || lo[0] == '7' ? 'N' : 'S', lon,
                        lo[0] == '1' || lo[0] == '3' ? 'E' : 'W', day, hour);
          if (e.note.empty()) e.note = b;
          ++shipGroups;
        }
      }
    }
    if (words().count(w) && w != "NR" && w != "RPT" && w != "QSL" && w != "FOR" && w != "VVV" && w != "SML" && w != "QTC" && w != "73" && w != "88") ++clear;
  }
  if (numbers.empty()) numbers = mentioned;
  // A callsign read wrong once or twice is the one it is nearly, read often.
  for (auto it = calls.begin(); it != calls.end();) {
    auto to = calls.end();
    for (auto o = calls.begin(); o != calls.end(); ++o)
      if (o != it && o->second.total >= 3 * it->second.total && oneOff(it->first, o->first) && (to == calls.end() || o->second.total > to->second.total)) to = o;
    if (to == calls.end()) {
      ++it;
      continue;
    }
    to->second.total += it->second.total;
    to->second.named += it->second.named;
    to->second.addressee += it->second.addressee;
    to->second.answers += it->second.answers;
    it = calls.erase(it);
  }
  // (One heard once, beside one heard six times and more: a misreading of it,
  // or of the VVV before it.)
  int most = 0;
  for (const auto& [c, k] : calls) most = std::max(most, k.total);
  for (auto it = calls.begin(); it != calls.end();) {
    const Call& k = it->second;
    const bool keep = (k.sure || k.total >= 2) && 6 * k.total > most && !oneOff(it->first, "VVV");
    it = keep ? std::next(it) : calls.erase(it);
  }
  // The main station: the one named most, of those that call, are called or
  // sign. Who only answers, or is only written to, is a correspondent.
  const std::string* main = nullptr;
  for (const auto& [c, k] : calls) {
    if (k.named == 0 || k.answers > k.named) continue;
    if (!main) {
      main = &c;
      continue;
    }
    const Call& m = calls[*main];
    if (k.total > m.total || (k.total == m.total && k.order < m.order)) main = &c;
  }
  if (main) e.mainStation = *main;
  std::vector<std::pair<int, std::string>> others;
  for (const auto& [c, k] : calls)
    if (c != e.mainStation) others.emplace_back(k.order, c);
  std::sort(others.begin(), others.end());
  for (const auto& o : others) e.correspondents.push_back(o.second);

  e.messages = numbers;
  // Groups of five are what most of it is made of, not a few among words, or
  // among what noise reads as.
  const bool traffic = shipGroups || (e.groups >= 3 && 5 * e.groups >= 2 * longer && jumbled < e.groups) ||
                       (!numbers.empty() && !calls.empty() && e.groups >= 1 && jumbled <= e.groups);
  // Words of any length, with vowels as a language has them.
  const bool prose = !traffic && readable >= 5 && 2 * readable >= e.groups && jumbled <= readable / 3 && letters > 0 &&
                     100 * vowels >= 30 * letters && 100 * vowels <= 55 * letters && 2 * readable >= longer / 2;
  const bool contact = !calls.empty();
  if (traffic) {
    e.exchange = contact ? "contact_traffic" : "messages";
    e.traffic = shipGroups ? "other" : "cipher";
  } else if (contact) {
    if (prose) e.traffic = "clear";
    e.exchange = !numbers.empty() ? "contact_traffic" : "contact";
    if (clear >= 3) e.traffic = "clear";
  } else if (prose) {
    e.exchange = "messages";
    e.traffic = "clear";
  } else if (clear >= 4 && jumbled < clear) {
    e.exchange = "contact";
    e.traffic = "clear";
  }
  // Warnings to shipping: PRIP (a Russian coastal one), NAVAREA, NAVIP; or
  // positions as they stand in them, degrees/minutes/tenths or seconds.
  int warning = 0;
  for (const Token& x : t) {
    if (x.s == "PRIP" || x.s == "NAVAREA" || x.s == "NAVIP") warning += 3;
    int deg = 0, min = 0, part = 0;
    char rest = 0;
    if (std::sscanf(x.s.c_str(), "%d/%d/%d%c", &deg, &min, &part, &rest) == 3 && deg <= 180 && min < 60 && part < 60) ++warning;
  }
  const bool navwarn = warning >= 3 && !shipGroups;
  std::set<std::string> weather;
  for (const Token& x : t)
    if (weatherWords().count(x.s)) weather.insert(x.s);
  if (navwarn) {
    e.purpose = "navwarn";
    e.exchange = contact ? "contact_traffic" : "messages";
    e.traffic = "clear";
  } else if (shipGroups) {
    e.purpose = "weather";
  } else if (weather.size() >= 3) {
    e.purpose = "forecast";
    e.exchange = contact ? "contact_traffic" : "messages";
    e.traffic = "clear";
  } else if (tests >= 2 && !traffic) {
    e.purpose = "test";
  }
  e.count = std::max<int>(traffic || navwarn || weather.size() >= 3 ? 1 : 0, static_cast<int>(numbers.size()));
  if (e.count == 0 && prose) e.count = 1;
  e.understood = !e.exchange.empty();
}

// --- Voice -----------------------------------------------------------------

// A transcript's words, upper case, one character each: Cyrillic ones as
// 0x80 + their place from U+0410 (A), which makes them easy to compare.
std::vector<std::string> spoken(const std::string& text) {
  std::vector<std::string> out;
  std::string cur;
  auto push = [&] {
    if (!cur.empty()) out.push_back(cur);
    cur.clear();
  };
  for (std::size_t i = 0; i < text.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      if (std::isalnum(c)) cur += static_cast<char>(std::toupper(c));
      else if (c == '/' && !cur.empty() && digit(cur.back())) cur += '/';
      else if (c != '-' || cur.empty() || !digit(cur.back())) push();  // ("1-2-3" is one number)
    } else if ((c & 0xE0) == 0xC0 && i + 1 < text.size()) {
      const unsigned u = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(text[++i]) & 0x3Fu);
      if (u >= 0x410 && u <= 0x44F) cur += static_cast<char>(0x80 + (u >= 0x430 ? u - 0x430 : u - 0x410));
      else if (u == 0x401 || u == 0x451) cur += static_cast<char>(0x85);  // (io as ie)
      else push();
    } else {
      while (i + 1 < text.size() && (static_cast<unsigned char>(text[i + 1]) & 0xC0) == 0x80) ++i;
      push();
    }
  }
  push();
  return out;
}

// Back to UTF-8, for showing: a name with a capital.
std::string written(const std::string& s) {
  std::string o;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      o += s[i];
      continue;
    }
    const unsigned u = (i == 0 ? 0x410u : 0x430u) + (c - 0x80u);
    o += static_cast<char>(0xC0 | (u >> 6));
    o += static_cast<char>(0x80 | (u & 0x3F));
  }
  return o;
}

// The same in a word list written in UTF-8.
std::string heard(const char* w) {
  const auto v = spoken(w);
  return v.empty() ? std::string() : v[0];
}

// Transcripts of one exchange: is it one by set phrases (UFR)? Who calls
// whom, and how many signals were passed.
bool readVoice(const std::vector<std::string>& lines, TrafficEntry& e) {
  static const std::map<std::string, char> figure = [] {
    std::map<std::string, char> m;
    const char* names[][6] = {{"нула", "ноль", "нуль", "", "", ""},          {"едно", "един", "една", "один", "одна", "единица"},
                              {"две", "два", "двойка", "", "", ""},          {"три", "тройка", "", "", "", ""},
                              {"четири", "четыре", "", "", "", ""},          {"пет", "пять", "", "", "", ""},
                              {"шест", "шесть", "", "", "", ""},             {"седем", "семь", "", "", "", ""},
                              {"осем", "восемь", "", "", "", ""},            {"девет", "девять", "", "", "", ""}};
    for (int k = 0; k < 10; ++k)
      for (const char* n : names[k])
        if (*n) m[heard(n)] = static_cast<char>('0' + k);
    return m;
  }();
  static const std::string me = heard("я"), signal = heard("сигнал"), stroke = heard("дробь"), bar = heard("черта");
  // What is said around a call, by its beginning; and words no station is
  // called by.
  static const std::vector<std::string> phrases = [] {
    std::vector<std::string> v;
    for (const char* w : {"чуваш", "чувате", "чувам", "приемете", "премете", "приеми", "приемам", "приех", "готов", "предавам", "слышу", "слышите", "слышишь",
                          "примите", "прими", "принял", "передаю", "прием", "связь", "връзка", "сигнал"})
      v.push_back(heard(w));
    return v;
  }();
  static const std::set<std::string> common = [] {
    std::set<std::string> v;
    for (const char* w : {"аз",   "ти",   "той",  "тя",   "ние",  "вие",  "как",   "що",    "това", "този",  "тази", "тук",  "там",  "вас",  "вам",  "ви",
                          "ме",   "мене", "теб",  "добре", "много", "още",  "само",  "няма",  "има",  "съм",   "сме",  "сте",  "беше", "ще",   "да",   "не",
                          "но",   "или",  "ако",  "когато", "така", "тогава", "меня",  "тебя",  "мне",  "что",   "это",  "где",  "когда", "уже",  "был",  "была",
                          "буду", "хочу", "знаю", "думаю", "тоже", "просто", "вот",   "если",  "чтобы", "хорошо", "пока", "здесь", "сам",  "сама", "даже", "ему"})
      v.insert(heard(w));
    return v;
  }();
  auto phrase = [&](const std::string& w) {
    return std::any_of(phrases.begin(), phrases.end(), [&](const std::string& p) { return w.compare(0, p.size(), p) == 0; });
  };
  auto name = [&](const std::string& w) {
    if (allDigits(w)) return w.size() >= 2 && w.size() <= 5;
    return w.size() >= 4 && w.size() <= 14 && static_cast<unsigned char>(w[0]) >= 0x80 && !common.count(w) && !phrase(w);
  };
  struct Said {
    std::string called, caller;
    bool phrase;
    std::size_t line;
  };
  std::vector<Said> said;
  std::vector<std::pair<std::string, std::size_t>> signals;  // its number, the line
  int groups = 0;
  for (std::size_t l = 0; l < lines.size(); ++l) {
    std::vector<std::string> w;
    for (const std::string& x : spoken(lines[l])) {
      auto f = figure.find(x);
      const std::string y = f != figure.end() ? std::string(1, f->second) : x == stroke || x == bar ? std::string("/") : x;
      // Figures said one by one are one number; a stroke parts groups.
      const bool joins = !w.empty() && (y.size() == 1 && (digit(y[0]) || y == "/")) && w.back().size() < 40 &&
                         w.back().find_first_not_of("0123456789/") == std::string::npos;
      if (joins) w.back() += y;
      else w.push_back(y);
    }
    const bool usual = std::any_of(w.begin(), w.end(), phrase);
    for (std::size_t i = 0; i < w.size(); ++i) {
      if (w[i] == me && i > 0 && i + 1 < w.size() && name(w[i - 1]) && name(w[i + 1]) && w[i - 1] != w[i + 1]) said.push_back({w[i - 1], w[i + 1], usual, l});
      if (w[i].compare(0, signal.size(), signal) == 0 && i + 1 < w.size() && digit(w[i + 1][0])) signals.emplace_back(w[i + 1].substr(0, w[i + 1].find('/')), l);
      // Its groups: "12345/12345/123/12".
      if (std::count(w[i].begin(), w[i].end(), '/') >= 2 && digit(w[i][0])) groups += static_cast<int>(std::count(w[i].begin(), w[i].end(), '/')) + 1;
    }
  }
  // "Ya" is also "I" (Russian) and "her" (Bulgarian): a call is one with a
  // usual phrase, or answered by the one called.
  std::vector<Said> calls;
  for (const Said& s : said)
    if (s.phrase || std::any_of(said.begin(), said.end(), [&](const Said& o) { return (o.called == s.caller && oneOff(o.caller, s.called)) || (oneOff(o.called, s.caller) && o.caller == s.called); }))
      calls.push_back(s);
  if (calls.empty()) return false;
  std::vector<std::pair<std::string, int>> stations;  // in the order heard, with how often
  for (const Said& s : calls)
    for (const std::string& n : {s.caller, s.called}) {
      auto it = std::find_if(stations.begin(), stations.end(), [&](const auto& x) { return oneOff(x.first, n) && !allDigits(n); });
      if (it == stations.end()) it = std::find_if(stations.begin(), stations.end(), [&](const auto& x) { return x.first == n; });
      if (it == stations.end()) stations.emplace_back(n, 1);
      else ++it->second;
    }
  // (A name heard two ways: the way it was heard more often, by the calls.)
  auto is = [&](const std::string& a, const std::string& b) { return a == b || (!allDigits(a) && oneOff(a, b)); };
  for (auto& st : stations) {
    std::map<std::string, int> ways;
    for (const Said& s : calls)
      for (const std::string& n : {s.caller, s.called})
        if (is(n, st.first)) ++ways[n];
    for (const auto& [n, k] : ways)
      if (k > ways[st.first] || (k == ways[st.first] && n.size() > st.first.size())) st.first = n;
  }
  // The main station: who has most partners; then who passes the signal;
  // then who called first.
  std::size_t main = 0;
  int best = -1;
  for (std::size_t i = 0; i < stations.size(); ++i) {
    std::set<std::string> partners;
    bool gives = false;
    for (const Said& s : calls) {
      if (is(s.caller, stations[i].first)) {
        partners.insert(stations[static_cast<std::size_t>(std::find_if(stations.begin(), stations.end(), [&](const auto& x) { return is(s.called, x.first); }) - stations.begin())].first);
        // ("Ready to take signal 15" is the other one's.)
        bool ready = false, has = false;
        for (const auto& [n, l] : signals) has = has || l == s.line;
        for (const std::string& x : spoken(lines[s.line])) ready = ready || x.compare(0, 5, heard("готов")) == 0;
        gives = gives || (has && !ready);
      } else if (is(s.called, stations[i].first)) {
        partners.insert(stations[static_cast<std::size_t>(std::find_if(stations.begin(), stations.end(), [&](const auto& x) { return is(s.caller, x.first); }) - stations.begin())].first);
      }
    }
    const int score = 4 * static_cast<int>(partners.size()) + 2 * gives + is(calls.front().caller, stations[i].first);
    if (score > best) best = score, main = i;
  }
  e.mainStation = written(stations[main].first);
  for (std::size_t i = 0; i < stations.size(); ++i)
    if (i != main) e.correspondents.push_back(written(stations[i].first));
  for (const auto& [n, l] : signals)
    if (!n.empty() && std::find(e.messages.begin(), e.messages.end(), n) == e.messages.end()) e.messages.push_back(n);
  e.groups = groups;
  e.count = std::max<int>(static_cast<int>(e.messages.size()), groups ? 1 : 0);
  e.exchange = e.count ? "contact_traffic" : "contact";
  e.traffic = "urf";
  return true;
}

const std::string kModems[] = {"STANAG 4285", "STANAG 4529", "STANAG 4539", "MIL-STD-188-110A", "Serial modem", "Wideband data", "HFDL"};

std::string group(const std::string& modulation) { return modulation.substr(0, modulation.find_first_of("/ (")); }
bool isVoice(const std::string& modulation) { return modulation.size() == 3 && modulation[2] == 'E'; }

// Whether a decoder's text only says what the signal is ("STANAG 4285
// recognised by its 80-symbol ...", "Voice (LSB), dial ..."): nothing received.
bool isRemark(const std::string& decoder, const std::string& text) {
  auto has = [&](const char* s) { return text.find(s) != std::string::npos; };
  if (decoder == "HFDL") return false;
  for (const char* d : {"Voice", "AM", "F1B", "DRM", "DRM-type OFDM", "Radar", "Interference"})
    if (decoder == d) return true;
  if (starts(decoder, "4:3 code")) return true;
  if (starts(decoder, "ALE")) return has("not decoded") || has("data encrypted");
  if (decoder == "TIME") return has("second pulses");
  if (decoder == "FAX" || decoder == "SSTV") return !has("[picture");
  return std::find(std::begin(kModems), std::end(kModems), decoder) != std::end(kModems);
}

// What of a remark belongs in a log: a voice's sideband, a modem's rate.
std::string detailOf(const std::string& decoder, const std::string& text) {
  if (decoder == "Voice") return starts(text, "Voice (LSB") ? "LSB" : starts(text, "Voice (USB") ? "USB" : "";
  if (starts(decoder, "4:3 code")) return "4:3 code";
  // "... found by decoding it: 1200 bps, long interleave (its code words ...",
  // "... its preamble: 300 bps, short interleave, or none (D1 6, ..."
  const std::size_t end = text.find(" interleave");
  const std::size_t bps = end == std::string::npos ? end : text.rfind(" bps, ", end);
  if (bps == std::string::npos || end - bps > 12) return "";
  std::size_t from = bps;
  while (from > 0 && digit(text[from - 1])) --from;
  return from < bps ? text.substr(from, end + 11 - from) : "";
}

struct Heard {
  double utc;
  std::string text, decoder;
};

// What was received, in the order of time: calls and other whole messages on
// lines of their own (the same one again is counted), the pieces of a text one
// after the other.
std::string receivedText(std::vector<Heard> heard) {
  std::stable_sort(heard.begin(), heard.end(), [](const Heard& a, const Heard& b) { return a.utc < b.utc; });
  auto whole = [](const Heard& h) {
    return starts(h.decoder, "ALE") || h.decoder == "DSC" || h.decoder == "HFDL" || h.decoder == "Akula" || h.decoder == "FAX" || h.decoder == "SSTV";
  };
  std::string out, said;
  for (std::size_t i = 0, n = 1; i < heard.size(); i += n) {
    n = 1;
    std::string text = heard[i].text;
    if (whole(heard[i]))
      while (i + n < heard.size() && heard[i + n].text == text) ++n;
    if (n > 1) text += " \xC3\x97" + std::to_string(n);
    // ("[bg, USB] words": said once for all that follow.)
    const std::size_t end = heard[i].decoder == "Transcript" && starts(text, "[") ? text.find("] ") : std::string::npos;
    if (end != std::string::npos) {
      const std::string head = text.substr(0, end + 2);
      if (head == said) text.erase(0, end + 2);
      said = head;
    }
    if (!out.empty()) out += whole(heard[i]) || whole(heard[i - 1]) ? "\n" : " ";
    out += text;
  }
  return out;
}

// The remark's detail that was given most often.
std::string mostOften(const std::map<std::string, int>& details) {
  std::string best;
  int most = 0;
  for (const auto& [d, n] : details)
    if (n > most) most = n, best = d;
  return best;
}

// The dial a voice's text gives ("dial 3682.20 kHz", an AM station's "carrier
// at 3985.23 kHz"), in Hz; 0: none.
double dialOf(const std::string& text) {
  for (const char* before : {"dial ", "carrier at "}) {
    const std::size_t at = text.find(before);
    double khz = 0;
    if (at != std::string::npos && std::sscanf(text.c_str() + at + std::strlen(before), "%lf kHz", &khz) == 1 && khz > 0) return khz * 1000.0;
  }
  return 0;
}

}  // namespace

std::string emissionDesignator(const std::string& d, const std::string& text, double symbolRate) {
  auto rated = [](double baud) {
    char b[48];
    std::snprintf(b, sizeof b, std::fabs(baud - std::round(baud)) < 0.05 ? "F1B/%.0f Bd" : "F1B/%.2f Bd", baud);
    return std::string(b);
  };
  if (d == "CW") return "A1A";
  if (d == "AM" || d == "Voice") {
    // "Voice (LSB), dial 3682.20 kHz, R3E: a reduced carrier on the dial; listen in LSB"
    for (const char* e : {"R3E", "H3E", "J3E", "A3E"})
      if (text.find(e) != std::string::npos) return e;
    return d == "AM" ? "A3E" : "J3E";
  }
  if (d == "F1B") {
    // "F1B 50 Bd, shift 200 Hz: a telegraph, ..."
    double said = 0;
    if (std::sscanf(text.c_str(), "F1B %lf Bd", &said) == 1 && said > 0) return rated(said);
    return symbolRate > 0 ? rated(symbolRate) : "F1B";
  }
  if (d == "Transcript") {
    // "[bg, USB] words"
    const std::string head = text.substr(0, text.find(']'));
    if (head.find("AM") != std::string::npos) return "A3E";
    if (head.find("FM") != std::string::npos) return "F3E";
    return "J3E";
  }
  double baud = 0, shift = 0;
  if (std::sscanf(d.c_str(), "RTTY %lf/%lf", &baud, &shift) == 2) return rated(baud);
  if (d == "SITOR-B" || d == "NAVTEX" || d == "DSC") return rated(100);
  if (starts(d, "4:3 code")) return symbolRate > 0 ? rated(symbolRate) : "F1B";
  if (d == "ALE 2G") return "MIL-STD-188-141 ALE";
  if (starts(d, "ALE")) return "MIL-STD-188-141 ALE (" + d.substr(4) + ")";
  if (d == "Akula") return rated(500);
  if (d == "FAX") return "F3C";
  for (const auto& m : kModems)
    if (d == m) return "J2B (" + d + ")";
  if (d.empty() && symbolRate > 0) {  // measured as FSK, read by no decoder
    if (std::fabs(symbolRate - 266.0) < 4) return "AFSK 266 Bd";
    // The usual rates, as measured to a hundredth or two.
    for (double b : {36.0, 45.45, 50.0, 75.0, 81.0, 96.0, 100.0, 150.0, 200.0, 300.0, 500.0, 600.0})
      if (std::fabs(symbolRate - b) < 0.015 * b) return rated(b);
  }
  return "";
}

std::string callsignCountry(const std::string& call) {
  // The series of Appendix 42 to the ITU Radio Regulations: from, to (the
  // first two characters, or three where a series is shared), country.
  struct Series {
    const char *from, *to, *country;
  };
  static const Series kSeries[] = {
      {"AA", "AL", "US"}, {"AM", "AO", "ES"}, {"AP", "AS", "PK"}, {"AT", "AW", "IN"}, {"AX", "AX", "AU"}, {"AY", "AZ", "AR"},
      {"A4", "A4", "OM"}, {"A6", "A6", "AE"}, {"A7", "A7", "QA"}, {"A9", "A9", "BH"}, {"BA", "BZ", "CN"}, {"CF", "CK", "CA"},
      {"CN", "CN", "MA"}, {"CQ", "CU", "PT"}, {"CY", "CZ", "CA"}, {"C4", "C4", "CY"}, {"DA", "DR", "DE"}, {"DS", "DT", "KR"},
      {"EA", "EH", "ES"}, {"EI", "EJ", "IE"}, {"EK", "EK", "AM"}, {"EM", "EO", "UA"}, {"EP", "EQ", "IR"}, {"ER", "ER", "MD"},
      {"ES", "ES", "EE"}, {"EU", "EW", "BY"}, {"EX", "EX", "KG"}, {"EY", "EY", "TJ"}, {"EZ", "EZ", "TM"}, {"E7", "E7", "BA"},
      {"FA", "FZ", "FR"}, {"GA", "GZ", "GB"}, {"HA", "HA", "HU"}, {"HB", "HB", "CH"}, {"HE", "HE", "CH"}, {"HF", "HF", "PL"},
      {"HG", "HG", "HU"}, {"HL", "HL", "KR"}, {"HM", "HM", "KP"}, {"HN", "HN", "IQ"}, {"HZ", "HZ", "SA"}, {"H2", "H2", "CY"},
      {"IA", "IZ", "IT"}, {"JA", "JS", "JP"}, {"JY", "JY", "JO"}, {"J4", "J4", "GR"}, {"KA", "KZ", "US"}, {"LA", "LN", "NO"},
      {"LO", "LW", "AR"}, {"LX", "LX", "LU"}, {"LY", "LY", "LT"}, {"LZ", "LZ", "BG"}, {"MA", "MZ", "GB"}, {"NA", "NZ", "US"},
      {"OD", "OD", "LB"}, {"OE", "OE", "AT"}, {"OF", "OJ", "FI"}, {"OK", "OL", "CZ"}, {"OM", "OM", "SK"}, {"ON", "OT", "BE"},
      {"OU", "OZ", "DK"}, {"PA", "PI", "NL"}, {"PP", "PY", "BR"}, {"P3", "P3", "CY"}, {"P5", "P9", "KP"}, {"RA", "RZ", "RU"},
      {"R0", "R9", "RU"}, {"SA", "SM", "SE"}, {"SN", "SR", "PL"}, {"SSA", "SSM", "EG"}, {"SSN", "STZ", "SD"}, {"SU", "SU", "EG"},
      {"SV", "SZ", "GR"}, {"S5", "S5", "SI"}, {"TA", "TC", "TR"}, {"TF", "TF", "IS"}, {"TS", "TS", "TN"}, {"UA", "UI", "RU"},
      {"UJ", "UM", "UZ"}, {"UN", "UQ", "KZ"}, {"UR", "UZ", "UA"}, {"VA", "VG", "CA"}, {"VH", "VN", "AU"}, {"VO", "VO", "CA"},
      {"VT", "VW", "IN"}, {"VX", "VY", "CA"}, {"VZ", "VZ", "AU"}, {"WA", "WZ", "US"}, {"XA", "XI", "MX"}, {"XJ", "XO", "CA"},
      {"XP", "XP", "DK"}, {"XS", "XS", "CN"}, {"YI", "YI", "IQ"}, {"YK", "YK", "SY"}, {"YL", "YL", "LV"}, {"YM", "YM", "TR"},
      {"YO", "YR", "RO"}, {"YT", "YU", "RS"}, {"ZA", "ZA", "AL"}, {"ZK", "ZM", "NZ"}, {"ZR", "ZU", "ZA"}, {"ZV", "ZZ", "BR"},
      {"Z3", "Z3", "MK"}, {"2A", "2Z", "GB"}, {"3A", "3A", "MC"}, {"3V", "3V", "TN"}, {"3Z", "3Z", "PL"}, {"4J", "4K", "AZ"},
      {"4L", "4L", "GE"}, {"4O", "4O", "ME"}, {"4X", "4X", "IL"}, {"4Z", "4Z", "IL"}, {"5A", "5A", "LY"}, {"5B", "5B", "CY"},
      {"5C", "5G", "MA"}, {"5P", "5Q", "DK"}, {"6C", "6C", "SY"}, {"7S", "7S", "SE"}, {"7T", "7Y", "DZ"}, {"7Z", "7Z", "SA"},
      {"8S", "8S", "SE"}, {"9A", "9A", "HR"}, {"9H", "9H", "MT"}, {"9K", "9K", "KW"}};
  if (call.size() < 3) return "";
  // (Those with one letter before their figure: G4ABC, R3OM, K1A.)
  static const std::map<char, const char*> kOne = {{'B', "CN"}, {'F', "FR"}, {'G', "GB"}, {'I', "IT"}, {'K', "US"},
                                                   {'M', "GB"}, {'N', "US"}, {'R', "RU"}, {'W', "US"}};
  if (digit(call[1])) {
    auto one = kOne.find(call[0]);
    if (one != kOne.end()) return one->second;
  }
  for (const Series& s : kSeries) {
    const std::string p = call.substr(0, std::string(s.from).size());
    if (p >= s.from && p <= s.to && digit(p.back()) == digit(s.from[p.size() - 1])) return s.country;
  }
  return "";
}

// The stations of 2G ALE calls: "TO 639  CMD ...  TIS 762" is 762 calling 639,
// whose answer is "TO 762  TIS 639"; "TWAS XSS (sounding)" is XSS alone. The
// main station is the one that called first. An address read in part (a call cut
// off: "no conclusion") is the longer one it begins.
static void readAle(const std::vector<std::string>& calls, TrafficEntry& e) {
  struct Station {
    std::string address;
    bool sure;
  };
  std::vector<Station> all;
  std::string caller;
  auto note = [&](const std::string& address, bool sure) {
    for (Station& s : all)
      if (s.address == address) {
        s.sure = s.sure || sure;
        return;
      }
    all.push_back({address, sure});
  };
  for (const std::string& text : calls) {
    std::istringstream in(text);
    std::string w, role, to, from;
    while (in >> w) {
      if (role == "TO" || role == "TIS" || role == "TWAS" || role == "FROM") {
        // ("YW03@@3": filled up to three characters a word.)
        const std::string a = w.substr(0, w.find('@'));
        const bool address = a.size() >= 2 && a.size() <= 15 && std::all_of(a.begin(), a.end(), [](char c) { return digit(c) || (c >= 'A' && c <= 'Z'); });
        if (address) (role == "TO" ? to : from) = a;
      }
      role = w;
    }
    const bool whole = text.find("no conclusion") == std::string::npos;
    if (caller.empty() && !from.empty() && whole) caller = from;
    if (!from.empty()) note(from, whole);
    if (!to.empty()) note(to, whole);
  }
  for (const Station& s : all) {
    bool part = false;
    for (const Station& o : all) part = part || (!s.sure && o.address.size() > s.address.size() && starts(o.address, s.address.c_str()));
    if (part || s.address == caller) continue;
    e.correspondents.push_back(s.address);
  }
  e.mainStation = caller;
}

std::vector<TrafficEntry> trafficLog(const std::vector<StoredEmission>& emissions, const std::vector<StoredDecode>& decodes, double gap) {
  std::map<std::tuple<int64_t, int, uint64_t>, std::vector<const StoredDecode*>> textOf;
  for (const auto& d : decodes) textOf[{d.session, d.rx, d.emissionId}].push_back(&d);
  // Transcripts belong to no emission: each is one here, as long as it may
  // have taken to say, numbered by its time (far beyond the detector's ids).
  std::vector<StoredEmission> voices;
  std::map<uint64_t, const StoredDecode*> transcriptOf;
  for (const auto& d : decodes) {
    if (d.decoder != "Transcript" || d.emissionId) continue;
    StoredEmission v;
    v.session = d.session;
    v.rx = d.rx;
    v.id = static_cast<uint64_t>(std::llround(d.utc * 1000.0));
    v.startUtc = d.utc;
    v.endUtc = d.utc + std::min(25.0, static_cast<double>(d.text.size()) / 25.0);
    v.centreHz = d.freqHz;
    v.meanSnrDb = -100;  // (the voice's own says more)
    v.label = "Transcript";
    if (transcriptOf.emplace(v.id, &d).second) voices.push_back(v);
  }
  std::vector<const StoredEmission*> order;
  for (const auto& v : voices) order.push_back(&v);
  for (const auto& e : emissions) order.push_back(&e);
  std::sort(order.begin(), order.end(), [](const StoredEmission* a, const StoredEmission* b) {
    return a->startUtc != b->startUtc ? a->startUtc < b->startUtc : a->id < b->id;
  });
  struct Open {
    TrafficEntry e;
    std::vector<std::pair<double, std::string>> pieces;
    double lastEnd = 0;
    int overs = 0;
    std::vector<std::string> lines;  // of transcripts, without their "[bg, USB]"
    std::vector<Heard> heard;            // of the pieces, what was received
    std::map<std::string, int> details;  // of the others, and how often
    std::map<std::string, double> spokenAs;  // a voice's designators, and for how long
  };
  std::vector<Open> all;
  std::vector<std::size_t> open;
  for (const StoredEmission* x : order) {
    std::vector<JsonField> f;
    double baud = 0;
    if (!x->features.empty() && parseJsonObject(x->features, f, nullptr) && jsonField(f, "modulation") == "FSK") baud = std::atof(jsonField(f, "symbol_rate").c_str());
    auto found = textOf.find({x->session, x->rx, x->id});
    std::string text, label = x->label;
    double aleDial = 0;
    std::vector<std::pair<double, std::string>> pieces;
    if (label == "Transcript" && transcriptOf.count(x->id)) {
      pieces.emplace_back(x->startUtc, transcriptOf[x->id]->text);
    } else if (found != textOf.end()) {
      auto ds = found->second;
      std::stable_sort(ds.begin(), ds.end(), [](const StoredDecode* a, const StoredDecode* b) { return a->utc < b->utc; });
      if (label.empty()) label = ds.front()->decoder;
      for (const auto* d : ds)
        if (d->decoder == label || d->decoder == "NAVTEX") pieces.emplace_back(d->utc, d->text);
      // (2G ALE's are at the middle of its eight tones.)
      if (label == "ALE 2G" && ds.front()->freqHz > 0) aleDial = 10.0 * std::round((ds.front()->freqHz - 1625.0) / 10.0);
    }
    if (!pieces.empty()) text = pieces.front().second;
    const std::string modulation = emissionDesignator(label, text, baud);
    if (modulation.empty()) continue;
    if (label.empty() && x->endUtc - x->startUtc < 5.0) continue;  // (measured only: a few seconds of it are no entry)
    const double usual = label == "CW" ? 60.0 : label == "Voice" || label == "AM" ? 500.0 : 300.0;
    const bool voice = label == "Voice" || label == "AM" || label == "Transcript";
    // A voice is where its dial is.
    double hz = x->centreHz;
    if (voice && label != "Transcript")
      for (const auto& p : pieces)
        if (const double dial = dialOf(p.second)) hz = dial;
    if (aleDial > 0) hz = aleDial;
    Open* to = nullptr;
    open.erase(std::remove_if(open.begin(), open.end(), [&](std::size_t i) { return x->startUtc - all[i].lastEnd > gap; }), open.end());
    for (std::size_t i : open) {
      Open& o = all[i];
      // (A transcript has the receiver's dial, at the voice's edge.)
      const bool spokenTo = voice && isVoice(group(o.e.modulation));
      const double reach = spokenTo && (label == "Transcript") != (o.e.decoder == "Transcript") ? 3000.0 : usual;
      if (o.e.session == x->session && o.e.rx == x->rx && (spokenTo || group(o.e.modulation) == group(modulation)) && std::fabs(o.e.hz - hz) <= reach &&
          (!to || std::fabs(o.e.hz - hz) < std::fabs(to->e.hz - hz)))
        to = &o;
    }
    if (!to) {
      open.push_back(all.size());
      all.emplace_back();
      to = &all.back();
      TrafficEntry& e = to->e;
      e.session = x->session, e.rx = x->rx, e.emission = x->id;
      e.startUtc = x->startUtc, e.endUtc = x->endUtc;
      e.hz = hz;
      e.snrDb = x->meanSnrDb;
      e.decoder = label;
      e.modulation = modulation;
      to->overs = 1;
      to->lastEnd = x->endUtc;
    } else {
      if (x->startUtc - to->lastEnd >= 10.0) ++to->overs;
      if (x->meanSnrDb > to->e.snrDb) to->e.snrDb = x->meanSnrDb, to->e.hz = hz;
      to->e.startUtc = std::min(to->e.startUtc, x->startUtc);
      to->e.endUtc = std::max(to->e.endUtc, x->endUtc);
      to->lastEnd = std::max(to->lastEnd, x->endUtc);
      if (to->e.modulation == "F1B") to->e.modulation = modulation;
    }
    // (A transcript only says what the receiver was set to.)
    if (voice) to->spokenAs[modulation] += (label == "Transcript" ? 0.01 : 1.0) * std::max(1.0, x->endUtc - x->startUtc);
    ++to->e.emissions;
    to->e.ids.push_back(x->id);
    if (label == "Transcript")
      for (const auto& p : pieces) {
        const std::size_t end = p.second.compare(0, 1, "[") == 0 ? p.second.find("] ") : std::string::npos;
        to->lines.push_back(end == std::string::npos ? p.second : p.second.substr(end + 2));
      }
    to->pieces.insert(to->pieces.end(), pieces.begin(), pieces.end());
    for (const auto& p : pieces) {
      if (!isRemark(label, p.second)) to->heard.push_back({p.first, p.second, label});
      else if (const std::string d = detailOf(label, p.second); !d.empty()) ++to->details[d];
    }
  }
  std::vector<TrafficEntry> out;
  for (Open& o : all) {
    TrafficEntry& e = o.e;
    std::stable_sort(o.pieces.begin(), o.pieces.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& p : o.pieces) e.text += (e.text.empty() ? "" : " ") + p.second;
    e.received = receivedText(o.heard);
    e.detail = mostOften(o.details);
    e.count = o.overs;
    e.understood = true;
    const std::string kind = group(e.modulation);
    if (e.decoder == "CW") {
      readMorse(e.text, e);
    } else if (isVoice(kind)) {
      e.count = 0;
      // (As it was received for longest: a carrier comes and goes with the
      // fading.)
      double longest = 0;
      for (const auto& [m, seconds] : o.spokenAs)
        if (seconds > longest) longest = seconds, e.modulation = m;
      if (readVoice(o.lines, e)) {
        // (Sent in R3E as a rule; the receiver is set to USB for it, and the
        // carrier left of it is not measured.)
        if (e.modulation == "J3E") e.modulation = "R3E";
      } else {
        e.exchange = "contact";
        if (!o.lines.empty()) e.traffic = "clear";
      }
    } else if (starts(e.decoder, "ALE")) {
      e.exchange = "contact";
      e.traffic = "data";
      e.purpose = "link";
      e.count = 0;
      std::vector<std::string> heard;
      for (const auto& p : o.pieces) heard.push_back(p.second);
      readAle(heard, e);
    } else if (e.decoder == "NAVTEX" || e.decoder == "SITOR-B") {
      e.exchange = "messages";
      e.traffic = "clear";
    } else {
      e.exchange = "data";
      e.traffic = "data";
      // (A telegraph that only idled has sent nothing.)
      if (e.decoder == "F1B" && e.text.find("idling") != std::string::npos && e.text.find("sending") == std::string::npos) e.count = 0;
    }
    // Every callsign in the same country's series, or none is named (a
    // callsign of no series, QLPA or one with a Cyrillic letter, is a
    // tactical one: then the others may be too). Four letters alone prove
    // nothing.
    // (An ALE address is whatever its net gave it.)
    const bool ale = starts(e.decoder, "ALE");
    std::set<std::string> countries;
    if (e.traffic != "urf" && !ale && !e.mainStation.empty()) countries.insert(callsignCountry(e.mainStation));
    if (!ale)
      for (const auto& c : e.correspondents) countries.insert(callsignCountry(c));
    const std::size_t stations = e.correspondents.size() + !e.mainStation.empty();
    const bool tactical = stations == 1 && lengthOf(e.mainStation) > 3 && std::none_of(e.mainStation.begin(), e.mainStation.end(), digit);
    if (countries.size() == 1 && !tactical) e.country = *countries.begin();
    out.push_back(std::move(e));
  }
  return out;
}

Received receivedOf(const std::vector<StoredDecode>& decodes) {
  std::vector<Heard> heard;
  std::map<std::string, int> details;
  for (const StoredDecode& d : decodes) {
    if (!isRemark(d.decoder, d.text)) heard.push_back({d.utc, d.text, d.decoder});
    else if (const std::string s = detailOf(d.decoder, d.text); !s.empty()) ++details[s];
  }
  return {receivedText(std::move(heard)), mostOften(details)};
}

std::string trafficEntryJson(const TrafficEntry& e, std::size_t most) {
  JsonWriter w;
  w.beginObject();
  w.key("session").value(static_cast<int64_t>(e.session));
  w.key("rx").value(e.rx);
  w.key("id").value(e.emission);
  w.key("start").value(e.startUtc);
  w.key("end").value(e.endUtc);
  w.key("hz").value(std::round(e.hz));
  w.key("snr").value(e.snrDb > -90 ? std::round(e.snrDb * 10) / 10 : 0.0);
  w.key("decoder").value(e.decoder);
  w.key("modulation").value(e.modulation);
  w.key("exchange").value(e.exchange);
  w.key("traffic").value(e.traffic);
  w.key("count").value(e.count);
  w.key("country").value(e.country);
  w.key("purpose").value(e.purpose);
  w.key("note").value(e.note);
  w.key("main").value(e.mainStation);
  std::string list;
  for (const auto& c : e.correspondents) list += (list.empty() ? "" : ", ") + c;
  w.key("correspondents").value(list);
  list.clear();
  for (const auto& c : e.messages) list += (list.empty() ? "" : ", ") + c;
  w.key("messages").value(list);
  w.key("groups").value(e.groups);
  std::string ids;
  for (std::size_t i = e.ids.size() > most ? e.ids.size() - most : 0; i < e.ids.size(); ++i) ids += (ids.empty() ? "" : ",") + std::to_string(e.ids[i]);
  w.key("ids").raw("[" + ids + "]");
  w.key("understood").value(e.understood);
  // (A net of hours: its end, which is the latest.)
  auto latest = [](const std::string& s) {
    constexpr std::size_t kMost = 6000;
    std::size_t from = s.size() > kMost ? s.size() - kMost : 0;
    while (from > 0 && from < s.size() && (static_cast<unsigned char>(s[from]) & 0xC0) == 0x80) ++from;
    return s.substr(from);
  };
  const std::string text = latest(e.text), received = latest(e.received);
  w.key("text").value(text);
  // (Only where it is not the same; the sign where it is cut is three dots.)
  if (received.size() < e.received.size()) w.key("received").value("\xE2\x80\xA6 " + received);
  else if (received != text) w.key("received").value(received);
  if (!e.detail.empty()) w.key("detail").value(e.detail);
  w.endObject();
  return w.str();
}

}  // namespace hfc
