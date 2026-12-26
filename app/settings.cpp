#include "settings.hpp"

#include <algorithm>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "auto_recorder.hpp"
#include "hfc/file.hpp"

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#endif

namespace hfc {

namespace {

bool isTrue(const std::string& v) { return v == "true" || v == "1"; }

// A whole number in [lo, hi] into `out`; false (out unchanged) if not.
bool intIn(const std::string& v, long lo, long hi, int& out) {
  char* end = nullptr;
  const long n = std::strtol(v.c_str(), &end, 10);
  if (v.empty() || *end || n < lo || n > hi) return false;
  out = static_cast<int>(n);
  return true;
}

// A host name or address, nothing that could be a URL or an option.
bool validHost(const std::string& h) {
  if (h.empty() || h.size() > 253) return false;
  for (char c : h)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == ':' || c == '[' || c == ']'))
      return false;
  return h[0] != '-';
}

bool validSerial(const std::string& s) {
  if (s.size() > 32) return false;
  for (char c : s)
    if (!std::isalnum(static_cast<unsigned char>(c))) return false;
  return true;
}

std::string joinedDecoders(const std::vector<std::string>& v) {
  std::string s;
  for (const auto& d : v) s += (s.empty() ? "" : ",") + d;
  return s;
}

}  // namespace

bool Settings::operator==(const Settings& o) const {
  return language == o.language && theme == o.theme && waterfallColors == o.waterfallColors && sameSource(o) && httpPort == o.httpPort && openWindow == o.openWindow &&
         ft8 == o.ft8 && maxSessions == o.maxSessions && measureUnknown == o.measureUnknown &&
         giveUpSeconds == o.giveUpSeconds && minSnrDb == o.minSnrDb && disabledDecoders == o.disabledDecoders &&
         transcribeLanguage == o.transcribeLanguage && transcribeThreads == o.transcribeThreads &&
         transcribeFilter == o.transcribeFilter && transcribeClean == o.transcribeClean && autoRecord == o.autoRecord &&
         autoUnknown == o.autoUnknown && autoMatch == o.autoMatch && autoEverything == o.autoEverything &&
         autoRanges == o.autoRanges && autoMinSnrDb == o.autoMinSnrDb && autoMinSeconds == o.autoMinSeconds &&
         autoMinBandwidthHz == o.autoMinBandwidthHz && autoMaxBandwidthHz == o.autoMaxBandwidthHz &&
         autoMaxSeconds == o.autoMaxSeconds && autoWholeBand == o.autoWholeBand && autoPerHour == o.autoPerHour &&
         autoMaxMegabytes == o.autoMaxMegabytes && autoDeleteOldest == o.autoDeleteOldest &&
         autoAgainMinutes == o.autoAgainMinutes && logKeepDays == o.logKeepDays && logMaxMegabytes == o.logMaxMegabytes;
}

bool Settings::onlyLooksDiffer(const Settings& o) const {
  Settings t = *this;
  t.theme = o.theme;
  t.waterfallColors = o.waterfallColors;
  return *this != o && t == o;
}

bool Settings::sameSource(const Settings& o) const {
  return sdrHost == o.sdrHost && sdrPort == o.sdrPort && tuner == o.tuner && dualSerial == o.dualSerial &&
         startHeadless == o.startHeadless && headlessPath == o.headlessPath;
}

std::string dataDirectory() {
  static const std::string dir = [] {
#ifdef _WIN32
    PWSTR p = nullptr;
    std::string base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p))) base = narrow(p);
    CoTaskMemFree(p);
    if (base.empty()) return std::string();
    const std::string d = base + "\\HF Classifier";
#else
    std::string base;
    if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) {
      base = x;
    } else if (const char* h = std::getenv("HOME"); h && *h) {
      base = std::string(h) + "/.local";
      makeDirectory(base);
      base += "/share";
    } else {
      return std::string();
    }
    makeDirectory(base);
    const std::string d = base + "/hf_classifier";
#endif
    return makeDirectory(d) ? d : std::string();
  }();
  return dir;
}

std::string dataFile(const std::string& name) {
  const std::string d = dataDirectory();
  if (d.empty()) return name;
#ifdef _WIN32
  return d + "\\" + name;
#else
  return d + "/" + name;
#endif
}

bool loadSettings(const std::string& path, Settings& s, std::string* error) {
  std::FILE* f = openFile(path, "rb");
  if (!f) return true;  // none yet: the defaults
  std::string text;
  char buf[4096];
  std::size_t n;
  while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0 && text.size() < (1 << 20)) text.append(buf, n);
  std::fclose(f);
  std::vector<JsonField> fields;
  if (!parseJsonObject(text, fields, error)) return false;
  Settings t = s;
  std::string code;
  if (!applySettingsFields(fields, t, &code)) {
    if (error) *error = "invalid value in " + path + " (" + code + ")";
    return false;
  }
  s = t;
  return true;
}

bool saveSettings(const std::string& path, const Settings& s, std::string* error) {
  JsonWriter w;
  w.beginObject();
  w.key("language").value(s.language);
  w.key("theme").value(s.theme);
  w.key("waterfall_colors").value(s.waterfallColors);
  w.key("sdr_host").value(s.sdrHost);
  w.key("sdr_port").value(s.sdrPort);
  w.key("tuner").value(s.tuner);
  w.key("dual_serial").value(s.dualSerial);
  w.key("start_headless").value(s.startHeadless);
  w.key("headless_path").value(s.headlessPath);
  w.key("http_port").value(s.httpPort);
  w.key("open_window").value(s.openWindow);
  w.key("ft8").value(s.ft8);
  w.key("max_sessions").value(s.maxSessions);
  w.key("measure_unknown").value(s.measureUnknown);
  w.key("give_up_seconds").value(s.giveUpSeconds);
  w.key("min_snr_db").value(s.minSnrDb);
  w.key("disabled_decoders").value(joinedDecoders(s.disabledDecoders));
  w.key("transcribe_language").value(s.transcribeLanguage);
  w.key("transcribe_threads").value(s.transcribeThreads);
  w.key("transcribe_filter").value(s.transcribeFilter);
  w.key("transcribe_clean").value(s.transcribeClean);
  w.key("auto_record").value(s.autoRecord);
  w.key("auto_unknown").value(s.autoUnknown);
  w.key("auto_match").value(s.autoMatch);
  w.key("auto_everything").value(s.autoEverything);
  w.key("auto_ranges").value(s.autoRanges);
  w.key("auto_min_snr_db").value(s.autoMinSnrDb);
  w.key("auto_min_seconds").value(s.autoMinSeconds);
  w.key("auto_min_bw_hz").value(s.autoMinBandwidthHz);
  w.key("auto_max_bw_hz").value(s.autoMaxBandwidthHz);
  w.key("auto_max_seconds").value(s.autoMaxSeconds);
  w.key("auto_whole_band").value(s.autoWholeBand);
  w.key("auto_per_hour").value(s.autoPerHour);
  w.key("auto_max_mb").value(s.autoMaxMegabytes);
  w.key("auto_delete_oldest").value(s.autoDeleteOldest);
  w.key("auto_again_minutes").value(s.autoAgainMinutes);
  w.key("log_keep_days").value(s.logKeepDays);
  w.key("log_max_mb").value(s.logMaxMegabytes);
  w.endObject();
  // Written whole to a new file, then put in place: a crash never leaves
  // half a settings file.
  const std::string tmp = path + ".new";
  std::FILE* f = openFile(tmp, "wb");
  if (!f) {
    if (error) *error = "cannot write " + tmp;
    return false;
  }
  const std::string text = w.str() + "\n";
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  if (std::fclose(f) != 0 || !ok) {
    if (error) *error = "cannot write " + tmp;
    return false;
  }
#ifdef _WIN32
  const bool moved = MoveFileExW(widen(tmp).c_str(), widen(path).c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
  const bool moved = std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
  if (!moved && error) *error = "cannot replace " + path;
  return moved;
}

std::string settingsJson(const Settings& s) {
  auto b = [](bool v) { return v ? "true" : "false"; };
  return std::string("{\"language\":") + jsonQuote(s.language) + ",\"theme\":" + jsonQuote(s.theme) +
         ",\"waterfall_colors\":" + jsonQuote(s.waterfallColors) + ",\"sdr_host\":" + jsonQuote(s.sdrHost) +
         ",\"sdr_port\":" + std::to_string(s.sdrPort) + ",\"tuner\":" + jsonQuote(s.tuner) +
         ",\"dual_serial\":" + jsonQuote(s.dualSerial) + ",\"start_headless\":" + b(s.startHeadless) +
         ",\"headless_path\":" + jsonQuote(s.headlessPath) + ",\"http_port\":" + std::to_string(s.httpPort) +
         ",\"open_window\":" + b(s.openWindow) + ",\"ft8\":" + b(s.ft8) +
         ",\"max_sessions\":" + std::to_string(s.maxSessions) + ",\"measure_unknown\":" + b(s.measureUnknown) +
         ",\"give_up_seconds\":" + std::to_string(s.giveUpSeconds) + ",\"min_snr_db\":" + std::to_string(s.minSnrDb) +
         ",\"disabled_decoders\":" + jsonQuote(joinedDecoders(s.disabledDecoders)) +
         ",\"transcribe_language\":" + jsonQuote(s.transcribeLanguage) +
         ",\"transcribe_threads\":" + std::to_string(s.transcribeThreads) + ",\"transcribe_filter\":" + b(s.transcribeFilter) +
         ",\"transcribe_clean\":" + b(s.transcribeClean) + ",\"auto_record\":" + b(s.autoRecord) +
         ",\"auto_unknown\":" + b(s.autoUnknown) + ",\"auto_match\":" + jsonQuote(s.autoMatch) +
         ",\"auto_everything\":" + b(s.autoEverything) + ",\"auto_ranges\":" + jsonQuote(s.autoRanges) +
         ",\"auto_min_snr_db\":" + std::to_string(s.autoMinSnrDb) + ",\"auto_min_seconds\":" + std::to_string(s.autoMinSeconds) +
         ",\"auto_min_bw_hz\":" + std::to_string(s.autoMinBandwidthHz) + ",\"auto_max_bw_hz\":" + std::to_string(s.autoMaxBandwidthHz) +
         ",\"auto_max_seconds\":" + std::to_string(s.autoMaxSeconds) + ",\"auto_whole_band\":" + b(s.autoWholeBand) +
         ",\"auto_per_hour\":" + std::to_string(s.autoPerHour) + ",\"auto_max_mb\":" + std::to_string(s.autoMaxMegabytes) +
         ",\"auto_delete_oldest\":" + b(s.autoDeleteOldest) + ",\"auto_again_minutes\":" + std::to_string(s.autoAgainMinutes) +
         ",\"log_keep_days\":" + std::to_string(s.logKeepDays) + ",\"log_max_mb\":" + std::to_string(s.logMaxMegabytes) + "}";
}

bool applySettingsFields(const std::vector<JsonField>& fields, Settings& s, std::string* errorCode) {
  Settings t = s;
  auto fail = [&](const char* code) {
    if (errorCode) *errorCode = code;
    return false;
  };
  for (const auto& f : fields) {
    const std::string& v = f.value;
    if (f.key == "language") {
      if (v != "" && v != "bg" && v != "en") return fail("bad_language");
      t.language = v;
    } else if (f.key == "theme" || f.key == "waterfall_colors") {
      // (A name of lower-case letters: which there are is the window's business.)
      if (v.size() > 24 || std::any_of(v.begin(), v.end(), [](char c) { return c < 'a' || c > 'z'; })) return fail("bad_theme");
      (f.key == "theme" ? t.theme : t.waterfallColors) = v;
    } else if (f.key == "sdr_host") {
      if (!validHost(v)) return fail("bad_host");
      t.sdrHost = v;
    } else if (f.key == "sdr_port") {
      const int p = std::atoi(v.c_str());
      if (p < 1 || p > 65535) return fail("bad_port");
      t.sdrPort = p;
    } else if (f.key == "tuner") {
      if (v != "1" && v != "2" && v != "both") return fail("bad_tuner");
      t.tuner = v;
    } else if (f.key == "dual_serial") {
      if (!validSerial(v)) return fail("bad_serial");
      t.dualSerial = v;
    } else if (f.key == "start_headless") {
      t.startHeadless = isTrue(v);
    } else if (f.key == "headless_path") {
      if (v.size() > 1024) return fail("bad_path");
      t.headlessPath = v;
    } else if (f.key == "http_port") {
      const int p = std::atoi(v.c_str());
      if (p < 0 || p > 65535) return fail("bad_port");
      t.httpPort = p;
    } else if (f.key == "open_window") {
      t.openWindow = isTrue(v);
    } else if (f.key == "ft8") {
      t.ft8 = isTrue(v);
    } else if (f.key == "max_sessions") {
      const int m = std::atoi(v.c_str());
      if (m < 1 || m > 500) return fail("bad_sessions");
      t.maxSessions = m;
    } else if (f.key == "measure_unknown") {
      t.measureUnknown = isTrue(v);
    } else if (f.key == "give_up_seconds") {
      const int g = std::atoi(v.c_str());
      if (g < 0 || g > 86400) return fail("bad_give_up");
      t.giveUpSeconds = g;
    } else if (f.key == "min_snr_db") {
      const int m = std::atoi(v.c_str());
      if (m < -20 || m > 60) return fail("bad_snr");
      t.minSnrDb = m;
    } else if (f.key == "disabled_decoders") {
      // Comma-separated families; unknown names are kept (a newer version's).
      t.disabledDecoders.clear();
      std::string cur;
      for (char c : v + ",") {
        if (c == ',') {
          while (!cur.empty() && cur.back() == ' ') cur.pop_back();
          while (!cur.empty() && cur.front() == ' ') cur.erase(0, 1);
          if (!cur.empty() && cur.size() <= 32 &&
              std::find(t.disabledDecoders.begin(), t.disabledDecoders.end(), cur) == t.disabledDecoders.end())
            t.disabledDecoders.push_back(cur);
          cur.clear();
        } else {
          cur += c;
        }
      }
      if (t.disabledDecoders.size() > 64) return fail("bad_decoders");
    } else if (f.key == "transcribe_language") {
      // "auto" or a code of 2 or 3 lower-case letters (whisper's own, e.g. "haw").
      bool ok = v == "auto" || (v.size() >= 2 && v.size() <= 3);
      for (char c : v) ok = ok && (v == "auto" || (c >= 'a' && c <= 'z'));
      if (!ok) return fail("bad_transcribe_language");
      t.transcribeLanguage = v;
    } else if (f.key == "transcribe_threads") {
      const int n = std::atoi(v.c_str());
      if (n < 0 || n > 64) return fail("bad_threads");
      t.transcribeThreads = n;
    } else if (f.key == "transcribe_filter") {
      t.transcribeFilter = isTrue(v);
    } else if (f.key == "transcribe_clean") {
      t.transcribeClean = isTrue(v);
    } else if (f.key == "auto_record") {
      t.autoRecord = isTrue(v);
    } else if (f.key == "auto_unknown") {
      t.autoUnknown = isTrue(v);
    } else if (f.key == "auto_match") {
      if (!parseAutoRecordWords(v, nullptr)) return fail("bad_auto_match");
      t.autoMatch = v;
    } else if (f.key == "auto_everything") {
      t.autoEverything = isTrue(v);
    } else if (f.key == "auto_ranges") {
      if (!parseAutoRecordRanges(v, nullptr)) return fail("bad_auto_ranges");
      t.autoRanges = v;
    } else if (f.key == "auto_min_snr_db") {
      if (!intIn(v, -20, 60, t.autoMinSnrDb)) return fail("bad_auto_number");
    } else if (f.key == "auto_min_seconds") {
      if (!intIn(v, 0, 3600, t.autoMinSeconds)) return fail("bad_auto_number");
    } else if (f.key == "auto_min_bw_hz") {
      if (!intIn(v, 0, 1000000, t.autoMinBandwidthHz)) return fail("bad_auto_number");
    } else if (f.key == "auto_max_bw_hz") {
      if (!intIn(v, 0, 1000000, t.autoMaxBandwidthHz)) return fail("bad_auto_number");
    } else if (f.key == "auto_max_seconds") {
      if (!intIn(v, 10, 3600, t.autoMaxSeconds)) return fail("bad_auto_number");
    } else if (f.key == "auto_whole_band") {
      t.autoWholeBand = isTrue(v);
    } else if (f.key == "auto_per_hour") {
      if (!intIn(v, 0, 1000, t.autoPerHour)) return fail("bad_auto_number");
    } else if (f.key == "auto_max_mb") {
      if (!intIn(v, 0, 10000000, t.autoMaxMegabytes)) return fail("bad_auto_number");
    } else if (f.key == "auto_delete_oldest") {
      t.autoDeleteOldest = isTrue(v);
    } else if (f.key == "auto_again_minutes") {
      if (!intIn(v, 0, 1440, t.autoAgainMinutes)) return fail("bad_auto_number");
    } else if (f.key == "log_keep_days") {
      if (!intIn(v, 0, 36500, t.logKeepDays)) return fail("bad_log_number");
    } else if (f.key == "log_max_mb") {
      // (0, or 50 MB at least: less would leave hardly an hour of a busy band.)
      if (!intIn(v, 0, 10000000, t.logMaxMegabytes) || (t.logMaxMegabytes > 0 && t.logMaxMegabytes < 50)) return fail("bad_log_number");
    }
    // Other keys (the command's own, or from a newer version) are ignored.
  }
  s = t;
  return true;
}

}  // namespace hfc
