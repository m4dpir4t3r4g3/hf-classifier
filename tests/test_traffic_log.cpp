// The radio log: what it makes of decoded text (texts as decoded from the
// air, with their errors; the callsigns and groups are altered), and the
// user's own values.
#include <cstdio>

#include "hfc/json.hpp"
#include "hfc/traffic_log.hpp"
#include "test_framework.hpp"

using namespace hfc;

namespace {

StoredEmission heard(uint64_t id, double start, double end, double hz, const std::string& label, double snr = 10) {
  StoredEmission e;
  e.session = 1;
  e.id = id;
  e.startUtc = start;
  e.endUtc = end;
  e.centreHz = hz;
  e.meanSnrDb = snr;
  e.label = label;
  return e;
}

StoredDecode said(uint64_t id, double utc, const std::string& decoder, const std::string& text) {
  StoredDecode d;
  d.session = 1;
  d.emissionId = id;
  d.utc = utc;
  d.decoder = decoder;
  d.text = text;
  return d;
}

TrafficEntry morse(const std::string& text) {
  const auto log = trafficLog({heard(1, 1000, 1100, 6494500, "CW")}, {said(1, 1050, "CW", text)});
  if (log.size() != 1) return {};
  const TrafficEntry& e = log[0];
  std::string others;
  for (const auto& c : e.correspondents) others += c + " ";
  std::printf("    %s %s x%d main '%s' others '%s' %s %s %s\n", e.exchange.c_str(), e.traffic.c_str(), e.count, e.mainStation.c_str(),
              others.c_str(), e.country.c_str(), e.purpose.c_str(), e.note.c_str());
  return e;
}

using Calls = std::vector<std::string>;

}  // namespace

TEST(traffic_log_reads_a_weather_message) {
  const auto e = morse("RMXK 858 16 29 2106 858 = SML FOR RCD81 = 29181 99545 10199 42098 81709 11010 = <AR> RMXK K");
  CHECK(e.modulation == "A1A" && e.exchange == "contact_traffic" && e.traffic == "other" && e.purpose == "weather");
  CHECK(e.mainStation == "RMXK" && e.correspondents == Calls{"RCD81"} && e.country == "RU");
  CHECK(e.count == 1 && e.messages == Calls{"858"} && e.note == "54.5 N 19.9 E, day 29, 18 UTC");
  // Addressees in pieces, AR run into the callsign after it.
  const auto f = morse("3L FOR RJH 84 RCD 81 = 14061 99566 10180 41598 62502 11001 =ARRMXV K");
  CHECK(f.mainStation == "RMXV" && (f.correspondents == Calls{"RJH84", "RCD81"}) && f.purpose == "weather");
}

TEST(traffic_log_reads_cipher_groups_and_a_called_station) {
  const auto e = morse("QWZC QWZC DE PRAY PRAY QTC 42 9 14 1700 = 86319 17513 51618 99232 45375 18734 12956 91368 = QWZC DE PRAY PRAY K");
  CHECK(e.exchange == "contact_traffic" && e.traffic == "cipher" && e.count == 1 && e.messages == Calls{"42"} && e.groups >= 8);
  CHECK(!e.mainStation.empty() && e.correspondents.size() == 1);
  CHECK(e.country.empty() && e.note.empty());
  // Groups without any callsign: messages.
  const auto f = morse("W 654 0763 20811 55037 17467 08023 79391 73608 36106");
  CHECK(f.exchange == "messages" && f.traffic == "cipher" && f.mainStation.empty() && f.count == 1);
}

TEST(traffic_log_knows_who_answers) {
  const auto e = morse("40862 57046 00616 53874 22636 K QLXA R 376 K T F3VS R 376K QLXA R 376 K");
  CHECK(e.exchange == "contact_traffic" && e.traffic == "cipher" && e.messages == Calls{"376"});
  CHECK(e.mainStation.empty() && !e.correspondents.empty() && e.correspondents[0] == "QLXA" && e.country.empty());
}

TEST(traffic_log_mends_a_callsign_read_wrong) {
  const auto e = morse("VVV DE 4XQ 4XQ = VVV DE 4XQ 4XQ = VVV DE 4XQ 4XQ = VVV DE 4XO 4XQ = VVV DE 4XQ 4XQ =");
  CHECK(e.mainStation == "4XQ" && e.correspondents.empty() && e.country == "IL" && e.purpose == "test" && e.exchange == "contact");
}

TEST(traffic_log_reads_words_and_spelt_callsigns) {
  // A warning in Russian, as Morse letters.
  const auto e = morse("SWEDENIE WREMENI SUTOCNOGO PLAWANIQ PO FARWATERAM S REKOMENDOWANNYM PUTEM PROLIW ZAKRYT");
  CHECK(e.exchange == "messages" && e.traffic == "clear" && e.count == 1 && e.mainStation.empty());
  const auto f = morse("BWOC BWOC DE P R A Y P R A Y QTC 42 9 14 1700 = 86319 17513 51618 99232");
  CHECK((f.mainStation == "BWOC" && f.correspondents == Calls{"PRAY"}) || (f.mainStation == "PRAY" && f.correspondents == Calls{"BWOC"}));
}

TEST(traffic_log_takes_no_words_for_callsigns) {
  // A weather report in Russian (6451.97 kHz on 2026-12-16), as it was read:
  // SROKA is a word of it, not a correspondent.
  const TrafficEntry e = morse("AE SROKA PEREMENNYE M NI A TNYJ OM W WOSTO\xD0\xA7NYJ SILOJ 7/12 M/S TA0 DE SROKA RAJONAH 73 75 76 79 PORYWY 15 M/S KONCE SROKA "
                             "5/10 M/S ST *NX WOLNENIW 3 BAL EA NA\xD0\xA7" "ALE SROKA AJONAH O 3 75 76 79");
  CHECK(e.mainStation.empty() && e.correspondents.empty());
  CHECK(e.exchange == "messages" && e.traffic == "clear" && e.purpose == "forecast" && e.count == 1);
  // The same call among groups of figures is one.
  const TrafficEntry f = morse("TA0 DE SROKA SROKA QTC 155 12 16 1440 155 = 29181 99545 10199");
  CHECK(f.mainStation == "SROKA" || f.mainStation == "TA0");
  CHECK(f.correspondents.size() == 1);
}

TEST(traffic_log_knows_a_navigational_warning) {
  const auto e = morse("MEXE MEXE MEXE QTC 123 230 4 2042 = PRIP PORT 644 KARTY 35130 35131 32105 RAJON 44/46/3 N 037/20/0 E 44/34/0 N 037/34/0 E BEREGOM OTMENITX NR 04");
  CHECK(e.purpose == "navwarn" && e.traffic == "clear" && e.exchange == "contact_traffic" && e.mainStation == "MEXE" && e.count == 1 && e.messages == Calls{"123"});
  CHECK(morse("RMX NR 772 RPT 56 73 K").messages == Calls{"772"});
}

namespace {

TrafficEntry voice(const std::vector<std::string>& lines, bool heardVoice = true) {
  std::vector<StoredEmission> es;
  if (heardVoice) es.push_back(heard(5, 1000, 1200, 4406400, "Voice"));
  std::vector<StoredDecode> ds;
  for (std::size_t i = 0; i < lines.size(); ++i) {
    ds.push_back(said(0, 1005 + 12.0 * static_cast<double>(i), "Transcript", lines[i]));
    ds.back().freqHz = 4405000;
  }
  const auto log = trafficLog(es, ds);
  CHECK(log.size() == 1);
  if (log.size() != 1) return {};
  const TrafficEntry& e = log[0];
  std::string others;
  for (const auto& c : e.correspondents) others += c + " ";
  std::printf("    %s %s %s x%d main '%s' others '%s'\n", e.modulation.c_str(), e.exchange.c_str(), e.traffic.c_str(), e.count, e.mainStation.c_str(), others.c_str());
  return e;
}

}  // namespace

TEST(traffic_log_knows_a_voice_radiogram_of_a_set_form) {
  // (The user's examples.)
  auto e = voice({"[bg, USB] Убор я 12345 как ме чуваш?", "[bg, USB] 12345 я Убор, чувам ви добре."});
  CHECK(e.modulation == "R3E" && e.traffic == "urf" && e.exchange == "contact" && e.count == 0 && e.emission == 5 && e.hz == 4406400);
  CHECK(e.mainStation == "12345" && e.correspondents == Calls{"Убор"});
  // (One name misheard once, the first time.)
  e = voice({"[bg, USB] Бусоля я Атмофера, премете сигнал 15.", "[bg, USB] Атмосфера я Бусоля, готов съм да приема сигнал 15.",
             "[bg, USB] Бусоля я Атмосфера, приемете сигнал 15 12345/12345/123/12"}, false);
  CHECK(e.traffic == "urf" && e.exchange == "contact_traffic" && e.count == 1 && e.messages == Calls{"15"} && e.groups == 4);
  CHECK(e.mainStation == "Атмосфера" && e.correspondents == Calls{"Бусоля"} && e.country.empty());
  // Figures as words, in Russian.
  e = voice({"[ru, USB] Убор, я один два три четыре пять, как слышите? Прием."});
  CHECK(e.traffic == "urf" && e.mainStation == "12345" && e.correspondents == Calls{"Убор"});
  // All in one line, two signals.
  e = voice({"[bg, USB] Бусоля я Атмосфера приемете сигнал 15. Бусоля я Атмосфера приемете сигнал 27."});
  CHECK(e.count == 2 && e.mainStation == "Атмосфера");
}

// What the voice finder measured: the dial is the entry's frequency, the
// designator the one received for longest.
TEST(traffic_log_has_a_voices_dial_and_designator) {
  const std::vector<StoredEmission> es = {heard(1, 1000, 1030, 3680700, "Voice"), heard(2, 1040, 1140, 3680400, "Voice"), heard(3, 1150, 1170, 3680900, "Voice"),
                                          heard(4, 1000, 1200, 3985010, "AM")};
  const std::vector<StoredDecode> ds = {said(1, 1010, "Voice", "Voice (LSB), dial 3682.20 kHz, J3E; listen in LSB"),
                                        said(2, 1050, "Voice", "Voice (LSB), dial 3682.21 kHz, R3E: a reduced carrier on the dial; listen in LSB"),
                                        said(3, 1155, "Voice", "Voice (LSB), dial 3682.20 kHz, J3E; listen in LSB"),
                                        said(4, 1010, "AM", "AM broadcast: carrier at 3985.23 kHz with alike sidebands either side (about 4.5 kHz each); listen in AM")};
  const auto log = trafficLog(es, ds);
  CHECK(log.size() == 2);
  for (const auto& e : log) std::printf("    %s %.0f Hz, %d emissions\n", e.modulation.c_str(), e.hz, e.emissions);
  if (log.size() != 2) return;
  const TrafficEntry& v = log[0].decoder == "Voice" ? log[0] : log[1];
  const TrafficEntry& am = log[0].decoder == "Voice" ? log[1] : log[0];
  CHECK(v.modulation == "R3E" && v.emissions == 3 && std::fabs(v.hz - 3682200) < 15 && v.exchange == "contact" && v.count == 0);
  CHECK(am.modulation == "A3E" && am.hz == 3985230);
  CHECK(trafficEntryJson(v).find("[1,2,3]") != std::string::npos);
}

TEST(traffic_log_takes_no_talk_for_a_radiogram) {
  // "Ya" is "I" in Russian and "her" in Bulgarian.
  for (const char* s : {"[ru, AM] Друзья, вчера я встретил знакомых, слово выражение на сегодня", "[bg, AM] Когато Мария я видя, градина я нямаше",
                        "[ru, LSB] Наташка, как будешь ездить на тот берег, слышишь, Наташка?", "[en, USB] You may respond. I am 5."}) {
    const auto e = voice({s});
    CHECK(e.traffic == "clear" && e.modulation != "R3E" && e.count == 0 && e.mainStation.empty());
  }
}

TEST(traffic_log_finds_nothing_in_noise) {
  for (const char* s : {"5H5IFN8 SLEP5EH 5555H55H525IL EET A TT E OEWTNE", "T TTTT TAT OT TT E TTE TT T N NT OT OE", "IHHTR63RFA3 555H55 5S5L6 R SA5R7R655"}) {
    const auto e = morse(s);
    CHECK(!e.understood && e.mainStation.empty() && e.correspondents.empty() && e.exchange.empty());
  }
}

TEST(traffic_log_joins_what_belongs_together) {
  const std::vector<StoredEmission> es = {heard(1, 1000, 1060, 6494500, "CW", 5), heard(2, 1200, 1260, 6494512, "CW", 12),
                                          heard(3, 1010, 1300, 6493500, "STANAG 4285"), heard(4, 2000, 2060, 6494500, "CW"),
                                          heard(5, 1000, 1010, 6495000, "FT8"), heard(6, 1000, 1030, 4207500, "RTTY 50/450"),
                                          heard(7, 1100, 1130, 4207510, "RTTY 50/450")};
  const std::vector<StoredDecode> ds = {said(2, 1250, "CW", "RPT 54582 K"), said(1, 1050, "CW", "RMXV RMXV DE RCD81 K"), said(4, 2050, "CW", "RMXV K")};
  const auto log = trafficLog(es, ds);
  CHECK(log.size() == 4);
  if (log.size() != 4) return;
  CHECK(log[0].emission == 1 && log[0].emissions == 2 && log[0].endUtc == 1260 && log[0].hz == 6494512);
  CHECK(log[0].text == "RMXV RMXV DE RCD81 K RPT 54582 K");
  CHECK(log[1].modulation == "F1B/50 Bd" && log[1].count == 2 && log[1].exchange == "data");
  CHECK(log[2].modulation == "J2B (STANAG 4285)" && log[2].traffic == "data");
  CHECK(log[3].emission == 4);
}

TEST(traffic_log_knows_who_calls_in_ale) {
  // Calls and answers on one dial, as decoded (the addresses altered): 762
  // calls 639, which answers; a call cut off; then a sounding elsewhere.
  auto at = [](StoredDecode d, double hz) {
    d.freqHz = hz;
    return d;
  };
  const double middle = 4143010 + 1625;
  const auto log = trafficLog(
      {heard(1, 1000, 1004, 4144720, "ALE 2G"), heard(2, 1006, 1009, 4144420, "ALE 2G"), heard(3, 1030, 1033, 4145010, "ALE 2G"), heard(4, 1040, 1050, 6535020 + 1625, "ALE 2G")},
      {at(said(1, 1003, "ALE 2G", "TO 639  CMD LQA: SINAD -, BER -, MP 7, LQA requested  TIS 762"), middle),
       at(said(2, 1008, "ALE 2G", "TO 762@@2  CMD LQA: SINAD 7 dB, BER 3, MP 0  TIS 639"), middle), at(said(3, 1032, "ALE 2G", "TO 63  (no conclusion)"), middle),
       at(said(4, 1045, "ALE 2G", "TWAS 2514  (sounding)"), 6535020 + 1625)});
  for (const TrafficEntry& e : log)
    std::printf("    %.0f Hz %s: main '%s', %zu others (%s)\n", e.hz, e.modulation.c_str(), e.mainStation.c_str(), e.correspondents.size(), e.correspondents.empty() ? "" : e.correspondents[0].c_str());
  CHECK(log.size() == 2);
  if (log.size() != 2) return;
  const TrafficEntry& call = log[0].hz < 5e6 ? log[0] : log[1];
  const TrafficEntry& sound = log[0].hz < 5e6 ? log[1] : log[0];
  CHECK(call.hz == 4143010 && call.mainStation == "762" && call.correspondents == Calls{"639"} && call.country.empty() && call.purpose == "link");
  CHECK(sound.hz == 6535020 && sound.mainStation == "2514" && sound.correspondents.empty());
}

TEST(traffic_log_tells_what_was_received_from_remarks) {
  // What a decoder says of a signal it does not read is no text of the log's;
  // its rate and a voice's sideband are worth a word.
  auto field = [](const TrafficEntry& x, const char* key) {  // "-": not given
    std::vector<JsonField> f;
    if (!parseJsonObject(trafficEntryJson(x), f, nullptr)) return std::string("not JSON");
    for (const auto& j : f)
      if (j.key == key) return j.value;
    return std::string("-");
  };
  const std::string known = "STANAG 4285 recognised by its 80-symbol synchronisation sequence, every 106.7 ms (2400 Bd): score 48; the traffic is not decoded";
  auto only = [](const std::string& label, const std::vector<std::string>& texts) {
    std::vector<StoredDecode> ds;
    for (const auto& s : texts) ds.push_back(said(1, 1010.0 + static_cast<double>(ds.size()), label, s));
    const auto log = trafficLog({heard(1, 1000, 1100, 5e6, label)}, ds);
    const TrafficEntry e = log.size() == 1 ? log[0] : TrafficEntry{};
    std::printf("    %s: '%.60s' (%s)\n", label.c_str(), e.received.c_str(), e.detail.c_str());
    return e;
  };
  auto e = only("STANAG 4285", {known, "STANAG 4285's data mode, found by decoding it: 1200 bps, long interleave (its code words agree); the traffic is not shown"});
  CHECK(e.received.empty() && e.detail == "1200 bps, long interleave" && e.text.size() > known.size());
  CHECK(field(e, "received").empty() && field(e, "detail") == "1200 bps, long interleave" && field(e, "text") == e.text);
  e = only("MIL-STD-188-110A", {"MIL-STD-188-110A recognised by its probes: 20 known symbols after every 20 (2400 Bd; 150 to 1200 bps): score 30; its preamble: 300 bps, short interleave, or none (D1 6, D2 7); the traffic is not decoded"});
  CHECK(e.received.empty() && e.detail == "300 bps, short interleave");
  e = only("MIL-STD-188-110A", {"MIL-STD-188-110A recognised by its probes: 20 known symbols after every 20 (2400 Bd; 150 to 1200 bps): score 30; the traffic is not decoded"});
  CHECK(e.received.empty() && e.detail.empty());
  e = only("4:3 code", {"7-bit words of constant weight 4:3 (87 % of 60 in a row); content not read"});
  CHECK(e.received.empty() && e.detail == "4:3 code");
  CHECK(only("ALE 3G", {"BW1 burst, data not decoded (too weak or damaged)"}).received.empty());
  // Calls each on a line, the same again counted.
  e = only("ALE 2G", {"TWAS 5  (sounding)", "TWAS 5  (sounding)", "TWAS 5  (sounding)", "TO 639  TIS 762"});
  CHECK(e.received == "TWAS 5  (sounding) \xC3\x97" "3\nTO 639  TIS 762" && e.detail.empty());
  // Morse is all received (and not given twice); a text too long is marked.
  e = only("CW", {"RMXV RMXV DE RCD81 K", "RPT 54582 K"});
  CHECK(e.received == "RMXV RMXV DE RCD81 K RPT 54582 K" && field(e, "received") == "-" && field(e, "detail") == "-");
  e = only("CW", {"RMXV DE RCD81 K " + std::string(6500, 'E')});
  CHECK(field(e, "received") == "\xE2\x80\xA6 " + std::string(6000, 'E') && field(e, "text") == std::string(6000, 'E'));
  // A voice: its sideband, and what was said (the language once).
  StoredDecode a = said(0, 1020, "Transcript", "[en, USB] One, two."), b = said(0, 1030, "Transcript", "[en, USB] Three.");
  a.freqHz = b.freqHz = 5e6;
  const auto log = trafficLog({heard(1, 1000, 1100, 5e6, "Voice")}, {said(1, 1010, "Voice", "Voice (USB), dial 5000.00 kHz, J3E; listen in USB"), a, b});
  CHECK(log.size() == 1);
  if (log.size() == 1) CHECK(log[0].received == "[en, USB] One, two. Three." && log[0].detail == "USB");
}

TEST(traffic_log_knows_what_was_received_of_one_emission) {
  // (For the export of the emissions: any decoder's, the log's or not.)
  auto of = [](const std::string& decoder, const std::vector<std::string>& texts) {
    std::vector<StoredDecode> ds;
    for (const auto& s : texts) ds.push_back(said(1, 1010.0 + static_cast<double>(ds.size()), decoder, s));
    return receivedOf(ds);
  };
  CHECK(of("CW", {"RMXV DE", "RCD81 K"}).text == "RMXV DE RCD81 K" && of("FT8", {"CQ LZ1ABC KN22"}).text == "CQ LZ1ABC KN22");
  CHECK(of("Interference", {"a line of a comb every 8000 Hz, 4 of its lines seen: interference near the receiver, most likely"}).text.empty());
  CHECK(of("Radar", {"over-the-horizon radar: pulses that sweep down through 16 kHz in 3.9 ms, 40 a second"}).text.empty());
  CHECK(of("DRM", {"DRM robustness mode C: OFDM digital broadcasting; the programme is not decoded"}).text.empty());
  CHECK(of("TIME", {"time signal: second pulses (exactly 1 s apart)"}).text.empty() && of("TIME", {"MSF 60 kHz: 2026-12-16 15:10 UTC"}).text == "MSF 60 kHz: 2026-12-16 15:10 UTC");
  CHECK(of("FAX", {"radiofax, 120 lines a minute: receiving the picture", "[picture a.png] 800 lines at 120 a minute, IOC 576"}).text == "[picture a.png] 800 lines at 120 a minute, IOC 576");
  CHECK(of("Voice", {"Voice (LSB), dial 3682.20 kHz, J3E; listen in LSB"}).detail == "LSB" && of("CW", {}).text.empty());
}

TEST(traffic_log_designators_and_series) {
  CHECK(emissionDesignator("RTTY 75/850", "") == "F1B/75 Bd" && emissionDesignator("RTTY 45.45/170", "") == "F1B/45.45 Bd");
  CHECK(emissionDesignator("", "", 49.8) == "F1B/50 Bd" && emissionDesignator("", "", 265.5) == "AFSK 266 Bd" && emissionDesignator("", "", 123).empty());
  CHECK(emissionDesignator("Transcript", "[bg, AM] a") == "A3E" && emissionDesignator("Voice", "") == "J3E" && emissionDesignator("AM", "") == "A3E");
  CHECK(emissionDesignator("ALE 2G", "") == "MIL-STD-188-141 ALE" && emissionDesignator("Interference", "").empty());
  CHECK(emissionDesignator("Voice", "Voice (USB), dial 6617.00 kHz, H3E: a full carrier on the dial; listen in USB") == "H3E");
  CHECK(emissionDesignator("F1B", "F1B 50 Bd, shift 200 Hz: a telegraph, its two tones keyed in turn; sending, content not read") == "F1B/50 Bd");
  CHECK(callsignCountry("LZ1ABC") == "BG" && callsignCountry("G4ABC") == "GB" && callsignCountry("SSN12") == "SD" && callsignCountry("SV1A") == "GR");
  CHECK(callsignCountry("QLXA").empty() && callsignCountry("UR5X") == "UA" && callsignCountry("UIA1") == "RU" && callsignCountry("R3OM") == "RU");
}

TEST(traffic_log_keeps_the_users_values) {
  const std::string path = "hfc_test_log_edits.db";
  std::remove(path.c_str());
  {
    Store s;
    std::string err;
    CHECK(s.open(path, &err));
    s.beginSession(1000, "t", 0, 0);
    CHECK(s.putLogEdit({1, 0, 7, 1500, "{\"traffic\":\"urf\"}", "{\"hz\":1}"}));
    CHECK(s.putLogEdit({1, 0, 7, 1500, "{\"traffic\":\"clear\"}", "{\"hz\":1}"}));
    CHECK(s.putLogEdit({1, 0, 8, 1600, "{\"hidden\":true}", "{}"}));
    CHECK(s.putLogEdit({1, 0, 8, 1600, "", ""}));
  }
  Store s;
  std::string err;
  CHECK(s.open(path, &err));
  const auto es = s.logEdits(0, 2000);
  CHECK(es.size() == 1 && es[0].emission == 7 && es[0].edit == "{\"traffic\":\"clear\"}" && s.logEdits(1501, 2000).empty());
  s.close();
  for (const char* x : {"", "-wal", "-shm"}) std::remove((path + x).c_str());
}
