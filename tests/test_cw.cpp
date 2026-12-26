// The Morse decoder (hfc/cw.hpp) on decoders/morse's synthetic Morse: weak,
// fading, slow and fast; Morse sent by frequency shift; noise; a station's
// shadow.
#include <algorithm>
#include <cmath>
#include <complex>
#include <random>
#include <string>
#include <vector>

#include "hfc/cw.hpp"
#include "morse/morse_table.hpp"
#include "morse/synth.hpp"
#include "test_framework.hpp"

namespace {

std::string decode(const std::vector<float>& audio, double toneHz = 1500, hfc::CwStatus* st = nullptr) {
  hfc::CwConfig c;
  c.sampleRate = 12000;
  c.toneHz = toneHz;
  hfc::CwDecoder d(c);
  std::string text;
  for (std::size_t i = 0; i < audio.size(); i += 1200) {
    d.process(audio.data() + i, std::min<std::size_t>(1200, audio.size() - i));
    for (const auto& ch : d.take()) text += ch.text;
  }
  d.flush();
  for (const auto& ch : d.take()) text += ch.text;
  if (st) *st = d.status();
  return text;
}

// Character error rate against the sent text, word spaces counted.
double errors(const std::string& got, const std::string& sent) {
  auto toks = [](const std::string& s) {
    std::vector<std::string> v;
    for (const auto& t : morse::tokenize(s)) v.push_back(t.text);
    return v;
  };
  const auto a = toks(got), b = toks(sent);
  std::vector<std::size_t> prev(b.size() + 1), cur(b.size() + 1);
  for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = j;
  for (std::size_t i = 1; i <= a.size(); ++i) {
    cur[0] = i;
    for (std::size_t j = 1; j <= b.size(); ++j)
      cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
    std::swap(prev, cur);
  }
  return static_cast<double>(prev[b.size()]) / static_cast<double>(b.size());
}

morse::SynthConfig synth(double wpm, double snrDb, unsigned seed) {
  morse::SynthConfig s;
  s.sampleRate = 12000;
  s.wpm = wpm;
  s.toneHz = 1507;  // a few hertz off the emission's centre
  s.snrDb = snrDb;
  s.passbandLowHz = 900;  // the session's channel
  s.passbandHighHz = 2100;
  s.leadSeconds = 2.0;
  s.seed = seed;
  return s;
}

// Through a fading path whose strength and phase wander together (many paths
// a little apart in Doppler, sd `dopplerHz`), then noise for an average SNR
// in 2500 Hz. (A quarter period of the 1500 Hz tone is two samples.)
// `jumps`: each mark starts at a phase of its own.
std::vector<float> overTheAir(const std::vector<float>& a, double dopplerHz, double snrDb, unsigned seed, bool jumps = false) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0, 1);
  std::uniform_real_distribution<double> u(0, 6.283185307);
  double f[24], ph[24];
  for (int i = 0; i < 24; ++i) f[i] = dopplerHz * g(rng), ph[i] = u(rng);
  std::vector<float> out(a.size(), 0.0f);
  std::complex<double> h, own(1, 0);
  const double noise = 0.5 / std::sqrt(2.0) / std::pow(10.0, snrDb / 20.0) * std::sqrt(6000.0 / 2500.0);
  int quiet = 0;
  for (std::size_t n = 2; n < a.size(); ++n) {
    quiet = std::fabs(a[n]) < 1e-6f ? quiet + 1 : 0;
    if (jumps && quiet == 40) own = std::polar(1.0, u(rng));
    if (n % 24 == 2) {
      h = 0;
      for (int i = 0; i < 24; ++i) h += std::polar(1.0 / std::sqrt(24.0), 6.283185307 * f[i] * static_cast<double>(n) / 12000.0 + ph[i]);
      h *= own;
    }
    out[n] = static_cast<float>(a[n] * h.real() - a[n - 2] * h.imag() + noise * g(rng));
  }
  return out;
}

morse::SynthConfig clean(double wpm, unsigned seed) {
  auto s = synth(wpm, 100, seed);
  s.toneHz = 1503;
  s.jitter = 0.07;
  s.passbandLowHz = s.passbandHighHz = 0;
  return s;
}

const std::string kGroups = "VVV DE KXWQA PLMNB OERTY CVHJK QWDFG ZXASL MIKPO HNBGV FDREW YTUIK AR";

const std::string kQso = "R TNX FER CALL UR RST 579 579 NAME IS HANS HANS QTH NR MUNICH HW CPY? BK";

}  // namespace

// At -6 dB in 2500 Hz the threshold decoder (decoders/morse) read 80 % of
// the characters wrong on this benchmark (tools/hfc_cw.cpp --bench).
TEST(cw_starts_at_a_known_speed) {
  // A marker's station coming back: keying from the first moment, at the
  // speed it was read at before. With that speed given, the first words are
  // read; the decoder still has the speed afterwards.
  auto s = synth(28, 3, 41);
  s.leadSeconds = 0.3;
  const std::string sent = "CQ DE DL1ABC DL1ABC K";
  const auto a = morse::synthesize(sent, s);
  hfc::CwConfig c;
  c.sampleRate = 12000;
  c.toneHz = 1500;
  hfc::CwDecoder d(c);
  d.presetSpeed(28);
  std::string text;
  for (std::size_t i = 0; i < a.samples.size(); i += 1200) {
    d.process(a.samples.data() + i, std::min<std::size_t>(1200, a.samples.size() - i));
    for (const auto& ch : d.take()) text += ch.text;
  }
  d.flush();
  for (const auto& ch : d.take()) text += ch.text;
  std::printf("    preset 28 WPM: %s (%.0f %% wrong), %.1f WPM\n", text.c_str(), 100 * errors(text, sent), d.status().wpm);
  CHECK(errors(text, sent) <= 0.1);
  CHECK(std::fabs(d.status().wpm - 28) < 4);
}

// White noise for `snrDb` in 2500 Hz against the synthesizer's tone.
void addNoise(std::vector<float>& a, double snrDb, unsigned seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0, 0.5 / std::sqrt(2.0) / std::pow(10.0, snrDb / 20.0) * std::sqrt(6000.0 / 2500.0));
  for (float& v : a) v += static_cast<float>(g(rng));
}

// A net's next station, after a pause (a lock closes, a decoder carried over
// to the next emission): a little off the last one's tone, and weak. Its
// first keying is a turn: the tone is found again from its first seconds.
// (Before, the decoder went on at the last station's tone.)
TEST(cw_finds_the_next_stations_tone_after_a_pause) {
  double worst = 0, sum = 0;
  for (unsigned seed = 1; seed <= 4; ++seed) {
    hfc::CwConfig c;
    c.sampleRate = 12000;
    c.toneHz = 1500;
    c.searchHz = 150;
    hfc::CwDecoder d(c);
    auto s = clean(22, seed);
    s.toneHz = 1500;
    s.leadSeconds = 0.5;
    std::vector<float> a = morse::synthesize("QLPA R 376 K", s).samples;
    addNoise(a, 10, seed);
    d.process(a.data(), a.size());
    d.pause();
    d.take();
    s = clean(20, seed + 50);
    s.toneHz = 1520;  // the next station, 20 Hz higher
    s.leadSeconds = 0.5;
    const std::string sent = "KXWQA PLMNB OERTY CVHJK QWDFG";
    std::vector<float> b = morse::synthesize(sent, s).samples;
    addNoise(b, -4, seed + 100);
    d.process(b.data(), b.size());
    d.pause();
    std::string got;
    for (const auto& ch : d.take()) got += ch.text;
    const double e = errors(got, sent);
    std::printf("    seed %u: %s (%.0f %% wrong), tone %.1f Hz\n", seed, got.c_str(), 100 * e, d.status().toneHz);
    worst = std::max(worst, e);
    sum += e;
  }
  CHECK(sum / 4 <= 0.12);
  CHECK(worst <= 0.3);
}

// A station, 5 to 8 s of silence, and the next station of the net on the same
// tone: in the silence, a turn found on noise must not take the decoder to
// the loudest noise within its search (with these cases it went 43 to 150 Hz
// off and stayed there, deaf, for the rest of the emission).
TEST(cw_stays_on_its_station_through_silence) {
  struct Case {
    double gap;
    unsigned seed;
  } cases[] = {{5.5, 1}, {5.5, 3}, {6.0, 4}, {6.0, 5}, {6.0, 9}, {8.0, 1}};
  auto plain = [](const std::string& text, double wpm, unsigned seed) {
    morse::SynthConfig s;
    s.sampleRate = 12000;
    s.wpm = wpm;
    s.jitter = 0.07;
    s.toneHz = 1500;
    s.snrDb = 100;
    s.leadSeconds = 0.02;
    s.tailSeconds = 0.02;
    s.seed = seed;
    return morse::synthesize(text, s).samples;
  };
  for (const Case& k : cases) {
    const std::string sent = "KXWQA PLMNB OERTY CVHJK";
    std::vector<float> a(6000, 0.0f);
    for (float v : plain("QLPA R 376 K", 22, k.seed)) a.push_back(static_cast<float>(std::pow(10.0, 3.0 / 20.0) * v));
    a.insert(a.end(), static_cast<std::size_t>(k.gap * 12000), 0.0f);
    const std::size_t again = a.size();
    for (float v : plain(sent, 20, k.seed + 50)) a.push_back(v);
    a.insert(a.end(), 12000, 0.0f);
    addNoise(a, -3, k.seed * 7 + static_cast<unsigned>(k.gap * 100));  // (the first station at 0 dB)
    hfc::CwConfig c;
    c.sampleRate = 12000;
    c.toneHz = 1500;
    c.searchHz = 150;
    hfc::CwDecoder d(c);
    std::string got;
    auto take = [&] {
      for (const auto& ch : d.take())
        if (ch.time * 12000 > static_cast<double>(again)) got += ch.text;
    };
    for (std::size_t i = 0; i < a.size(); i += 1200) {
      d.process(a.data() + i, std::min<std::size_t>(1200, a.size() - i));
      take();
    }
    d.flush();
    take();
    const double e = errors(got, sent);
    std::printf("    %.1f s of silence, seed %u: %s (%.0f %% wrong), tone %.1f Hz\n", k.gap, k.seed, got.c_str(), 100 * e, d.status().toneHz);
    CHECK(std::fabs(d.status().toneHz - 1500) < 3);
    CHECK(e <= 0.25);
  }
}

TEST(cw_reads_weak_morse) {
  const auto r = morse::synthesize(kQso, synth(20, -6, 3));
  const std::string got = decode(r.samples);
  std::printf("    -6 dB: %s\n", got.c_str());
  CHECK(errors(got, kQso) <= 0.05);
}

TEST(cw_follows_fading) {
  auto s = synth(20, 10, 4);
  s.qsbDepthDb = 10;
  s.qsbHz = 0.25;
  const auto r = morse::synthesize(kQso, s);
  const std::string got = decode(r.samples);
  std::printf("    10 dB fading: %s\n", got.c_str());
  CHECK(errors(got, kQso) <= 0.05);
}

TEST(cw_learns_slow_fast_and_hand_sent_timing) {
  const std::string text = "CQ CQ CQ DE DL1ABC DL1ABC PSE K";
  for (double wpm : {12.0, 40.0}) {
    const auto r = morse::synthesize(text, synth(wpm, 0, 5));
    hfc::CwStatus st;
    const std::string got = decode(r.samples, 1500, &st);
    std::printf("    %g WPM: %s (measured %.1f WPM)\n", wpm, got.c_str(), st.wpm);
    CHECK(errors(got, text) <= 0.075);  // (a letter of the noise after the end, and its space)
    CHECK_NEAR(st.wpm, wpm, 0.15 * wpm);
  }
  auto s = synth(18, 0, 6);
  s.jitter = 0.15;
  s.dahRatio = 3.5;  // long dashes, uneven spaces
  const auto r = morse::synthesize(kQso, s);
  const std::string got = decode(r.samples);
  std::printf("    hand sent: %s\n", got.c_str());
  CHECK(errors(got, kQso) <= 0.06);
}

// A sender whose words are four or five units apart, not seven, as many send
// ("VVVUCTA5UCTA5UCTA5DERMPRMPQSA?K" was read on a user's receiver): the two
// lengths of its spaces are learnt. A hand whose letters come at any distance
// keeps its words whole.
TEST(cw_learns_a_senders_short_word_spaces) {
  const std::string text = "VVV UCTA5 UCTA5 UCTA5 DE RMP RMP QSA ? K RMW2 DE RAL2 FW9 K UCTA5 NR 23 GR 45 1830 34125 77812 90341 22876 K";
  // Tokens with their patterns, keyed here: letters 3 units apart, words `between`.
  auto keyed = [](const std::string& s, double between, double uneven, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<double> g(0, 1);
    const double unit = 1.2 / 20 * 12000;
    std::vector<std::pair<bool, double>> parts = {{false, 6000}};
    for (const auto& t : morse::tokenize(s)) {
      if (t.text == " ") {
        parts.back().second = between * unit * (1 + 0.06 * g(rng));
        continue;
      }
      for (const char c : t.pattern) {
        parts.emplace_back(true, (c == '-' ? 3 : 1) * unit * (1 + 0.06 * g(rng)));
        parts.emplace_back(false, unit * (1 + 0.06 * g(rng)));
      }
      parts.back().second = 3 * unit * std::exp(uneven * g(rng));
    }
    parts.emplace_back(false, 12000);
    std::vector<float> a;
    double level = 0;
    for (const auto& [on, length] : parts)
      for (int i = 0; i < static_cast<int>(length); ++i) {
        level += (static_cast<double>(on) - level) * 0.03;
        a.push_back(static_cast<float>(0.3 * level * std::sin(6.283185307 * 1500 * static_cast<double>(a.size()) / 12000) + 0.02 * g(rng)));
      }
    return a;
  };
  for (const double between : {4.2, 5.0, 7.0}) {
    const std::string got = decode(keyed(text, between, 0.06, 3));
    std::printf("    words %.1f units apart: %s\n", between, got.c_str());
    CHECK(errors(got, text) <= 0.02);
  }
  const std::string got = decode(keyed(text, 7.0, 0.22, 4));
  std::printf("    an uneven hand: %s\n", got.c_str());
  CHECK(errors(got, text) <= 0.08);
}

// F1A: key down on one tone, key up on another 200 Hz away (as at 4538 kHz
// on a user's recording, five-figure groups). Both emissions' decoders read
// it; the key-up one says its tone is the key-up tone.
TEST(cw_splits_words_run_together_but_not_plain_ones) {
  // Contest calls sent without spaces are read as words; plain words that only
  // begin or end like a word of traffic (GE, SO, OM, AR...) stay whole.
  const std::string plain = "SIGNAL SOUTH KOMANDOWANIEM KARTY SNEGE TODAY GALES CALLS";
  const std::string whole = decode(morse::synthesize(plain, synth(20, 15, 5)).samples);
  std::printf("    %s\n", whole.c_str());
  CHECK(errors(whole, plain) == 0);
  const std::string calls = decode(morse::synthesize("CQCQDEOS5Z TESTRN4HABRN4HAB TNXAGN STEST RMEVRPT", synth(25, 15, 6)).samples);
  std::printf("    %s\n", calls.c_str());
  CHECK(errors(calls, "CQ CQ DE OS5Z TEST RN4HAB RN4HAB TNX AGN S TEST RMEV RPT") == 0);
}

TEST(cw_reads_morse_sent_by_frequency_shift) {
  const std::string text = "VVV DE RJH45 QTC 5 43524 01135 98473 88463 35641 AR";
  auto s = synth(17, 100, 7);
  s.passbandLowHz = s.passbandHighHz = 0;
  s.toneHz = 1500;
  const auto clean = morse::synthesize(text, s);
  // The keying from the clean tone; the key-up tone takes the rest.
  std::vector<float> env(clean.samples.size());
  double e = 0;
  for (std::size_t i = 0; i < env.size(); ++i) {
    e += 0.02 * (std::fabs(clean.samples[i]) * 1.5708 / 0.5 - e);
    env[i] = static_cast<float>(std::clamp(e, 0.0, 1.0));
  }
  std::mt19937 rng(7);
  std::normal_distribution<float> n(0.0f, 0.25f);
  std::vector<float> audio(clean.samples.size());
  const double lead = 2.0 * 12000;
  for (std::size_t i = 0; i < audio.size(); ++i) {
    const double t = static_cast<double>(i) / 12000.0;
    const float up = i < lead ? 0.0f : 1.0f - env[i];
    audio[i] = clean.samples[i] + static_cast<float>(0.5 * up * std::sin(2 * 3.14159265358979 * 1300.0 * t)) + n(rng);
  }
  hfc::CwStatus down, up;
  const std::string a = decode(audio, 1500, &down);
  const std::string b = decode(audio, 1300, &up);
  std::printf("    key-down tone's emission: %s\n    key-up tone's emission: %s\n", a.c_str(), b.c_str());
  std::printf("    down: tone %.1f fsk %d keyup %d partner %.1f; up: tone %.1f fsk %d keyup %d partner %.1f\n", down.toneHz,
              down.fsk, down.ownToneIsSpace, down.partnerHz, up.toneHz, up.fsk, up.ownToneIsSpace, up.partnerHz);
  CHECK(down.fsk && !down.ownToneIsSpace);
  CHECK(up.fsk && up.ownToneIsSpace);
  CHECK(errors(a, text) <= 0.05);
  CHECK(errors(b, text) <= 0.10);  // (the key-up side may misread its first characters, before the pair is known)
}

TEST(cw_follows_a_weak_carrier_through_its_fades) {
  // Letter groups (no words to help) through a path whose strength and phase
  // change within a character now and then, on average 3 dB under the noise
  // in 2500 Hz. The carrier followed from mark to mark tells a fading mark
  // from a space; by strength alone, half of it was misread.
  double all = 0;
  for (unsigned seed = 1; seed <= 4; ++seed) {
    const std::string got = decode(overTheAir(morse::synthesize(kGroups, clean(20, seed)).samples, 0.3, -3, 70 + seed));
    const double e = errors(got, kGroups);
    std::printf("    %.0f %% wrong: %s\n", 100 * e, got.c_str());
    all += e / 4;
  }
  CHECK(all < 0.22);
}

TEST(cw_reads_a_sender_whose_phase_jumps_by_its_strength) {
  // An oscillator keyed itself starts each mark at a phase of its own: the
  // marks around say nothing of it, and must not be used.
  double all = 0;
  for (unsigned seed = 1; seed <= 4; ++seed)
    all += errors(decode(overTheAir(morse::synthesize(kGroups, clean(18, seed)).samples, 0.05, 2, 90 + seed, true)), kGroups) / 4;
  std::printf("    %.0f %% wrong\n", 100 * all);
  CHECK(all < 0.2);
}

TEST(cw_reads_the_cyrillic_letters) {
  // Sha, Che, Yu and Ya have codes no Latin letter has; the others are read
  // as the Latin letter with their code (a Russian net on a user's recording
  // of 2026-11-17: "SLU*AJ" was "listen", "*EGO" "what").
  const std::string sent = "PRIWET TOL\xD0\xAF DE LA3 = SLU\xD0\xA8" "AJ \xD0\xA7" "EGO SPRA\xD0\xA8IWAET = PI\xD0\xA8U L\xD0\xAE" "BL\xD0\xAE K";
  const std::string got = decode(morse::synthesize(sent, synth(24, 8, 5)).samples, 1500);
  std::printf("    %s\n", got.c_str());
  CHECK(errors(got, sent) < 0.05);
}

TEST(cw_knows_whether_the_keying_is_morse_at_all) {
  hfc::CwStatus st;
  // Morse, weak and in letter groups: for it.
  decode(overTheAir(morse::synthesize(kGroups, clean(20, 3)).samples, 0.2, -4, 33), 1500, &st);
  std::printf("    weak letter groups: %.0f\n", st.morse);
  CHECK(st.morse > 20 && st.bothMarks);
  // A tone keyed by random bits (a data signal's), and a carrier in fast
  // fading: against it.
  std::mt19937 rng(8);
  std::normal_distribution<double> g(0, 1);
  std::vector<float> data(12000 * 40), carrier(data.size());
  bool bit = false;
  for (std::size_t i = 0; i < data.size(); ++i) {
    if (i % 400 == 0) bit = rng() % 2;  // 30 Bd
    const float tone = static_cast<float>(std::sin(6.283185307 * 1500 * static_cast<double>(i) / 12000.0));
    data[i] = (bit ? 0.5f * tone : 0.0f) + static_cast<float>(0.2 * g(rng));
    carrier[i] = 0.5f * tone;
  }
  decode(data, 1500, &st);
  std::printf("    random bits: %.0f\n", st.morse);
  CHECK(st.morse < 0);
  decode(overTheAir(carrier, 2.0, 3, 12), 1500, &st);
  std::printf("    a fading carrier: %.0f\n", st.morse);
  CHECK(st.morse < 10);
  // A line keyed the same way again and again (an idle modem's): not Morse.
  for (std::size_t i = 0; i < data.size(); ++i)
    data[i] = (i % 1120 < 840 ? carrier[i] : 0.0f) + static_cast<float>(0.1 * g(rng));
  decode(data, 1500, &st);
  std::printf("    the same mark over and over: %.0f%s\n", st.morse, st.bothMarks ? "" : ", one kind only");
  CHECK(!(st.morse > 20 && st.bothMarks));
  // A data signal's idling (1010...), one of its tones: dots without end. Some
  // are read as text, not all of them, and they speak against Morse.
  for (std::size_t i = 0; i < data.size(); ++i)
    data[i] = (i / 333 % 2 ? 0.5f * static_cast<float>(std::sin(6.283185307 * 1500 * static_cast<double>(i) / 12000.0)) : 0.0f) + static_cast<float>(0.1 * g(rng));
  const std::string dots = decode(data, 1500, &st);
  std::printf("    dots without end: %.0f, '%s'\n", st.morse, dots.c_str());
  CHECK(dots.size() < 24 && st.morse < -15);
}

TEST(cw_reads_nothing_from_noise) {
  auto s = synth(20, -40, 8);  // no signal to speak of
  const auto r = morse::synthesize(kQso, s);
  const std::string got = decode(r.samples);
  std::printf("    noise: '%s'\n", got.c_str());
  CHECK(got.size() <= 2);
}

// Key clicks and sidebands of a station 85 Hz away, 20 dB weaker (a user's
// recording at 3528.13 kHz, decoded as "E I E S" before): not a station.
TEST(cw_knows_a_stations_shadow) {
  auto s = synth(28, 100, 9);
  s.passbandLowHz = s.passbandHighHz = 0;
  s.toneHz = 1415;
  const auto strong = morse::synthesize(kQso, s);
  s.toneHz = 1500;
  const auto copy = morse::synthesize(kQso, s);
  std::mt19937 rng(9);
  std::normal_distribution<float> n(0.0f, 0.02f);
  std::vector<float> audio(strong.samples.size());
  for (std::size_t i = 0; i < audio.size(); ++i) audio[i] = strong.samples[i] + 0.1f * copy.samples[i] + n(rng);
  hfc::CwStatus st;
  decode(audio, 1500, &st);
  CHECK(st.shadow);
}

