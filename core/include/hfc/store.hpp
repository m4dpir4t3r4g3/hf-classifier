// The log: every emission and every decode, in an SQLite database
// (third_party/sqlite), so that what was heard can be searched and exported
// later. Times are UTC seconds since 1970 (REAL), frequencies RF Hz.
//
//   sessions   one run of the program on one receiver: source, rate, centre
//   emissions  one row per emission (updated while it lasts), keyed by
//              (session, receiver, emission id)
//              (an emission that turned out to be part of another, a weak
//              modem's piece before the modem was seen whole, has that
//              one's id in merged_into, a column a version 3 log gets when opened)
//   log_edits  the user's values of radio log entries (also without a new
//              schema version: an older program leaves the table alone)
//   decodes    one row per piece of decoded text, tied to its emission
//
// Writes are batched in transactions committed about once a second (and by
// commit()), so a power cut loses at most that much. One thread at a time;
// the application serialises access.
//
// Kept as long as the user wants (trim): by age, and by size, the oldest
// first, a few thousand rows a call so that writing is never held up long.
// SQLite keeps the pages freed for the rows to come: the file stops growing
// rather than shrinking.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "hfc/decoder_host.hpp"
#include "hfc/detector.hpp"

struct sqlite3;
struct sqlite3_stmt;

namespace hfc {

struct StoredEmission {
  int64_t session = 0;
  uint64_t id = 0;
  int rx = 0;  // receiver: 0 primary, 1 secondary
  double startUtc = 0, endUtc = 0;
  double loHz = 0, hiHz = 0, centreHz = 0;
  double peakSnrDb = 0, meanSnrDb = 0, duty = 0, driftHzPerSecond = 0;
  bool ended = false;
  std::string label;  // the decoder that identified it, or ""
  std::string features;  // measured features, JSON (EmissionFeatures::json()), or ""
  uint64_t mergedInto = 0;  // ended as part of this emission (Emission::mergedInto)
};

struct StoredDecode {
  int64_t session = 0;
  uint64_t emissionId = 0;
  int rx = 0;
  double utc = 0;
  std::string decoder;
  double freqHz = 0;
  double quality = 0;
  bool first = false;
  std::string text;
};

// The user's own values of a radio log entry (hfc/traffic_log.hpp), which
// go before the proposed ones. `entry` is the entry as it was then: it
// stays in the log when its emissions have been trimmed away.
struct LogEdit {
  int64_t session = 0;
  int rx = 0;
  uint64_t emission = 0;  // with session and rx: the entry's first emission
  double utc = 0;         // the entry's start
  std::string edit;       // JSON: the fields the user set
  std::string entry;      // JSON
};

struct Query {
  double fromUtc = 0, toUtc = 1e300;
  double minHz = 0, maxHz = 1e300;
  std::string label;   // exact decoder name; "-" = undecoded only; "" = any
  std::string text;    // decodes containing this text, in capitals or not
  // ... or, where the program itself worded it (not what a station sent), one
  // of these, a line each: the English for what is looked for in the window's
  // language.
  std::string also;
  int64_t session = 0; // one session only (0: all)
  int limit = 1000;
  bool decodedOnly = false;  // emissions(): only those with a decode
  // emissions(): only what the radio log is made of (named by a decoder that
  // belongs there, or measured as FSK).
  bool forLog = false;
  // emissions(): also those that ended as part of another emission with
  // nothing decoded (a modem's pieces before it was seen whole).
  bool withMerged = false;
  bool loose = false;  // decodes(): only those of no emission
};

// A row of an export: an emission with its decodes, or a line of a decoder
// that belongs to none (a voice transcript, some FT8). Such a line's emission
// has the id 0, the decoder as its label, and the line's time and frequency.
struct ExportRow {
  StoredEmission emission;
  std::vector<StoredDecode> decodes;
};

class Store {
 public:
  Store() = default;
  ~Store();
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  // Opens (creating if needed) the database at `path`; ":memory:" for a
  // temporary one.
  bool open(const std::string& path, std::string* error);
  void close();
  bool isOpen() const { return db_ != nullptr; }

  // A new session; returns its id.
  int64_t beginSession(double utc, const std::string& source, double sampleRate, double centreHz);
  // The first receiver's sample rate and centre (the latest set).
  void setSessionTuning(double sampleRate, double centreHz);
  void endSession(double utc);
  int64_t session() const { return session_; }

  void putEmission(int rx, const Emission& e, const std::string& label);
  void putDecode(int rx, const DecodeEvent& d);
  void putFeatures(int rx, uint64_t emissionId, const std::string& json);
  // Commits now (else once a second, on the next put). False if something of
  // it could not be written.
  bool commit();
  // Commits what has waited a second: for when no next put may come.
  void commitDue();
  // Why the latest writes did not reach the file ("database or disk is
  // full"); "" again once a later second's writes did.
  const std::string& writeError() const { return error_; }
  // No more than so many pages in the file: a full disk, for the tests.
  void limitPages(int pages);

  // The log's size: the pages in use (the free ones SQLite keeps for reuse
  // left out).
  double usedBytes();
  // Deletes at most `budget` rows: those older than `keepDays` (0: none by
  // age), by the later of their own time and their session's start (a
  // recording played back keeps its own old times); then, while the pages
  // in use exceed `maxBytes` (0: no limit), the oldest: another session's
  // rows first (the oldest session), else the current session's oldest.
  // Sessions left with nothing go too. The current session is never
  // deleted, only its oldest rows. Returns the rows deleted.
  int trim(double nowUtc, double keepDays, double maxBytes, int budget = 5000);

  std::vector<StoredEmission> emissions(const Query& q);
  std::vector<StoredDecode> decodes(const Query& q);
  std::vector<StoredDecode> decodesOf(int64_t session, int rx, uint64_t emissionId);

  // The radio log's entries the user changed (never trimmed). An empty
  // `edit` takes the user's values back.
  bool putLogEdit(const LogEdit& e);
  std::vector<LogEdit> logEdits(double fromUtc, double toUtc);

  // What `q` selects, for an export, the latest first. A log may be large and
  // is written to meanwhile, so it is read a part at a time, of up to q.limit
  // emissions: `place` is "" for the first part, and then says where the next
  // one begins ("" again after the last). Nothing is left out or given twice,
  // also where many emissions begin at the same moment.
  std::vector<ExportRow> exportRows(const Query& q, std::string& place);
  // How many rows that is in all (q.limit does not matter).
  int64_t exportCount(const Query& q);
  // Such rows as CSV (one line each, with the column names first if `head`)
  // and JSON (an array of emissions with their decodes).
  static std::string csvOf(const std::vector<ExportRow>& rows, bool head = true);
  static std::string jsonOf(const std::vector<ExportRow>& rows);

 private:
  struct Place {  // of an emission in the order of an export
    double startUtc = 0;
    int64_t session = 0;
    int rx = 0;
    uint64_t id = 0;
  };
  std::vector<StoredEmission> emissionsAfter(const Query& q, const Place* after);
  bool exec(const char* sql, std::string* error = nullptr);
  sqlite3_stmt* prepare(const char* sql);
  void begin();
  bool write(sqlite3_stmt* s);  // one step of a writing statement; an error is noted

  sqlite3* db_ = nullptr;
  sqlite3_stmt* insEmission_ = nullptr;
  sqlite3_stmt* insDecode_ = nullptr;
  int64_t session_ = 0;
  bool inTransaction_ = false;
  bool batchFailed_ = false;  // since begin()
  std::string error_;
  double txStarted_ = 0;  // steady clock seconds
};

}  // namespace hfc
