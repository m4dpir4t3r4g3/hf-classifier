// CwDecoder: Morse (CW) from the audio of one emission, by maximum
// likelihood instead of a threshold.
//
// The old way (decoders/morse, as in most decoders) decides key down or up
// at every instant against a threshold and then times the pieces; a fade or a
// burst of noise breaks a dash into dots or joins two dots, and a wrong
// decision is never revisited. Here nothing is decided early:
//
//   audio -> mixed to 0 Hz at the emission's tone -> 1 kHz complex baseband
//     -> a low-pass matched to the keying speed (about 0.75 / dot length),
//        per tone -> its power every 5 ms (a "frame")
//   levels: the noise and keyed powers, fitted to the frames around the one
//     being decided (2 s before, 1.5 s after) as a mixture of an exponential
//     (noise) and a Rician (noise plus the keyed carrier); so fading is
//     followed, and each frame gets a log-likelihood ratio of key down to key
//     up, exact for a carrier in Gaussian noise
//   the carrier: a sender's oscillator mostly runs on between its marks, and
//     the path turns strength and phase slowly: both are followed through the
//     marks on either side of a frame (a Kalman filter forward and one
//     backward), and the frame is judged against what they predict there and
//     how sure that is. A mark in a fade is then expected weak, where against
//     the usual strength it was taken for a space; noise of the wrong phase is
//     no mark. Of a sender whose phase starts anywhere at each mark, only the
//     strength is used
//   decoding: a segmental Viterbi search over every way of cutting the
//     frames into marks (dots, dashes, a held carrier) and spaces (between
//     elements, characters and words, or a pause), scoring each piece by its
//     frames' evidence and how well its length fits the sender's timing,
//     constrained to the Morse alphabet (a path walks the code tree, so it
//     only reads characters that exist, weighted by how often they are sent);
//   the best path is read 2 s behind the frame being decided, when the
//     paths have long merged; characters come out about 4 s after they were
//     sent.
//
// The timing (dot, dash, the three spaces, in frames) is learnt from the
// decoded path, so hand-sent Morse with long dashes or short spaces is
// followed. The speed is found first, and again when another station takes
// over the frequency, as the one of some twenty at which the last seconds fit
// best as Morse, over every way of cutting them into marks and spaces
// (measured from marks cut out one by one, it came out too fast in noise: a
// station 7 dB under it was read as T, M and O).
//
// On synthetic letter groups through fading in which the phase wanders too
// (hfc_cw --weak, -12 to 0 dB in 2500 Hz): 35 % of the characters wrong,
// where 60 % were by strength alone; at -6 dB 25 % against 59 %.
//
// QSO turns: keying after a second without, seen in the frames ahead, may be
// another station (a contest's CQ and its answer). Decisions wait there until
// 3 s of it are known; its tone is found again (the strongest within
// searchHz), and its speed, through a filter open for any (one narrowed for a
// slow station smears a fast one's dots into dashes); one 1.25 times faster
// or slower that explains these seconds clearly better is taken at once.
//
// The alphabet is the Latin one, figures, punctuation and prosigns, and the
// four Cyrillic letters whose codes no Latin letter has (Sha, Che, Yu, Ya,
// in UTF-8): without them a Russian "listen" (SLUSHAJ) was "SLU*AJ", and
// cipher groups fell apart into O, M and T.
//
// Morse sent by frequency shift (F1A: one tone for key down, another for key
// up, as some military and naval stations send it): a second keyed tone 60 to
// 450 Hz away whose power falls when the first one's rises is taken as the
// other half; each frame's evidence is then both tones' (3 dB more, and a
// fade of both cancels). The tone that holds through the word spaces is the
// key-up one. When the emission's own tone is the key-up tone, the decoder
// says so (status().ownToneIsSpace): the emission of the key-down tone reads
// the same text.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace hfc {

struct CwConfig {
  double sampleRate = 12000.0;
  double toneHz = 1500.0;   // the emission's tone in the audio
  double searchHz = 60.0;   // the keyed tone may be this far from it
  double minWpm = 5.0;
  double maxWpm = 60.0;
  bool fsk = true;          // look for Morse sent by frequency shift
};

struct CwChar {
  std::string text;      // "A", "<SK>", " " (a word space), "*" (no character)
  float confidence = 0;  // 0..1
  double time = 0;       // stream seconds at its end
  float wpm = 0;
};

struct CwStatus {
  double toneHz = 0;      // the key-down tone, in the audio (0: none found yet)
  double spaceToneHz = 0; // Morse by frequency shift: the key-up tone, else 0
  bool fsk = false;
  bool ownToneIsSpace = false;
  // Morse by frequency shift, its key-down tone keyed with Morse's timing
  // (two tones of random data alternate too, with runs of 1, 2, 3... units).
  bool fskMorseTiming = false;
  // Keyed in step with a station at least 6 dB stronger 60 to 450 Hz away:
  // its key clicks or sidebands, not a station of its own.
  bool shadow = false;
  double partnerHz = 0;   // a second keyed tone 60 to 450 Hz away, in the audio (0: none)
  double wpm = 0;
  double snrDb = 0;       // keyed power over the noise, in the detection band
  bool signal = false;    // a keyed tone is there now
  std::uint64_t chars = 0;
  // Of the characters read so far: the share whose marks and spaces had the
  // lengths Morse gives them (dots a third of dashes, and so on), 0..1.
  double timingFit = 0;
  // Whether the keying is Morse at all, whatever it says: how much better its
  // marks and spaces fit Morse's timing than random data's or none (natural
  // logarithm of the likelihoods' ratio, added up over the stretch: about 3 a
  // second of clear Morse; below 0: something else), and whether dots and
  // dashes, spaces inside characters and between them, all occur (a line
  // keyed the same way again and again has the timing, but not these).
  double morse = 0;
  double perMark = 0;  // ... of that, each mark's share (clear Morse: 0.4 to 1.2)
  // ... what the last 12 s added to it: 5 to 35 while a station is read, also
  // one too weak for a spectrum to show, under 5 in a pause.
  double lately = 0;
  // The looks at it so far (one in some 2 s), and what the last one added.
  std::uint64_t looks = 0;
  double lastLook = 0;
  // Stream seconds at the end of the last character read (0: none yet).
  double readTo = 0;
  bool bothMarks = false;
};

class CwDecoder {
 public:
  explicit CwDecoder(const CwConfig& config = CwConfig());
  ~CwDecoder();
  CwDecoder(const CwDecoder&) = delete;
  CwDecoder& operator=(const CwDecoder&) = delete;

  void process(const float* audio, std::size_t n);
  // Decides everything still pending (the end of the stream).
  void flush();
  // The emission paused: decides what is pending, keeps the tone, the levels
  // and the timing learnt, and starts over at the next audio.
  void pause();
  // The emission's tone moved by `shiftHz` in the audio (a new channel was
  // centred on it); called after pause().
  void retune(double shiftHz);
  // The station's tone is expected `offsetHz` from the configured tone (a
  // lock's channel stays where it is; the detector has the station there):
  // before a tone is found, the search is centred there; a tone found is
  // moved there. Called after pause(), or before any audio.
  void expectTone(double offsetHz);
  // How far from its tone the next station is looked for from now on, at most
  // the configured searchHz (on top of a modem a wide search finds the
  // modem's own fluctuations).
  void limitSearch(double hz);
  // The sender's speed known beforehand (a marker's station, as learnt
  // before): decoding starts at once with it instead of measuring it from
  // the first seconds; a different speed is still followed. Before any
  // audio; 0 does nothing.
  void presetSpeed(double wpm);

  // Characters decided since the last call.
  std::vector<CwChar> take();
  CwStatus status() const;
  double streamSeconds() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace hfc
