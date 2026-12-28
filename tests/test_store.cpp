// Tests of the SQLite log.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "hfc/store.hpp"
#include "sqlite3.h"
#include "test_framework.hpp"

using namespace hfc;

namespace {

Emission emission(uint64_t id, double start, double centre, double bw) {
  Emission e;
  e.id = id;
  e.startUtc = start;
  e.endUtc = start + 5;
  e.centreHz = centre;
  e.loHz = centre - bw / 2;
  e.hiHz = centre + bw / 2;
  e.peakSnrDb = 20;
  e.meanSnrDb = 15;
  e.duty = 1;
  e.confirmed = true;
  return e;
}

}  // namespace

TEST(store_keeps_emissions_and_decodes) {
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  const int64_t session = s.beginSession(1000, "test", 250000, 7e6);
  CHECK(session > 0);
  Emission a = emission(1, 1000, 7010000, 300), b = emission(2, 1001, 7020000, 50);
  s.putEmission(0, a, "");
  s.putEmission(0, b, "");
  DecodeEvent d;
  d.emissionId = 1;
  d.utc = 1003;
  d.decoder = "NAVTEX";
  d.text = "ZCZC OA23";
  d.freqHz = 7010000;
  d.quality = 1;
  d.first = true;
  s.putDecode(0, d);
  d.first = false;
  d.text = "GALE WARNING, \"SEVERE\"";
  s.putDecode(0, d);
  // An update without a label keeps the label the decode gave.
  a.endUtc = 1010;
  a.ended = true;
  s.putEmission(0, a, "");

  Query q;
  auto all = s.emissions(q);
  CHECK(all.size() == 2);
  if (all.size() == 2) {
    CHECK(all[0].id == 2 && all[0].label.empty());  // newest first
    CHECK(all[1].id == 1 && all[1].label == "NAVTEX" && all[1].ended && all[1].endUtc == 1010);
  }
  q.label = "NAVTEX";
  CHECK(s.emissions(q).size() == 1);
  q.label = "-";
  CHECK(s.emissions(q).size() == 1 && s.emissions(q)[0].id == 2);
  q.label.clear();
  q.text = "GALE";
  CHECK(s.emissions(q).size() == 1);
  CHECK(s.decodes(q).size() == 1);
  q.text.clear();
  q.minHz = 7015000;
  CHECK(s.emissions(q).size() == 1);
  q.minHz = 0;
  CHECK(s.decodesOf(session, 0, 1).size() == 2);

  std::string place;
  const std::string csv = Store::csvOf(s.exportRows(q, place));
  CHECK(place.empty() && s.exportCount(q) == 2);
  CHECK(csv.find("NAVTEX,,\"ZCZC OA23 | GALE WARNING, \"\"SEVERE\"\"\"") != std::string::npos);
  CHECK(csv.find("7010.000,300,") != std::string::npos);
  const std::string json = Store::jsonOf(s.exportRows(q, place));
  CHECK(json.find("\"label\": \"NAVTEX\"") != std::string::npos || json.find("\"label\":\"NAVTEX\"") != std::string::npos);
  CHECK(json.find("\\\"SEVERE\\\"") != std::string::npos);
  s.endSession(1020);
}

TEST(store_exports_all_of_it_in_parts) {
  // Emissions found in one frame begin at the same moment, two receivers
  // number theirs alike, and some lines belong to no emission.
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  for (int session = 0; session < 2; ++session) {
    s.beginSession(1000 + 500 * session, "t", 0, 0);
    for (int i = 0; i < 40; ++i) {
      Emission e;
      e.id = static_cast<uint64_t>(i / 2 + 1);
      e.startUtc = 1000 + 500 * session + (i / 8) * 10;  // eight at a time
      e.endUtc = e.startUtc + 5;
      e.loHz = 7e6 + i * 1000;
      e.hiHz = e.loHz + 500;
      s.putEmission(i % 2, e, i % 5 ? "" : "CW");
    }
    for (int i = 0; i < 6; ++i) {  // at the same moments too, between them, before and after all
      DecodeEvent d;
      d.utc = 990 + 500 * session + i * 13.5;
      d.decoder = i % 2 ? "Transcript" : "FT8";
      d.freqHz = 7.01e6;
      d.text = "line " + std::to_string(i);
      s.putDecode(0, d);
    }
  }
  auto keyOf = [](const ExportRow& r) {
    return std::to_string(r.emission.session) + ":" + std::to_string(r.emission.rx) + ":" + std::to_string(r.emission.id) + (r.emission.id ? "" : r.decodes[0].text);
  };
  Query q;
  q.limit = 1000;
  std::string place;
  const auto whole = s.exportRows(q, place);
  CHECK(whole.size() == 92 && place.empty() && s.exportCount(q) == 92);
  bool ordered = true;
  for (std::size_t i = 1; i < whole.size(); ++i) ordered = ordered && whole[i].emission.startUtc <= whole[i - 1].emission.startUtc;
  CHECK(ordered);
  for (int part : {1, 3, 7, 8, 80, 81}) {
    q.limit = part;
    std::vector<std::string> a, b;
    int parts = 0;
    place.clear();
    do {
      const auto rows = s.exportRows(q, place);
      for (const auto& r : rows) a.push_back(keyOf(r));
      ++parts;
    } while (!place.empty() && parts < 1000);
    for (const auto& r : whole) b.push_back(keyOf(r));
    std::sort(a.begin(), a.end());
    std::sort(b.begin(), b.end());
    CHECK(a == b && parts == 80 / part + 1);  // every row once
  }
  // With filters, and from some time on.
  q.limit = 5;
  q.label = "Transcript";
  place.clear();
  CHECK(s.exportRows(q, place).size() == 6 && place.empty() && s.exportCount(q) == 6);
  q.label = "-";
  CHECK(s.exportCount(q) == 64);
  q.label.clear();
  q.fromUtc = 1400;
  CHECK(s.exportCount(q) == 46);
  // A line of no emission has nothing measured.
  q.fromUtc = 0;
  q.text = "LINE 3";
  place.clear();
  const auto line = s.exportRows(q, place);
  CHECK(line.size() == 2 && s.exportCount(q) == 2);
  const std::string csv = Store::csvOf(line, false);
  CHECK(csv.find(",,7010.000,,,,,,Transcript,,line 3\n") != std::string::npos && csv.find("session") == std::string::npos);
  CHECK(Store::jsonOf(line).find("mean_snr_db") == std::string::npos);
  place = "nonsense";
  CHECK(s.exportRows(q, place).empty() && place.empty());
}

TEST(store_finds_text_in_capitals_or_not) {
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  s.beginSession(1000, "t", 0, 0);
  DecodeEvent d;
  d.utc = 1010;
  d.decoder = "Transcript";
  d.freqHz = 7e6;
  d.text = "[ru, LSB] \xD0\x9F\xD1\x80\xD0\xB8\xD1\x91\xD0\xBC, \xCE\x91\xCE\xB8\xCE\xB7 QSL \xD0\xA4";  // "Приём, Αθη QSL Ф"
  s.putDecode(0, d);
  Query q;
  for (const char* t : {"qsl", "QSL", "\xD0\xBF\xD0\xA0\xD0\x98\xD0\x81\xD0\xBC", "\xCE\xB1\xCE\x98\xCE\x97", "\xD1\x84", "[RU, lsb]"}) {  // "пРИЁм", "αΘΗ", "ф"
    q.text = t;
    CHECK(s.decodes(q).size() == 1);
  }
  q.text = "qsk";
  CHECK(s.decodes(q).empty());
}

TEST(store_finds_the_programs_sentences_by_other_words) {
  // (The window looks for Bulgarian words in what the log has in English.)
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  s.beginSession(1000, "t", 0, 0);
  DecodeEvent d;
  d.utc = 1010;
  d.freqHz = 7e6;
  for (const char* decoder : {"DSC", "CW", "PSK31", "RTTY 50/450", "Transcript"}) {
    d.decoder = decoder;
    d.text = "distress alert from 230145000: Man overboard";
    s.putDecode(0, d);
  }
  Query q;
  q.text = "\xD0\xB1\xD0\xBE\xD1\x80\xD0\xB4\xD0\xB0";  // "борда"
  CHECK(s.decodes(q).empty());
  q.also = "no information\nman overboard";
  const auto found = s.decodes(q);
  CHECK(found.size() == 1 && found[0].decoder == "DSC");  // not what stations sent
  q.also = "no information\n\n";
  CHECK(s.decodes(q).empty());
  q.text = "overboard";
  CHECK(s.decodes(q).size() == 5);
}

TEST(store_finds_the_emissions_with_text) {
  // (What a browser that connects again gets: every decoded emission's row.)
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  s.beginSession(1000, "test", 250000, 7e6);
  for (int i = 1; i <= 5; ++i) s.putEmission(0, emission(static_cast<uint64_t>(i), 1000 + i, 7010000 + 100 * i, 50), "");
  DecodeEvent d;
  d.emissionId = 2;
  d.utc = 1003;
  d.decoder = "CW";
  d.text = "CQ DE LZ1ABC";
  d.freqHz = 7010200;
  s.putDecode(0, d);
  d.emissionId = 4;
  s.putDecode(0, d);
  Query q;
  q.decodedOnly = true;
  const auto es = s.emissions(q);
  CHECK(es.size() == 2);
  for (const auto& e : es) CHECK(e.id == 2 || e.id == 4);
  CHECK(s.emissions(Query()).size() == 5);
}

TEST(store_keeps_each_receivers_emissions_apart) {
  // Both receivers number their emissions from 1.
  Store s;
  CHECK(s.open(":memory:", nullptr));
  s.beginSession(1000, "dual", 2000000, 7e6);
  s.setSessionTuning(2000000, 7.1e6);
  Emission a = emission(1, 1000, 7010000, 300), b = emission(1, 1001, 8010000, 50);
  s.putEmission(0, a, "NAVTEX");
  s.putEmission(1, b, "CW");
  DecodeEvent d;
  d.emissionId = 1;
  d.decoder = "CW";
  d.text = "CQ DE DL1ABC";
  d.first = true;
  s.putDecode(1, d);
  const auto all = s.emissions(Query());
  CHECK(all.size() == 2);
  for (const auto& e : all) {
    if (e.rx == 0) CHECK(e.centreHz == 7010000 && e.label == "NAVTEX");
    if (e.rx == 1) CHECK(e.centreHz == 8010000 && e.label == "CW");
  }
  CHECK(s.decodesOf(s.session(), 0, 1).empty());
  CHECK(s.decodesOf(s.session(), 1, 1).size() == 1);
}

TEST(store_filters_by_session) {
  Store s;
  CHECK(s.open(":memory:", nullptr));
  const int64_t first = s.beginSession(1000, "run 1", 0, 0);
  s.putEmission(0, emission(1, 1000, 7010000, 300), "");
  const int64_t second = s.beginSession(2000, "run 2", 0, 0);
  s.putEmission(0, emission(1, 2000, 7020000, 300), "");
  Query q;
  CHECK(s.emissions(q).size() == 2);
  q.session = second;
  const auto mine = s.emissions(q);
  CHECK(mine.size() == 1 && mine[0].session == second && mine[0].centreHz == 7020000);
  q.session = first;
  CHECK(s.emissions(q).size() == 1);
}

TEST(store_upgrades_a_version_1_database) {
  // A log written before emissions were keyed by receiver: its tables are
  // kept under other names, new ones are made.
  const std::string path = "hfc_test_store_v1.db";
  std::remove(path.c_str());
  {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    sqlite3_exec(db,
                 "CREATE TABLE sessions (id INTEGER PRIMARY KEY, start_utc REAL NOT NULL, end_utc REAL, source TEXT,"
                 " sample_rate REAL, centre_hz REAL);"
                 "CREATE TABLE emissions (session_id INTEGER NOT NULL, emission_id INTEGER NOT NULL, rx INTEGER NOT NULL"
                 " DEFAULT 0, start_utc REAL, end_utc REAL, lo_hz REAL, hi_hz REAL, centre_hz REAL, peak_snr_db REAL,"
                 " mean_snr_db REAL, duty REAL, drift_hz_s REAL, ended INTEGER NOT NULL DEFAULT 0, label TEXT NOT NULL"
                 " DEFAULT '', PRIMARY KEY (session_id, emission_id));"
                 "CREATE TABLE decodes (id INTEGER PRIMARY KEY, session_id INTEGER NOT NULL, emission_id INTEGER NOT"
                 " NULL, rx INTEGER NOT NULL DEFAULT 0, utc REAL, decoder TEXT, freq_hz REAL, quality REAL, first"
                 " INTEGER, text TEXT);"
                 "INSERT INTO sessions VALUES (1, 1000, NULL, 'old', 0, 0);"
                 "INSERT INTO emissions (session_id, emission_id, label) VALUES (1, 1, 'CW');",
                 nullptr, nullptr, nullptr);
    sqlite3_close(db);
  }
  {
    Store s;
    std::string err;
    CHECK(s.open(path, &err));
    s.beginSession(2000, "new", 0, 0);
    s.putEmission(1, emission(1, 2000, 7010000, 300), "");
    s.putEmission(0, emission(1, 2000, 7020000, 300), "");
    CHECK(s.emissions(Query()).size() == 2);
  }
  {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    sqlite3_stmt* q = nullptr;
    sqlite3_prepare_v2(db, "SELECT label FROM emissions_v1", -1, &q, nullptr);
    CHECK(q && sqlite3_step(q) == SQLITE_ROW &&
          std::string(reinterpret_cast<const char*>(sqlite3_column_text(q, 0))) == "CW");
    sqlite3_finalize(q);
    sqlite3_close(db);
  }
  std::remove(path.c_str());
  std::remove((path + "-wal").c_str());
  std::remove((path + "-shm").c_str());
}

TEST(store_keeps_features_and_upgrades_a_version_2_database) {
  // A version 2 log (no features column) gets the column; its rows stay.
  const std::string path = "hfc_test_store_v2.db";
  std::remove(path.c_str());
  {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    sqlite3_exec(db,
                 "CREATE TABLE sessions (id INTEGER PRIMARY KEY, start_utc REAL NOT NULL, end_utc REAL, source TEXT,"
                 " sample_rate REAL, centre_hz REAL);"
                 "CREATE TABLE emissions (session_id INTEGER NOT NULL, emission_id INTEGER NOT NULL, rx INTEGER NOT NULL"
                 " DEFAULT 0, start_utc REAL, end_utc REAL, lo_hz REAL, hi_hz REAL, centre_hz REAL, peak_snr_db REAL,"
                 " mean_snr_db REAL, duty REAL, drift_hz_s REAL, ended INTEGER NOT NULL DEFAULT 0, label TEXT NOT NULL"
                 " DEFAULT '', PRIMARY KEY (session_id, rx, emission_id));"
                 "CREATE TABLE decodes (id INTEGER PRIMARY KEY, session_id INTEGER NOT NULL, emission_id INTEGER NOT"
                 " NULL, rx INTEGER NOT NULL DEFAULT 0, utc REAL, decoder TEXT, freq_hz REAL, quality REAL, first"
                 " INTEGER, text TEXT);"
                 "INSERT INTO sessions VALUES (1, 1000, NULL, 'old', 0, 0);"
                 "INSERT INTO emissions (session_id, emission_id, start_utc, end_utc, centre_hz, label)"
                 " VALUES (1, 1, 1000, 1010, 7000000, 'CW');"
                 "PRAGMA user_version=2;",
                 nullptr, nullptr, nullptr);
    sqlite3_close(db);
  }
  Store s;
  std::string err;
  CHECK(s.open(path, &err));
  CHECK(s.emissions(Query()).size() == 1 && s.emissions(Query())[0].label == "CW");
  s.beginSession(2000, "new", 0, 0);
  s.putEmission(0, emission(1, 2000, 7010000, 300), "");
  s.putFeatures(0, 1, "{\"modulation\":\"FSK\",\"summary\":\"2-FSK, shift 850 Hz, 75.0 Bd\"}");
  Query q;
  q.session = s.session();
  const auto es = s.emissions(q);
  CHECK(es.size() == 1 && es[0].features.find("\"FSK\"") != std::string::npos);
  std::string place;
  const auto rows = s.exportRows(q, place);
  CHECK(Store::csvOf(rows).find(",2-FSK, shift 850 Hz, 75.0 Bd,") == std::string::npos);  // quoted: it has commas
  CHECK(Store::csvOf(rows).find("\"2-FSK, shift 850 Hz, 75.0 Bd\"") != std::string::npos);
  CHECK(Store::jsonOf(rows).find("\"modulation\":\"FSK\"") != std::string::npos);
  s.close();
  // Still version 3 (0.7.0 opens it), with merged_into added.
  {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
    int version = 0, merged = 0;
    sqlite3_exec(
        db, "PRAGMA user_version", [](void* v, int, char** a, char**) { *static_cast<int*>(v) = std::atoi(a[0]); return 0; },
        &version, nullptr);
    sqlite3_exec(
        db, "SELECT 1 FROM pragma_table_info('emissions') WHERE name='merged_into'",
        [](void* v, int, char**, char**) { *static_cast<int*>(v) = 1; return 0; }, &merged, nullptr);
    sqlite3_close(db);
    CHECK(version == 3 && merged == 1);
  }
  std::remove(path.c_str());
}

// An emission that ended as part of another (a modem's piece) is kept
// with that emission's id; the log's search leaves it out unless something
// was decoded from it, or it is asked for.
TEST(store_keeps_what_an_emission_was_merged_into) {
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  s.beginSession(1000, "test", 0, 0);
  Emission whole = emission(1, 1000, 7010000, 2400);
  Emission piece = emission(2, 1001, 7010500, 200);
  piece.ended = true;
  piece.mergedInto = 1;
  Emission read = emission(3, 1002, 7009500, 200);
  read.ended = true;
  read.mergedInto = 1;
  s.putEmission(0, whole, "");
  s.putEmission(0, piece, "");
  s.putEmission(0, read, "");
  DecodeEvent d;
  d.emissionId = 3;
  d.utc = 1002.5;
  d.decoder = "CW";
  d.text = "CQ";
  d.first = true;
  s.putDecode(0, d);
  const auto shown = s.emissions(Query());
  CHECK(shown.size() == 2);
  for (const auto& e : shown) CHECK(e.id != 2);
  Query all;
  all.withMerged = true;
  const auto every = s.emissions(all);
  CHECK(every.size() == 3);
  for (const auto& e : every) CHECK(e.mergedInto == (e.id == 1 ? 0u : 1u));
}

// Kept as long as the user wants: by age (the later of a row's own time and
// its session's start: a recording played back keeps its old times), and by
// size, the oldest session first, then the current session's oldest rows;
// a few rows a call; the current session never goes.
TEST(store_trims_the_log_by_age_and_size) {
  const std::string path = "hfc_test_trim.db";
  std::remove(path.c_str());
  Store s;
  std::string err;
  CHECK(s.open(path, &err));
  const double day = 86400, now = 100 * day;
  const std::string features(1500, 'x');
  auto fill = [&](double start, int count) {
    for (int i = 0; i < count; ++i) {
      const Emission e = emission(static_cast<uint64_t>(i + 1), start + i, 7000000 + 100.0 * i, 300);
      s.putEmission(0, e, "");
      s.putFeatures(0, e.id, features);
      DecodeEvent d;
      d.emissionId = e.id;
      d.utc = start + i + 1;
      d.decoder = "CW";
      d.text = "CQ CQ DE TEST";
      s.putDecode(0, d);
    }
  };
  const int64_t old = s.beginSession(now - 40 * day, "old", 0, 0);
  fill(now - 40 * day, 300);
  const int64_t played = s.beginSession(now - 2 * day, "playback", 0, 0);
  fill(now - 60 * day, 300);  // a recording of 60 days ago, played 2 days ago
  const int64_t current = s.beginSession(now - 3600, "live", 0, 0);
  fill(now - 3600, 300);
  s.commit();
  auto count = [&](int64_t session) {
    Query q;
    q.session = session;
    q.limit = 100000;
    return s.emissions(q).size();
  };
  // By age, 30 days: the old session goes, a hundred rows a call.
  int calls = 0;
  while (s.trim(now, 30, 0, 100) > 0 && calls < 100) ++calls;
  std::printf("    by age: %d calls; left %zu, %zu, %zu\n", calls, count(old), count(played), count(current));
  CHECK(calls >= 6 && count(old) == 0 && count(played) == 300 && count(current) == 300);
  // By size: to 30 % of what is used now; the session played back goes
  // first, then the current session's oldest.
  const double used = s.usedBytes(), cap = 0.3 * used;
  calls = 0;
  while (s.usedBytes() > cap && s.trim(now, 0, cap, 100) > 0 && calls < 100) ++calls;
  Query q;
  q.session = current;
  q.limit = 100000;
  const auto left = s.emissions(q);
  std::printf("    by size: %.0f kB to %.0f kB in %d calls; left %zu, %zu\n", used / 1000, s.usedBytes() / 1000, calls, count(played),
              left.size());
  CHECK(s.usedBytes() <= cap && count(played) == 0 && !left.empty() && left.size() < 300);
  // The newest of the current session's are the ones kept.
  CHECK(!left.empty() && left.front().id == 300);
  // Nothing to do: nothing deleted.
  CHECK(s.trim(now, 0, 0) == 0 && s.trim(now, 30, used * 10) == 0);
  s.close();
  std::remove(path.c_str());
  std::remove((path + "-wal").c_str());
  std::remove((path + "-shm").c_str());
}

// A session of few emissions with much text (a voice transcribed for days)
// is brought under the limit too, the oldest first.
TEST(store_trims_a_session_of_few_emissions) {
  Store s;
  std::string err;
  CHECK(s.open(":memory:", &err));
  s.beginSession(1000, "live", 0, 0);
  for (int i = 0; i < 100; ++i) {
    s.putEmission(0, emission(static_cast<uint64_t>(i + 1), 1000 + i, 7e6, 300), "CW");
    DecodeEvent d;
    d.emissionId = static_cast<uint64_t>(i % 2 ? 0 : i + 1);  // (some of no emission)
    d.utc = 1000 + i;
    d.decoder = "CW";
    d.text = std::to_string(i) + std::string(100000, 'x');
    s.putDecode(0, d);
  }
  const double cap = 0.4 * s.usedBytes();
  int calls = 0;
  while (s.usedBytes() > cap && calls < 200) s.trim(2000, 0, cap), ++calls;
  Query q;
  const auto left = s.decodes(q);
  std::printf("    %d calls, %zu of 100 texts left\n", calls, left.size());
  CHECK(s.usedBytes() <= cap && calls < 50);
  CHECK(left.size() >= 25 && left.size() < 45 && left.front().utc == 1099);
}

// A full disk: said, for as long as it lasts, and the log goes on after it.
TEST(store_says_when_it_cannot_write) {
  const std::string path = "hfc_test_full.db";
  auto clean = [&] { for (const char* x : {"", "-wal", "-shm"}) std::remove((path + x).c_str()); };
  clean();
  Store s;
  std::string err;
  CHECK(s.open(path, &err));
  s.beginSession(1000, "live", 0, 0);
  auto put = [&](int i) {
    DecodeEvent d;
    d.utc = 1000 + i;
    d.decoder = "CW";
    d.text = std::to_string(i) + std::string(3000, 'x');
    s.putDecode(0, d);
  };
  put(0);
  CHECK(s.commit() && s.writeError().empty());
  s.limitPages(40);
  bool all = true;
  for (int i = 1; i < 100; ++i) {
    put(i);
    if (i % 5 == 0) all = s.commit() && all;
  }
  CHECK(!all && s.writeError().find("full") != std::string::npos);
  LogEdit e;
  e.edit = std::string(20000, 'x');
  CHECK(!s.putLogEdit(e));
  s.trim(2000, 0, 1e9);  // (deletes nothing: the error stands)
  CHECK(!s.writeError().empty());
  // Room again.
  s.limitPages(100000);
  put(1000);
  CHECK(s.commit());
  put(1001);
  CHECK(s.commit() && s.writeError().empty());
  Query q;
  const auto got = s.decodes(q);
  CHECK(got.size() > 2 && got.size() < 100 && got[0].utc == 2001 && got[1].utc == 2000);
  s.close();
  clean();
}

// What was written last does not wait for a next write to be kept.
TEST(store_commits_the_last_writes_when_due) {
  const std::string path = "hfc_test_due.db";
  auto clean = [&] { for (const char* x : {"", "-wal", "-shm"}) std::remove((path + x).c_str()); };
  clean();
  Store s;
  std::string err;
  CHECK(s.open(path, &err));
  s.beginSession(1000, "live", 0, 0);
  DecodeEvent d;
  d.utc = 1001;
  d.decoder = "CW";
  d.text = "CQ";
  s.putDecode(0, d);
  auto seen = [&] {  // by another program, or after a crash
    sqlite3* db = nullptr;
    sqlite3_stmt* q = nullptr;
    int n = -1;
    if (sqlite3_open(path.c_str(), &db) == SQLITE_OK && sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM decodes", -1, &q, nullptr) == SQLITE_OK &&
        sqlite3_step(q) == SQLITE_ROW)
      n = sqlite3_column_int(q, 0);
    sqlite3_finalize(q);
    sqlite3_close(db);
    return n;
  };
  s.commitDue();
  CHECK(seen() == 0);  // (not yet a second)
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  CHECK(seen() == 0);
  s.commitDue();
  CHECK(seen() == 1);
  s.close();
  clean();
}
