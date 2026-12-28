#include "hfc/store.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <map>

#include "hfc/json.hpp"
#include "hfc/sigmf.hpp"
#include "sqlite3.h"

namespace hfc {

namespace {

double steadySeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Schema version 2: emissions and decodes are keyed by receiver too (each
// receiver numbers its emissions on its own). Version 1 tables, if any, are
// kept as emissions_v1 / decodes_v1. Version 3: emissions have their
// measured features (JSON, EmissionFeatures::json()). Since then, without a
// new version (a program of version 3 still opens the log, and reads and
// writes it as before): the emission they ended as part of (merged_into,
// Emission::mergedInto), added when missing.
constexpr int kSchemaVersion = 3;
const char* kAddMergedInto = "ALTER TABLE emissions ADD COLUMN merged_into INTEGER NOT NULL DEFAULT 0;";
const char* kMigrateFrom2 = "ALTER TABLE emissions ADD COLUMN features TEXT NOT NULL DEFAULT '';";
const char* kMigrateFrom1 = R"SQL(
ALTER TABLE emissions RENAME TO emissions_v1;
ALTER TABLE decodes RENAME TO decodes_v1;
DROP INDEX IF EXISTS emissions_time;
DROP INDEX IF EXISTS emissions_freq;
DROP INDEX IF EXISTS decodes_emission;
DROP INDEX IF EXISTS decodes_time;
)SQL";
const char* kSchema = R"SQL(
PRAGMA journal_mode=WAL;
PRAGMA synchronous=NORMAL;
CREATE TABLE IF NOT EXISTS sessions (
  id INTEGER PRIMARY KEY,
  start_utc REAL NOT NULL,
  end_utc REAL,
  source TEXT,
  sample_rate REAL,
  centre_hz REAL
);
CREATE TABLE IF NOT EXISTS emissions (
  session_id INTEGER NOT NULL,
  emission_id INTEGER NOT NULL,
  rx INTEGER NOT NULL DEFAULT 0,
  start_utc REAL, end_utc REAL,
  lo_hz REAL, hi_hz REAL, centre_hz REAL,
  peak_snr_db REAL, mean_snr_db REAL, duty REAL, drift_hz_s REAL,
  ended INTEGER NOT NULL DEFAULT 0,
  label TEXT NOT NULL DEFAULT '',
  features TEXT NOT NULL DEFAULT '',
  merged_into INTEGER NOT NULL DEFAULT 0,
  PRIMARY KEY (session_id, rx, emission_id)
);
CREATE INDEX IF NOT EXISTS emissions_time ON emissions(start_utc);
CREATE INDEX IF NOT EXISTS emissions_freq ON emissions(centre_hz);
CREATE TABLE IF NOT EXISTS decodes (
  id INTEGER PRIMARY KEY,
  session_id INTEGER NOT NULL,
  emission_id INTEGER NOT NULL,
  rx INTEGER NOT NULL DEFAULT 0,
  utc REAL, decoder TEXT, freq_hz REAL, quality REAL, first INTEGER, text TEXT
);
CREATE INDEX IF NOT EXISTS decodes_emission ON decodes(session_id, rx, emission_id);
CREATE INDEX IF NOT EXISTS decodes_time ON decodes(utc);
CREATE TABLE IF NOT EXISTS log_edits (
  session_id INTEGER NOT NULL,
  rx INTEGER NOT NULL DEFAULT 0,
  emission_id INTEGER NOT NULL,
  utc REAL, edit TEXT NOT NULL, entry TEXT NOT NULL,
  PRIMARY KEY (session_id, rx, emission_id)
);
)SQL";

std::string col(sqlite3_stmt* s, int i) {
  const unsigned char* t = sqlite3_column_text(s, i);
  return t ? reinterpret_cast<const char*>(t) : "";
}

std::string csvField(const std::string& s) {
  if (s.find_first_of(",\"\n\r") == std::string::npos) return s;
  std::string o = "\"";
  for (char c : s) {
    if (c == '"') o += '"';
    o += c;
  }
  return o + "\"";
}

// The "summary" of a features JSON object, for the CSV export.
std::string featuresSummary(const std::string& json) {
  std::vector<JsonField> f;
  if (json.empty() || !parseJsonObject(json, f, nullptr)) return "";
  return jsonField(f, "summary");
}

// Small letters for the capitals of the Latin, Greek and Cyrillic alphabets:
// a text is found however it is typed.
std::string inSmallLetters(std::string s) {
  for (std::size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c >= 'A' && c <= 'Z') s[i] = static_cast<char>(c + 32);
    if ((c & 0xE0) != 0xC0 || i + 1 == s.size()) continue;
    unsigned u = (c & 0x1Fu) << 6 | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
    if ((u >= 0xC0 && u <= 0xDE && u != 0xD7) || (u >= 0x391 && u <= 0x3A9) || (u >= 0x410 && u <= 0x42F)) u += 32;
    else if (u >= 0x400 && u <= 0x40F) u += 80;
    s[i] = static_cast<char>(0xC0 | u >> 6);
    s[++i] = static_cast<char>(0x80 | (u & 0x3F));
  }
  return s;
}
void smallLetters(sqlite3_context* out, int, sqlite3_value** in) {
  const unsigned char* t = sqlite3_value_text(in[0]);
  const std::string s = inSmallLetters(t ? reinterpret_cast<const char*>(t) : "");
  sqlite3_result_text(out, s.c_str(), static_cast<int>(s.size()), SQLITE_TRANSIENT);
}

// Whether the first text holds one of the second's lines, in small letters all.
void holdsLine(sqlite3_context* out, int, sqlite3_value** in) {
  const unsigned char *t = sqlite3_value_text(in[0]), *l = sqlite3_value_text(in[1]);
  const std::string text = inSmallLetters(t ? reinterpret_cast<const char*>(t) : ""), lines = l ? reinterpret_cast<const char*>(l) : "";
  bool found = false;
  for (std::size_t at = 0; at < lines.size() && !found;) {
    const std::size_t end = std::min(lines.find('\n', at), lines.size());
    found = end > at && text.find(lines.substr(at, end - at)) != std::string::npos;
    at = end + 1;
  }
  sqlite3_result_int(out, found ? 1 : 0);
}
// The condition for Query::text and also, on the decodes table `d` ("d." or "").
std::string textFound(const Query& q, const std::string& d) {
  const std::string found = "instr(small_letters(" + d + "text), ?6) > 0";
  if (q.also.empty()) return found;
  return "(" + found + " OR (" + d + "decoder NOT IN ('CW','NAVTEX','SITOR-B','FT8','FT4','WSPR','Transcript') AND " + d + "decoder NOT LIKE 'RTTY%' AND " +
         d + "decoder NOT LIKE '%PSK%' AND holds_line(" + d + "text, ?20)))";
}

// What a query selects of the emissions and of the decodes; its values go in
// by number (bindSelection: up to ?8 and ?20), ?7 and ?9 to ?19 left to the
// statement.
std::string selectedEmissions(const Query& q) {
  const std::string decoded = "EXISTS (SELECT 1 FROM decodes d WHERE d.session_id = e.session_id AND d.rx = e.rx AND d.emission_id = e.emission_id";
  // (Those of a wide band are looked up by time: by frequency, as SQLite would
  // choose, takes thirty times as long, and the receivers wait to write.)
  const std::string hz = q.maxHz - q.minHz > 1e6 ? "+centre_hz" : "centre_hz";
  std::string sql = " FROM emissions e WHERE end_utc >= ?1 AND start_utc <= ?2 AND " + hz + " >= ?3 AND " + hz + " <= ?4";
  if (q.label == "-") sql += " AND label = ''";
  else if (!q.label.empty()) sql += " AND label = ?5";
  if (!q.text.empty()) sql += " AND " + decoded + " AND " + textFound(q, "d.") + ")";
  if (q.session) sql += " AND session_id = ?8";
  if (q.forLog)
    sql += " AND label NOT IN ('Interference','FT8','FT4','WSPR','TIME','Radar') AND (label <> '' OR features LIKE '%\"modulation\":\"FSK\"%')";
  if (!q.withMerged) sql += " AND (merged_into = 0 OR " + decoded + "))";
  if (q.decodedOnly) sql += " AND " + decoded + ")";
  return sql;
}
std::string selectedDecodes(const Query& q) {
  std::string sql = " FROM decodes WHERE utc >= ?1 AND utc <= ?2 AND freq_hz >= ?3 AND freq_hz <= ?4";
  if (!q.label.empty() && q.label != "-") sql += " AND decoder = ?5";
  if (!q.text.empty()) sql += " AND " + textFound(q, "");
  if (q.session) sql += " AND session_id = ?8";
  if (q.loose) sql += " AND emission_id = 0";
  return sql;
}
void bindSelection(sqlite3_stmt* s, const Query& q) {
  sqlite3_bind_double(s, 1, q.fromUtc);
  sqlite3_bind_double(s, 2, q.toUtc);
  sqlite3_bind_double(s, 3, q.minHz);
  sqlite3_bind_double(s, 4, q.maxHz);
  if (!q.label.empty() && q.label != "-") sqlite3_bind_text(s, 5, q.label.c_str(), -1, SQLITE_TRANSIENT);
  if (!q.text.empty()) sqlite3_bind_text(s, 6, inSmallLetters(q.text).c_str(), -1, SQLITE_TRANSIENT);
  if (!q.text.empty() && !q.also.empty()) sqlite3_bind_text(s, 20, inSmallLetters(q.also).c_str(), -1, SQLITE_TRANSIENT);
  if (q.session) sqlite3_bind_int64(s, 8, q.session);
}

std::string fmt(const char* f, double v) {
  char b[64];
  std::snprintf(b, sizeof(b), f, v);
  return b;
}

}  // namespace

Store::~Store() { close(); }

bool Store::exec(const char* sql, std::string* error) {
  char* msg = nullptr;
  if (sqlite3_exec(db_, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
    if (error) *error = msg ? msg : "SQLite error";
    sqlite3_free(msg);
    return false;
  }
  return true;
}

sqlite3_stmt* Store::prepare(const char* sql) {
  sqlite3_stmt* s = nullptr;
  if (sqlite3_prepare_v2(db_, sql, -1, &s, nullptr) != SQLITE_OK) return nullptr;
  return s;
}

bool Store::open(const std::string& path, std::string* error) {
  close();
  if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
    if (error) *error = db_ ? sqlite3_errmsg(db_) : "cannot open the database";
    close();
    return false;
  }
  sqlite3_busy_timeout(db_, 2000);
  sqlite3_create_function(db_, "small_letters", 1, SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr, smallLetters, nullptr, nullptr);
  sqlite3_create_function(db_, "holds_line", 2, SQLITE_UTF8 | SQLITE_DETERMINISTIC, nullptr, holdsLine, nullptr, nullptr);
  int version = 0;
  bool haveEmissions = false;
  {
    sqlite3_stmt* q = prepare("PRAGMA user_version");
    if (q && sqlite3_step(q) == SQLITE_ROW) version = sqlite3_column_int(q, 0);
    sqlite3_finalize(q);
    q = prepare("SELECT 1 FROM sqlite_master WHERE type='table' AND name='emissions'");
    haveEmissions = q && sqlite3_step(q) == SQLITE_ROW;
    sqlite3_finalize(q);
  }
  if (version > kSchemaVersion) {
    if (error) *error = "the database was made by a newer version of this program";
    close();
    return false;
  }
  if (version < 2 && haveEmissions && !exec(kMigrateFrom1, error)) {
    close();
    return false;
  }
  if (version == 2 && haveEmissions && !exec(kMigrateFrom2, error)) {
    close();
    return false;
  }
  if (!exec(kSchema, error) || !exec(("PRAGMA user_version=" + std::to_string(kSchemaVersion)).c_str(), error)) {
    close();
    return false;
  }
  {
    bool merged = false;
    sqlite3_stmt* q = prepare("SELECT 1 FROM pragma_table_info('emissions') WHERE name='merged_into'");
    merged = q && sqlite3_step(q) == SQLITE_ROW;
    sqlite3_finalize(q);
    if (!merged && !exec(kAddMergedInto, error)) {
      close();
      return false;
    }
  }
  insEmission_ = prepare(
      "INSERT INTO emissions (session_id, emission_id, rx, start_utc, end_utc, lo_hz, hi_hz, centre_hz, "
      "peak_snr_db, mean_snr_db, duty, drift_hz_s, ended, label, merged_into) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
      "ON CONFLICT(session_id, rx, emission_id) DO UPDATE SET end_utc=excluded.end_utc, lo_hz=excluded.lo_hz, "
      "hi_hz=excluded.hi_hz, centre_hz=excluded.centre_hz, peak_snr_db=excluded.peak_snr_db, "
      "mean_snr_db=excluded.mean_snr_db, duty=excluded.duty, drift_hz_s=excluded.drift_hz_s, "
      "ended=excluded.ended, merged_into=excluded.merged_into, label=CASE WHEN excluded.label<>'' THEN excluded.label ELSE label END");
  insDecode_ = prepare(
      "INSERT INTO decodes (session_id, emission_id, rx, utc, decoder, freq_hz, quality, first, text) "
      "VALUES (?,?,?,?,?,?,?,?,?)");
  if (!insEmission_ || !insDecode_) {
    if (error) *error = sqlite3_errmsg(db_);
    close();
    return false;
  }
  return true;
}

void Store::close() {
  if (!db_) return;
  commit();
  sqlite3_finalize(insEmission_);
  sqlite3_finalize(insDecode_);
  insEmission_ = insDecode_ = nullptr;
  sqlite3_close(db_);
  db_ = nullptr;
  session_ = 0;
}

void Store::begin() {
  if (inTransaction_) {
    if (steadySeconds() - txStarted_ >= 1.0) commit();
    else return;
  }
  if (inTransaction_) return;  // (it could not be committed: tried again in a second)
  std::string why;
  batchFailed_ = !exec("BEGIN", &why);
  if (batchFailed_) error_ = why;
  inTransaction_ = true;
  txStarted_ = steadySeconds();
}

bool Store::commit() {
  if (!db_ || !inTransaction_) return true;
  // SQLite ends a transaction itself when the disk is full: what it held is
  // lost, and the error noted.
  std::string why;
  if (!sqlite3_get_autocommit(db_) && !exec("COMMIT", &why)) {
    batchFailed_ = true;
    error_ = why;
  }
  inTransaction_ = !sqlite3_get_autocommit(db_);
  if (inTransaction_) txStarted_ = steadySeconds();
  if (!batchFailed_) error_.clear();
  return !batchFailed_;
}

void Store::commitDue() {
  if (inTransaction_ && steadySeconds() - txStarted_ >= 1.0) commit();
}

bool Store::write(sqlite3_stmt* s) {
  const int rc = s ? sqlite3_step(s) : SQLITE_ERROR;
  if (rc == SQLITE_DONE || rc == SQLITE_ROW) return true;
  batchFailed_ = true;
  error_ = sqlite3_errmsg(db_);
  if (s) sqlite3_reset(s);
  return false;
}

void Store::limitPages(int pages) { exec(("PRAGMA max_page_count=" + std::to_string(pages)).c_str()); }

double Store::usedBytes() {
  if (!db_) return 0;
  auto one = [this](const char* sql) {
    sqlite3_stmt* q = prepare(sql);
    double v = 0;
    if (q && sqlite3_step(q) == SQLITE_ROW) v = sqlite3_column_double(q, 0);
    sqlite3_finalize(q);
    return v;
  };
  return (one("PRAGMA page_count") - one("PRAGMA freelist_count")) * one("PRAGMA page_size");
}

int Store::trim(double nowUtc, double keepDays, double maxBytes, int budget) {
  if (!db_ || budget <= 0 || (keepDays <= 0 && maxBytes <= 0)) return 0;
  commit();
  const std::string error = error_;
  begin();
  int deleted = 0;
  // One statement's rows deleted, with up to three numbers bound (an
  // integer where the bound value is whole).
  auto run = [this, &deleted](const char* sql, std::initializer_list<double> args) {
    sqlite3_stmt* q = prepare(sql);
    if (!q) return 0;
    int i = 1;
    for (double a : args) {
      if (a == std::floor(a) && std::fabs(a) < 9e15) sqlite3_bind_int64(q, i++, static_cast<sqlite3_int64>(a));
      else sqlite3_bind_double(q, i++, a);
    }
    const bool ok = write(q);
    sqlite3_finalize(q);
    if (!ok) return 0;
    const int n = sqlite3_changes(db_);
    deleted += n;
    return n;
  };
  const auto left = [&] { return static_cast<double>(std::max(0, budget - deleted)); };
  if (keepDays > 0) {
    const double cutoff = nowUtc - keepDays * 86400.0;
    run("DELETE FROM decodes WHERE id IN (SELECT d.id FROM decodes d JOIN sessions s ON s.id = d.session_id "
        "WHERE d.utc < ? AND s.start_utc < ? LIMIT ?)",
        {cutoff, cutoff, left()});
    if (left() > 0)
      run("DELETE FROM emissions WHERE rowid IN (SELECT e.rowid FROM emissions e JOIN sessions s ON s.id = e.session_id "
          "WHERE e.start_utc < ? AND s.start_utc < ? LIMIT ?)",
          {cutoff, cutoff, left()});
  }
  if (maxBytes > 0 && left() > 0 && usedBytes() > maxBytes) {
    // The oldest other session with rows, else the current one's oldest.
    sqlite3_int64 oldest = 0;
    {
      sqlite3_stmt* q = prepare(
          "SELECT id FROM sessions WHERE id <> ? AND (EXISTS (SELECT 1 FROM emissions WHERE session_id = sessions.id) "
          "OR EXISTS (SELECT 1 FROM decodes WHERE session_id = sessions.id)) ORDER BY start_utc LIMIT 1");
      sqlite3_bind_int64(q, 1, session_);
      if (q && sqlite3_step(q) == SQLITE_ROW) oldest = sqlite3_column_int64(q, 0);
      sqlite3_finalize(q);
    }
    if (oldest) {
      const double id = static_cast<double>(oldest);
      run("DELETE FROM decodes WHERE id IN (SELECT id FROM decodes WHERE session_id = ? LIMIT ?)", {id, left()});
      if (left() > 0)
        run("DELETE FROM emissions WHERE rowid IN (SELECT rowid FROM emissions WHERE session_id = ? LIMIT ?)", {id, left()});
    } else if (session_) {
      // The time of the current session's oldest emissions that fit the
      // budget: they, and the decodes up to then, go.
      double upTo = -1;
      sqlite3_stmt* q = prepare("SELECT start_utc FROM emissions WHERE session_id = ? ORDER BY start_utc LIMIT 1 OFFSET ?");
      sqlite3_bind_int64(q, 1, session_);
      sqlite3_bind_int64(q, 2, static_cast<sqlite3_int64>(std::max(1.0, left() / 2) - 1));
      if (q && sqlite3_step(q) == SQLITE_ROW) upTo = sqlite3_column_double(q, 0);
      sqlite3_finalize(q);
      if (upTo >= 0) {
        const double id = static_cast<double>(session_);
        run("DELETE FROM decodes WHERE id IN (SELECT id FROM decodes WHERE session_id = ? AND utc <= ? LIMIT ?)", {id, upTo, left()});
        if (left() > 0)
          run("DELETE FROM emissions WHERE rowid IN (SELECT rowid FROM emissions WHERE session_id = ? AND start_utc <= ? LIMIT ?)",
              {id, upTo, left()});
      } else {
        // Few emissions, so what is large is their text: the oldest tenth of
        // it a call; when none is left, of the emissions.
        const double id = static_cast<double>(session_);
        if (!run("DELETE FROM decodes WHERE id IN (SELECT id FROM decodes WHERE session_id = ?1 ORDER BY utc, id "
                 "LIMIT MIN(?2, (SELECT (COUNT(*) + 9) / 10 FROM decodes WHERE session_id = ?1)))", {id, left()}))
          run("DELETE FROM emissions WHERE rowid IN (SELECT rowid FROM emissions WHERE session_id = ?1 ORDER BY start_utc "
              "LIMIT MIN(?2, (SELECT (COUNT(*) + 9) / 10 FROM emissions WHERE session_id = ?1)))", {id, left()});
      }
    }
  }
  // Sessions left with nothing (not the current one).
  {
    sqlite3_stmt* q = prepare(
        "DELETE FROM sessions WHERE id <> ? AND NOT EXISTS (SELECT 1 FROM emissions WHERE session_id = sessions.id) "
        "AND NOT EXISTS (SELECT 1 FROM decodes WHERE session_id = sessions.id)");
    sqlite3_bind_int64(q, 1, session_);
    write(q);
    sqlite3_finalize(q);
  }
  commit();
  if (error_.empty()) error_ = error;  // (that this went well says nothing of what is to be added)
  return deleted;
}

int64_t Store::beginSession(double utc, const std::string& source, double sampleRate, double centreHz) {
  if (!db_) return 0;
  begin();
  sqlite3_stmt* s = prepare("INSERT INTO sessions (start_utc, source, sample_rate, centre_hz) VALUES (?,?,?,?)");
  sqlite3_bind_double(s, 1, utc);
  sqlite3_bind_text(s, 2, source.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(s, 3, sampleRate);
  sqlite3_bind_double(s, 4, centreHz);
  write(s);
  sqlite3_finalize(s);
  session_ = sqlite3_last_insert_rowid(db_);
  commit();
  return session_;
}

void Store::setSessionTuning(double sampleRate, double centreHz) {
  if (!db_ || !session_) return;
  begin();
  sqlite3_stmt* s = prepare("UPDATE sessions SET sample_rate=?, centre_hz=? WHERE id=?");
  sqlite3_bind_double(s, 1, sampleRate);
  sqlite3_bind_double(s, 2, centreHz);
  sqlite3_bind_int64(s, 3, session_);
  write(s);
  sqlite3_finalize(s);
}

void Store::endSession(double utc) {
  if (!db_ || !session_) return;
  begin();
  sqlite3_stmt* s = prepare("UPDATE sessions SET end_utc=? WHERE id=?");
  sqlite3_bind_double(s, 1, utc);
  sqlite3_bind_int64(s, 2, session_);
  write(s);
  sqlite3_finalize(s);
  commit();
}

void Store::putEmission(int rx, const Emission& e, const std::string& label) {
  if (!db_ || !session_) return;
  begin();
  sqlite3_stmt* s = insEmission_;
  sqlite3_reset(s);
  sqlite3_bind_int64(s, 1, session_);
  sqlite3_bind_int64(s, 2, static_cast<sqlite3_int64>(e.id));
  sqlite3_bind_int(s, 3, rx);
  sqlite3_bind_double(s, 4, e.startUtc);
  sqlite3_bind_double(s, 5, e.endUtc);
  sqlite3_bind_double(s, 6, e.loHz);
  sqlite3_bind_double(s, 7, e.hiHz);
  sqlite3_bind_double(s, 8, e.centreHz);
  sqlite3_bind_double(s, 9, e.peakSnrDb);
  sqlite3_bind_double(s, 10, e.meanSnrDb);
  sqlite3_bind_double(s, 11, e.duty);
  sqlite3_bind_double(s, 12, e.driftHzPerSecond);
  sqlite3_bind_int(s, 13, e.ended ? 1 : 0);
  sqlite3_bind_text(s, 14, label.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(s, 15, static_cast<sqlite3_int64>(e.mergedInto));
  write(s);
}

void Store::putFeatures(int rx, uint64_t emissionId, const std::string& json) {
  if (!db_ || !session_) return;
  begin();
  sqlite3_stmt* u = prepare("UPDATE emissions SET features=? WHERE session_id=? AND rx=? AND emission_id=?");
  sqlite3_bind_text(u, 1, json.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_int64(u, 2, session_);
  sqlite3_bind_int(u, 3, rx);
  sqlite3_bind_int64(u, 4, static_cast<sqlite3_int64>(emissionId));
  write(u);
  sqlite3_finalize(u);
}

void Store::putDecode(int rx, const DecodeEvent& d) {
  if (!db_ || !session_) return;
  begin();
  sqlite3_stmt* s = insDecode_;
  sqlite3_reset(s);
  sqlite3_bind_int64(s, 1, session_);
  sqlite3_bind_int64(s, 2, static_cast<sqlite3_int64>(d.emissionId));
  sqlite3_bind_int(s, 3, rx);
  sqlite3_bind_double(s, 4, d.utc);
  sqlite3_bind_text(s, 5, d.decoder.c_str(), -1, SQLITE_TRANSIENT);
  sqlite3_bind_double(s, 6, d.freqHz);
  sqlite3_bind_double(s, 7, d.quality);
  sqlite3_bind_int(s, 8, d.first ? 1 : 0);
  sqlite3_bind_text(s, 9, d.text.c_str(), -1, SQLITE_TRANSIENT);
  write(s);
  // A decode's label also goes to its emission (FT8 decodes can arrive
  // after the emission's last update).
  if (d.first && d.emissionId) {
    sqlite3_stmt* u =
        prepare("UPDATE emissions SET label=? WHERE session_id=? AND rx=? AND emission_id=? AND label=''");
    sqlite3_bind_text(u, 1, d.decoder.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(u, 2, session_);
    sqlite3_bind_int(u, 3, rx);
    sqlite3_bind_int64(u, 4, static_cast<sqlite3_int64>(d.emissionId));
    write(u);
    sqlite3_finalize(u);
  }
}

std::vector<StoredEmission> Store::emissions(const Query& q) { return emissionsAfter(q, nullptr); }

std::vector<StoredEmission> Store::emissionsAfter(const Query& q, const Place* after) {
  std::vector<StoredEmission> out;
  if (!db_) return out;
  commit();
  // (Emissions found in one frame begin at the same moment: their numbers
  // settle the order.)
  const std::string sql =
      "SELECT session_id, emission_id, rx, start_utc, end_utc, lo_hz, hi_hz, centre_hz, peak_snr_db, mean_snr_db, "
      "duty, drift_hz_s, ended, label, features, merged_into" + selectedEmissions(q) +
      (after ? " AND start_utc <= ?9 AND (start_utc, session_id, rx, emission_id) < (?9, ?10, ?11, ?12)" : "") +
      " ORDER BY start_utc DESC, session_id DESC, rx DESC, emission_id DESC LIMIT ?7";
  sqlite3_stmt* s = prepare(sql.c_str());
  if (!s) return out;
  bindSelection(s, q);
  sqlite3_bind_int(s, 7, q.limit);
  if (after) {
    sqlite3_bind_double(s, 9, after->startUtc);
    sqlite3_bind_int64(s, 10, after->session);
    sqlite3_bind_int(s, 11, after->rx);
    sqlite3_bind_int64(s, 12, static_cast<sqlite3_int64>(after->id));
  }
  while (sqlite3_step(s) == SQLITE_ROW) {
    StoredEmission e;
    e.session = sqlite3_column_int64(s, 0);
    e.id = static_cast<uint64_t>(sqlite3_column_int64(s, 1));
    e.rx = sqlite3_column_int(s, 2);
    e.startUtc = sqlite3_column_double(s, 3);
    e.endUtc = sqlite3_column_double(s, 4);
    e.loHz = sqlite3_column_double(s, 5);
    e.hiHz = sqlite3_column_double(s, 6);
    e.centreHz = sqlite3_column_double(s, 7);
    e.peakSnrDb = sqlite3_column_double(s, 8);
    e.meanSnrDb = sqlite3_column_double(s, 9);
    e.duty = sqlite3_column_double(s, 10);
    e.driftHzPerSecond = sqlite3_column_double(s, 11);
    e.ended = sqlite3_column_int(s, 12) != 0;
    e.label = col(s, 13);
    e.features = col(s, 14);
    e.mergedInto = static_cast<uint64_t>(sqlite3_column_int64(s, 15));
    out.push_back(std::move(e));
  }
  sqlite3_finalize(s);
  return out;
}

static StoredDecode readDecode(sqlite3_stmt* s) {
  StoredDecode d;
  d.session = sqlite3_column_int64(s, 0);
  d.emissionId = static_cast<uint64_t>(sqlite3_column_int64(s, 1));
  d.rx = sqlite3_column_int(s, 2);
  d.utc = sqlite3_column_double(s, 3);
  d.decoder = col(s, 4);
  d.freqHz = sqlite3_column_double(s, 5);
  d.quality = sqlite3_column_double(s, 6);
  d.first = sqlite3_column_int(s, 7) != 0;
  d.text = col(s, 8);
  return d;
}

std::vector<StoredDecode> Store::decodes(const Query& q) {
  std::vector<StoredDecode> out;
  if (!db_) return out;
  commit();
  const std::string sql = "SELECT session_id, emission_id, rx, utc, decoder, freq_hz, quality, first, text" + selectedDecodes(q) +
                          " ORDER BY utc DESC, id DESC LIMIT ?7";
  sqlite3_stmt* s = prepare(sql.c_str());
  if (!s) return out;
  bindSelection(s, q);
  sqlite3_bind_int(s, 7, q.limit);
  while (sqlite3_step(s) == SQLITE_ROW) out.push_back(readDecode(s));
  sqlite3_finalize(s);
  return out;
}

std::vector<StoredDecode> Store::decodesOf(int64_t session, int rx, uint64_t emissionId) {
  std::vector<StoredDecode> out;
  if (!db_) return out;
  commit();
  sqlite3_stmt* s = prepare(
      "SELECT session_id, emission_id, rx, utc, decoder, freq_hz, quality, first, text FROM decodes WHERE "
      "session_id = ? AND rx = ? AND emission_id = ? ORDER BY utc, id");
  sqlite3_bind_int64(s, 1, session);
  sqlite3_bind_int(s, 2, rx);
  sqlite3_bind_int64(s, 3, static_cast<sqlite3_int64>(emissionId));
  while (sqlite3_step(s) == SQLITE_ROW) out.push_back(readDecode(s));
  sqlite3_finalize(s);
  return out;
}

bool Store::putLogEdit(const LogEdit& e) {
  if (!db_) return false;
  sqlite3_stmt* s = prepare(e.edit.empty() ? "DELETE FROM log_edits WHERE session_id = ?1 AND rx = ?2 AND emission_id = ?3"
                                           : "INSERT OR REPLACE INTO log_edits (session_id, rx, emission_id, utc, edit, entry) "
                                             "VALUES (?1,?2,?3,?4,?5,?6)");
  if (!s) return false;
  sqlite3_bind_int64(s, 1, e.session);
  sqlite3_bind_int(s, 2, e.rx);
  sqlite3_bind_int64(s, 3, static_cast<sqlite3_int64>(e.emission));
  if (!e.edit.empty()) {
    sqlite3_bind_double(s, 4, e.utc);
    sqlite3_bind_text(s, 5, e.edit.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 6, e.entry.c_str(), -1, SQLITE_TRANSIENT);
  }
  const bool ok = write(s);
  sqlite3_finalize(s);
  return commit() && ok;
}

std::vector<LogEdit> Store::logEdits(double from, double to) {
  std::vector<LogEdit> out;
  if (!db_) return out;
  commit();
  sqlite3_stmt* s = prepare("SELECT session_id, rx, emission_id, utc, edit, entry FROM log_edits WHERE utc >= ? AND utc <= ? ORDER BY utc");
  if (!s) return out;
  sqlite3_bind_double(s, 1, from);
  sqlite3_bind_double(s, 2, to);
  while (sqlite3_step(s) == SQLITE_ROW)
    out.push_back({sqlite3_column_int64(s, 0), sqlite3_column_int(s, 1), static_cast<uint64_t>(sqlite3_column_int64(s, 2)),
                   sqlite3_column_double(s, 3), col(s, 4), col(s, 5)});
  sqlite3_finalize(s);
  return out;
}

std::vector<ExportRow> Store::exportRows(const Query& q, std::string& place) {
  std::vector<ExportRow> out;
  Place after;
  const bool later = !place.empty();
  long long session = 0;
  unsigned long long id = 0;
  if (!db_ || (later && std::sscanf(place.c_str(), "%lf:%lld:%d:%llu", &after.startUtc, &session, &after.rx, &id) != 4)) {
    place.clear();
    return out;
  }
  after.session = session;
  after.id = id;
  place.clear();
  std::vector<StoredEmission> es = emissionsAfter(q, later ? &after : nullptr);
  const bool more = !es.empty() && static_cast<int>(es.size()) >= q.limit;
  if (more) {
    const StoredEmission& e = es.back();
    char b[96];
    std::snprintf(b, sizeof b, "%.17g:%lld:%d:%llu", e.startUtc, static_cast<long long>(e.session), e.rx, static_cast<unsigned long long>(e.id));
    place = b;
  }
  // The lines of no emission, from where this part begins to where the next
  // one does.
  std::vector<StoredDecode> lines;
  if (q.label != "-") {
    Query l = q;
    l.loose = true;
    l.limit = std::numeric_limits<int>::max();
    if (later) l.toUtc = std::min(l.toUtc, after.startUtc);
    if (more) l.fromUtc = std::max(l.fromUtc, es.back().startUtc);
    lines = decodes(l);
    if (later) lines.erase(std::remove_if(lines.begin(), lines.end(), [&](const StoredDecode& d) { return d.utc >= after.startUtc; }), lines.end());
  }
  out.reserve(es.size() + lines.size());
  sqlite3_stmt* s = prepare(
      "SELECT session_id, emission_id, rx, utc, decoder, freq_hz, quality, first, text FROM decodes WHERE "
      "session_id = ? AND rx = ? AND emission_id = ? ORDER BY utc, id");
  for (std::size_t i = 0, j = 0; i < es.size() || j < lines.size();) {
    ExportRow r;
    if (j < lines.size() && (i == es.size() || lines[j].utc > es[i].startUtc)) {
      StoredDecode& d = lines[j++];
      r.emission.session = d.session;
      r.emission.rx = d.rx;
      r.emission.startUtc = r.emission.endUtc = d.utc;
      r.emission.loHz = r.emission.hiHz = r.emission.centreHz = d.freqHz;
      r.emission.ended = true;
      r.emission.label = d.decoder;
      r.decodes.push_back(std::move(d));
    } else {
      r.emission = std::move(es[i++]);
      sqlite3_bind_int64(s, 1, r.emission.session);
      sqlite3_bind_int(s, 2, r.emission.rx);
      sqlite3_bind_int64(s, 3, static_cast<sqlite3_int64>(r.emission.id));
      while (sqlite3_step(s) == SQLITE_ROW) r.decodes.push_back(readDecode(s));
      sqlite3_reset(s);
    }
    out.push_back(std::move(r));
  }
  sqlite3_finalize(s);
  return out;
}

int64_t Store::exportCount(const Query& q) {
  if (!db_) return 0;
  commit();
  Query l = q;
  l.loose = true;
  int64_t n = 0;
  for (const std::string& from : {selectedEmissions(q), q.label == "-" ? std::string() : selectedDecodes(l)}) {
    if (from.empty()) continue;
    sqlite3_stmt* s = prepare(("SELECT COUNT(*)" + from).c_str());
    if (!s) continue;
    bindSelection(s, q);
    if (sqlite3_step(s) == SQLITE_ROW) n += sqlite3_column_int64(s, 0);
    sqlite3_finalize(s);
  }
  return n;
}

std::string Store::csvOf(const std::vector<ExportRow>& rows, bool head) {
  std::string out;
  if (head)
    out = "session,emission,rx,start_utc,end_utc,duration_s,centre_khz,bandwidth_hz,peak_snr_db,mean_snr_db,duty,"
          "drift_hz_s,label,features,text\n";
  for (const ExportRow& r : rows) {
    const StoredEmission& e = r.emission;
    std::string text;
    for (const auto& d : r.decodes) {
      if (!text.empty()) text += " | ";
      text += d.text;
    }
    out += std::to_string(e.session) + "," + std::to_string(e.id) + "," + std::to_string(e.rx) + "," + isoUtc(e.startUtc) + "," + isoUtc(e.endUtc) + ",";
    // (Of a line that belongs to no emission nothing was measured.)
    if (e.id)
      out += fmt("%.1f", e.endUtc - e.startUtc) + "," + fmt("%.3f", e.centreHz / 1000.0) + "," + fmt("%.0f", e.hiHz - e.loHz) + "," + fmt("%.1f", e.peakSnrDb) +
             "," + fmt("%.1f", e.meanSnrDb) + "," + fmt("%.2f", e.duty) + "," + fmt("%.3f", e.driftHzPerSecond) + ",";
    else
      out += "," + fmt("%.3f", e.centreHz / 1000.0) + ",,,,,,";
    out += csvField(e.label) + "," + csvField(featuresSummary(e.features)) + "," + csvField(text) + "\n";
  }
  return out;
}

std::string Store::jsonOf(const std::vector<ExportRow>& rows) {
  JsonWriter w;
  w.beginArray();
  for (const ExportRow& r : rows) {
    const StoredEmission& e = r.emission;
    w.beginObject();
    w.key("session").value(static_cast<int64_t>(e.session));
    w.key("emission").value(e.id);
    w.key("rx").value(e.rx);
    w.key("start_utc").value(isoUtc(e.startUtc));
    w.key("end_utc").value(isoUtc(e.endUtc));
    if (e.id) {
      w.key("lo_hz").value(e.loHz);
      w.key("hi_hz").value(e.hiHz);
    }
    w.key("centre_hz").value(e.centreHz);
    if (e.id) {
      w.key("peak_snr_db").value(e.peakSnrDb);
      w.key("mean_snr_db").value(e.meanSnrDb);
      w.key("duty").value(e.duty);
      w.key("drift_hz_s").value(e.driftHzPerSecond);
    }
    w.key("label").value(e.label);
    if (!e.features.empty()) w.key("features").raw(e.features);
    w.key("decodes").beginArray();
    for (const auto& d : r.decodes) {
      w.beginObject();
      w.key("utc").value(isoUtc(d.utc));
      w.key("decoder").value(d.decoder);
      w.key("freq_hz").value(d.freqHz);
      w.key("quality").value(d.quality);
      w.key("text").value(d.text);
      w.endObject();
    }
    w.endArray();
    w.endObject();
  }
  w.endArray();
  return w.str();
}

}  // namespace hfc
