// The radio log: what was exchanged on a frequency, as an operator writes it
// down. Emissions of one kind on one frequency, with pauses up to a few
// minutes, are one entry; and what was decoded gives, for each entry, a
// proposal for every field of the log:
//
//   modulation   the ITU designator with the rate: "A1A", "F1B/50 Bd", "J3E"
//   exchange     contact and traffic, contact, messages, data
//   traffic      cipher text (groups of five), clear text, data, other.
//                A radiogram of a set form ("urf", in Bulgarian UFR) is
//                voice, mostly R3E: "A ya B, kak me chuvash?", "priemete
//                signal 15", then its groups; known by these phrases in a
//                transcript, in Bulgarian or Russian
//   count        messages, by their numbers ("NR 772", "858 16 29 2106 858",
//                "QTC 42"), or the signals given by voice; 0 for a contact
//                with none; of data, transmissions 10 s or more apart
//   main station and correspondents, from the procedure around callsigns:
//                "X DE Y", "FOR X Y", "X K", "X NR 5", "X RPT", "X R 376 K"
//                (who acknowledges is a correspondent)
//   affiliation  the country whose series the callsigns are in (ITU), only
//                if all of them agree; none for callsigns no series holds
//   purpose      weather (a ship's WMO report among the groups: its place and
//                time are read out of it), a warning to shipping, a test transmission, a link set up
//
// These are proposals, read off text with errors in it: the user's own
// values (Store::putLogEdit) always go before them.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "hfc/store.hpp"

namespace hfc {

struct TrafficEntry {
  int64_t session = 0;  // with rx and emission (its first), what names the entry
  int rx = 0;
  uint64_t emission = 0;
  double startUtc = 0, endUtc = 0;
  double hz = 0;
  double snrDb = 0;         // of its strongest emission (mean over that)
  std::string decoder;      // "CW", "STANAG 4285", ...
  std::string modulation;
  std::string exchange;     // "contact_traffic", "contact", "messages", "data" or ""
  std::string traffic;      // "urf", "cipher", "clear", "data", "other" or ""
  int count = 0;
  std::string country;      // ISO 3166-1 alpha-2, "" unknown
  std::string purpose;      // "weather" (a ship's report), "forecast", "navwarn", "test", "link", "" unknown
  std::string note;         // what a weather report says of itself: "54.5 N 19.9 E, day 29, 18 UTC"
  std::string mainStation;
  std::vector<std::string> correspondents;
  std::vector<std::string> messages;  // their numbers
  int groups = 0;           // of five
  bool understood = false;  // something of it was: a callsign, a message, groups (Morse of noise has none)
  int emissions = 0;
  std::vector<uint64_t> ids;  // theirs
  std::string text;         // all that its decoders wrote
  std::string received;     // of that, what was received: without their remarks on the signal
                            // ("STANAG 4285 recognised by ..."); each whole message on a line of its own
  std::string detail;       // what those remarks have for a log: "LSB", "1200 bps, long interleave", "4:3 code"
};

// `decodes` are those of `emissions` (either order), and the transcripts of
// what the operator listened to (decoder "Transcript", of no emission): they
// join the voice heard there, or are entries by themselves.
std::vector<TrafficEntry> trafficLog(const std::vector<StoredEmission>& emissions, const std::vector<StoredDecode>& decodes,
                                     double gapSeconds = 300.0);

// What was received of one emission's decodes, and what the decoders' remarks
// have for a log (as TrafficEntry's `received` and `detail`).
struct Received {
  std::string text, detail;
};
Received receivedOf(const std::vector<StoredDecode>& decodes);

// The designator for what decoder `decoder` read ("" for what does not
// belong in the log: FT8, interference, radars...).
std::string emissionDesignator(const std::string& decoder, const std::string& text, double symbolRate = 0);
// The country of a callsign's ITU series ("" none).
std::string callsignCountry(const std::string& call);
// One entry as JSON, with the numbers of its latest `ids` emissions.
std::string trafficEntryJson(const TrafficEntry& e, std::size_t ids = 400);

}  // namespace hfc
