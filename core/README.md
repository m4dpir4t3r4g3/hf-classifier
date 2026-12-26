# core: the connection to SDRconnect, detection and decoding

Portable C++17. The connection needs nothing beyond the standard library
and the platform's sockets (Winsock 2 on Windows); the signal processing
uses KISS FFT and ft8_lib (`third_party/`) and the decoders copied from the
SDRuno plugin repositories (`decoders/`).

| File | What it is |
|---|---|
| `net` | Blocking TCP client and listener |
| `codec` | SHA-1 and Base64, for the WebSocket handshake |
| `websocket` | WebSocket (RFC 6455) client and server side: handshake, framing, fragments, ping/pong, close; a keepalive (a ping after so long quiet, the connection given up after so long silent). No extensions, no TLS |
| `json` | Reader for flat JSON objects (SDRconnect's messages), writer for any JSON (SigMF metadata, reports) |
| `sdrconnect` | The API's names: event types, properties, binary payload types, message encoding |
| `client` | `sdrconnect::Client`: connection (with the keepalive: a ping after 5 s quiet, given up after 30 s silent), property cache, `query`/`setAndConfirm`, IQ/audio/spectrum of the primary and secondary device |
| `iq_clock` | Sample numbering, UTC estimate and gap detection for an IQ stream without timestamps |
| `sigmf` | SigMF writer (ci16_le or cf32_le, captures, annotations) and reader (ci16_le, cf32_le, ci8, cu8) |
| `dsp` | FFT (KISS FFT, sizes of factors 2, 3, 5) and an oscillator |
| `channelizer` | One overlap-save FFT for the wideband spectrum and any number of 12 kHz channels |
| `detector` | Noise floor, CFAR, segments, and the emission tracker (start, end, band, SNR, duty, drift) |
| `ftx_decoder` | FT8 / FT4 decoding of one UTC slot with ft8_lib |
| `decoder_host` | A channel per emission, turned into USB audio, fed to the decoders that fit its bandwidth; quality gates; FT8/FT4 sub-bands |
| `pipeline` | Channelizer + detector + decoder host, sample numbering to UTC, retunes, a reduced waterfall; taps (a channel of its own, for a recording) |
| `store` | The SQLite log: sessions, emissions, decodes; queries, and all of it for an export, a part at a time (CSV, JSON, or rows for the window's Excel file) |
| `web_server` | HTTP/1.1 and WebSocket server for the local UI (127.0.0.1, Host and Origin checked) |

## From IQ to emissions and decodes

```
IQ (int16, any SDRconnect rate) -> Channelizer: FFT of N = rate / 15.6 Hz (31 Hz above 2.6 MS/s), 50 % overlap
   |-> Hann power spectrum per hop -> Detector: frames of 0.128 s -> noise floor -> CFAR (+7 dB), weak wide regions,
   |                                  the slow layer's accepted regions (frames averaged over ~1 s: steady, sharp-edged)
   |                                  -> segments -> tracker (overlapping, or starting together and close: one emission)
   |                                  -> emissions (confirmed after 3 frames, ended after 3 s unseen)
   `-> 12 kHz channels -> DecoderHost: one per emission -> USB audio -> candidate decoders -> quality gate -> decodes
                                       one per FT8/FT4 sub-band -> UTC slots -> ft8_lib (worker thread) -> decodes
```

Channels are exact: every SDRconnect rate gives integer K = N * 12000 / rate,
so a channel comes out at exactly 12000 S/s, centred to within a millihertz,
with continuous phase across FFT blocks (tested at 62.5 kS/s to 10 MS/s).

The channelizer keeps the FFT spectra of the last 0.75 s (at most 64 MB:
0.75 s up to 2 MS/s, about 0.3 s at 10 MS/s), and a channel added now can be
run over them as if it had existed then (`replay`). A session starts once
the detector has confirmed its emission, three 128 ms frames after it
began; its decoders are given the 0.75 s before as well, so the preamble of
a 3G or 4G ALE burst (its first 120 to 240 ms, without which the burst
cannot be found) and the first characters of a transmission are not lost.
Without it, isolated 3G and 4G bursts were never decoded. The feature meter
still starts at the emission's start.

A tap (`Pipeline::addTap`) is a channel of its own outside the decoder
host, replayed from the same history: the automatic recording of one
emission (`app/auto_recorder`). It ends by itself (a call with no
samples) when the sample rate or the centre changes and at the end of the
input. Input from 12 kS/s up is processed (a recording of one emission is
12 kS/s; below 24 kS/s the channel wraps around the band, which matters
only for a wide emission at its edge).

The detector groups emissions that start within 0.4 s of each other, less
than 1.1 kHz apart and within 10 dB in SNR: the tones of an FSK or MFSK
signal and the carriers of a multi-carrier modem become one emission (not
in the FT8/FT4 sub-bands, where every station starts with the slot). It
measures the occupied bandwidth as the band holding 99 % of the emission's
power (summed over its life; ITU-R SM.328), which the decoder host uses: the
detected band of a strong signal includes window skirts and key clicks.

A modem only a few dB above the noise (a 2400 Bd serial-tone modem, say)
has most of its bins under the 7 dB threshold in any one frame, and its
fragments came and went as separate emissions (in the test, five
overlapping ones adding up to 33 s for a 10 s modem). So the detector also
takes the running median of each frame over 180 Hz: a region at least
600 Hz wide where it stands 3 dB above the floor is one segment, taking in
the threshold's segments inside it. A median, unlike a mean, stays low
between separate narrow signals: six carriers 150 Hz apart stay six. Not in
the FT8/FT4 sub-bands, and not where a segment inside peaks 15 dB above the
floor: a strong signal's segments are right as they are, and the keying
sidebands of a strong 850 Hz FSK signal would otherwise join one of its
tones and pull its centre.

On the air that is not enough. A modem 4 to 8 dB above the noise, with
fading and the notches of multipath moving across it, came out in pieces:
STANAG 4285 on the user's recordings of 2026-11-29 made 5 to 46 emissions per
transmission. So the detector also keeps a **slow layer**:
- the frames averaged over about 1 s, with its own floor (as above);
- in it, the same wide regions, with gaps up to 300 Hz bridged (multipath
  notches).

A region is accepted when, for 2.5 s in a row:
- its power is steady from frame to frame: over its last 3 s of frames, the
  median change from one frame to the next is at most 1 dB, and none is
  below a quarter of their median;
- its edges stand 3 dB above the 150 to 450 Hz just outside each side.

From then on it is one segment in every frame while the slow layer shows it
(and for 3 s after, through a deep fade), taking in the frames' segments
mostly inside it. Regions that the slow layer now shows as one (a notch had
split one, or pieces were accepted on their own) become one.

What is left out:
- speech: it changes by about 4 dB from one 128 ms frame to the next and
  pauses (a modem, even a fading one, by 0.4 to 0.6 dB; its fades are slow);
- Morse: it is keyed;
- a hump of noise: it has no edges;
- a region with a line 10 dB above its level (a carrier, a Morse station,
  the tones of FSK): the frames have it right;
- the FT8/FT4 sub-bands.

Measured on the user's 88 recordings:
- on the busy 40 m voice recording and the contest Morse ones, nothing was
  accepted;
- the regions accepted elsewhere (41 recordings, median 2.5 kHz wide) are
  mostly serial modems 2.4 to 2.7 kHz wide; the rest are steady wide signals
  with sharp edges (FSK, LF stations, plateaus up to 11 kHz, a steady voice
  signal on 80 m, still recognised as voice);
- STANAG 4285 transmissions (14 labelled) went from 17 pieces each to 6 on
  average, 9 of them to one;
- every decode stayed the same (see the changelog).
A region is accepted about 5 s after the signal starts (3 s of frames, then
2.5 s steady): the pieces of those first seconds that end before then stay
separate emissions. The slow layer costs about 2 % of one core at 2 MS/s.

**Wide signals** (`core/include/hfc/wide_signal.hpp`, `WideSignalFinder`;
measured in `docs/RESEARCH.md`, section 3.8). A signal wider than about
8 kHz is its own noise floor, which is taken from every 8 kHz: an
over-the-horizon radar, a DRM broadcast or a wideband modem came out as
hundreds of short emissions, the random peaks of it. What gives them away is
that they repeat themselves over their whole width at once. From the
Channelizer's block spectra, each with those 1, 2, ... hops before, averaged
over 2 s, every 2 kHz sub-band's correlation with itself 8 to 122 ms before:
0.02 for noise, signal / (signal + noise) at a radar's period, so that one is
found far below the noise. The band's slices, folded over the period, tell
the kinds apart: a sweep reaches each slice a little later (Radar); the
guard interval and the symbol of a DRM mode (DRM); the same known symbols in
every slice at one moment, at constant power (Wideband data). Blocks of
9 kHz and more, flat, steady and sharply ended, that repeat too little stay
without a name. The detector takes the floor under such a signal from
either side of it and follows it as one emission; another signal in it has
to stand 3 dB further out of it than out of the noise. What began as pieces
of it ends as part of it (`merged_into`); a radar is held through pauses of
up to 60 s.

**Serial modems by their frames**: in the same correlations, a band of 1 to
3.6 kHz that, with no bin counted more than the usual one, repeats after
66.67 (MIL-STD-188-110A), 93.33 (not identified), 106.67 (STANAG 4285),
119.58 (STANAG 4539) or 120 ms (MIL-STD-188-110D's 3 kHz waveforms) at least
twice as strongly as after any other time is such a modem: idle or sending,
and also where only a few of its lines stand out of the noise (each was an
emission of its own, and read as Morse). It is one emission, its band the
cells of 125 Hz that repeat so; modems side by side are told apart by their
phases. A line 20 dB above it stays apart. On the user's 28 recordings of
2026-12-11, 126 modems with STANAG 4285's frame: followed as one emission 95
> 124, named by their known symbols 88 > 113. Of what stands out of the
noise in a frame, a burst that overlaps a modem's edge by less than half of
itself stays whole (a 3G ALE call beside a STANAG 4285, cut at its edge, was
decoded 400 Hz off its middle: not at all). A modem's emission holds through
its fades what lies mostly in its band, nothing else. Its session is set on
the middle of the modem's band; while undecided, it starts over there when
the band, seen whole later, has its middle 130 Hz or more away (twice; a
restart takes over no narrow session). Its band measured as no known
modulation, it is measured again, up to three times. Both only where its
99 % band is 1 kHz or more: a Morse beacon whose dots repeat every 120 ms
is found as a modem with its key clicks, and its session, which decodes the
beacon, stays where it is.

A very strong modem casts **shadows**: its skirts, and copies of it that the
receiver makes elsewhere in the band, repeat after its frame as it does. One
23 dB and more weaker (right beside it: 12 dB) that turns by the same phase
in a frame, or 27 dB weaker that agrees with it bin by bin when moved
(`copyOf`), is no modem of its own. One whose band comes out too wide for a
modem, of one phase all over, is cut nearer to its body, not in two.

**Voices** (`core/include/hfc/voice_finder.hpp`, `VoiceFinder`; measured in
`docs/RESEARCH.md`, section 3.10) are found in the whole band's spectra by
their dials: the one frequency that the harmonics of a voice are whole
multiples of its pitch away from, whatever the pitch. It gives the dial to
some 10 Hz, the sideband (both: AM), and from the line on the dial the
designator (over -9 dB of the voice's peaks H3E, over -32 dB R3E, else J3E;
J3E always in the amateur bands and on an interference comb). The detector
follows each as one emission through its pauses (20 s), with what is left of
its other sideband. No session runs on it. A window or marker with "Voice
USB", "Voice LSB" or "Voice AM" as wide as one voice decides by itself: its
band is one emission, its dial the window's edge; a wider one ("Voice LSB"
over 3600 to 3800 kHz) makes the finder prefer that side there.

**Telegraphs** (`core/include/hfc/telegraph.hpp`, `TelegraphMeter`): every
session up to 1.7 kHz wide asks whether its signal is two tones keyed in turn
(F1B) and at what rate, 33 to 210 Bd. Once sure (2 s when clear, else 6 s)
the host has the detector follow both tones as one emission, starts its
decoders over on their middle (RTTY and the 4:3 code at that rate and
shift; SITOR-B and DSC at 100 Bd on 170 Hz) with the last 6.5 s of audio,
and labels it "F1B", with rate, shift and whether it idles or sends, until a
decoder reads it. Meanwhile no Morse, PSK or time-signal decoder may pass
on it.

**2G ALE** (`core/include/hfc/ale_finder.hpp`, `AleFinder`): a call's eight
tones, 250 Hz apart and 125 Hz wide, are eight equal teeth in 2 s of the
detector's frames (each bin's median), with a gap half way between any two.
The second weakest tooth has to stand 1.3 dB over the second strongest gap
four looks in a row (two on the dial of a call in the last 15 minutes), with
no teeth beyond the eight, each tooth as wide as a tone, the dial still. (A
radar's lines every 250 Hz, a chord on the 41 m band, FT8 stations side by
side and the fading fringes of a wide signal passed without these.) The
detector follows the call as one emission, with its dial; its session has the
2G decoder only, on the middle of the tones, from up to 6.5 s before. A call of
8 s and more nothing is read of is labelled "ALE 2G" with its dial when it
ends. It costs 0.2 to 0.7 % of a core at 125 kS/s.

**Hum**: lines at multiples of 100 Hz (or 50) either side of a strong
carrier, on both sides at once, start no emissions (`Detector::findHum`).
Not about a telegraph, whose keying makes lines like those when it idles.

The noise is measured where no wide signal is. On the program's own
recordings (12 kS/s, of which 10 kHz are recorded) the empty edges are left
out too (`Pipeline::build`): with two modems' bands left out, those edges,
50 dB under the noise, were much of the rest, and the floor came out tens of
dB too high. A frame counts for no less than -10 dB in an emission's mean
SNR (`kAtFloorDb`: a broad signal can be at the noise or under it).

The decoder host's candidates, by occupied bandwidth B:

| B | Decoders tried | Believed when |
|---|---|---|
| <= 700 Hz | CW (`CwDecoder`, below) | over the last 32 characters >= 8, <= 25 % undecodable, mean confidence >= 0.6, >= 5 different, <= 50 % of E I S H T 5, no character more than 60 % (as for every character decoder); and plausible text (below), with up to 80 % of E I S H T 5 when its words are plausible (a contest exchange is mostly "5NN", "TU", "E" and "T"). Or, whatever it says, when the keying itself is Morse's (`CwStatus::morse`, below: 20 or more, and 0.23 or more for each mark; 80 and 0.3 under 9 and over 45 WPM) and the other limits hold (confidence >= 0.4): Russian, letter groups, weak stations with misread characters. Or, on an emission measured as a keyed tone (OOK), confident Morse of short words as people's are; or Morse sent by frequency shift with Morse's timing. Never when the keying speaks against Morse (-15 or less). Neither beside a 4:3 code detector (a measured FSK signal, whose alternating tones, T-600's, the decoder can take for Morse sent by frequency shift): there only plausible text. The decision and the text read so far carry over to the next emission at the frequency (below). Up to 700 Hz because the measured band of a strong, hard-keyed tone (key clicks, a receiver's AGC) is often that wide; and for an emission detected at most 150 Hz wide whose 99 % band is up to 1600 Hz (summed over the emission's life: a moment of key clicks at its start left one at 1078 Hz; narrow emissions on a voice band, most of them inside voice signals, are detected wider, and their band takes in the voice). Measured as a keyed tone, the emission's PSK decoders are dropped (they cannot read one). When the sessions are full, a Morse decoder alone (*What the processing goes to*) |
| <= 250 Hz | PSK31, PSK63 (PSK125 from 100 Hz), and QPSK at the same rates | >= 8 characters while its squelch is open, <= 10 % unprintable, decoder quality >= 0.5 (QPSK: squelch and quality 0.25, see below), and plausible text |
| 250 .. 800 Hz | PSK250, QPSK250 | as PSK above |
| 500 .. 1250 Hz | PSK500, QPSK500 | as PSK above |
| a measured single-carrier PSK signal at 31.25, 62.5, 125, 250 or 500 Bd (within 3 %) | BPSK and QPSK at that rate, whatever the bandwidth (the measured band of a PSK signal varies a lot with its level); added after 3 s of audio | as PSK above |
| 200 .. 700 Hz | SITOR-B / NAVTEX, RTTY 45.45 Bd / 170 Hz | SITOR-B: >= 10 characters, <= 15 % unrecoverable after FEC, >= 4 different. RTTY: the same with <= 20 %, and plausible text |
| 200 .. 700 Hz | DSC (GMDSS digital selective calling, 100 Bd / 170 Hz) | a call whose phasing was found, with every symbol valid in one of its two copies and the error-check character right: believed at once |
| 350 .. 900 Hz | RTTY 50 Bd / 450 Hz | as RTTY above |
| any, on a frequency a list names for it | SITOR-B / NAVTEX, DSC, CW, PSK and QPSK, and RTTY at the rate and shift the list gives ("RTTY 50/450", "50 Bd 450 Hz"); see *Known frequencies* | as for each above |
| a measured 2-FSK signal, shift 60 .. 1100 Hz | RTTY at the measured shift (snapped to 85, 170, 200, 400, 425, 450, 500, 850 or 1000 Hz within 7 %) and rate (snapped to a common one within 3 %), and at 45.45, 50, 75 and 100 Bd; added after 3 s of audio, named e.g. "RTTY 75/850" | as RTTY above |
| 1300 .. 3600 Hz | ALE 2G, ALE 3G/4G | any frame passing Golay (2G) or CRC (3G/4G); a 3G/4G burst whose preamble was found but whose data failed its CRC is still reported, as "Deep WALE burst received intact, data encrypted (linking protection) or not to the standard" when every received coded bit lies on the code word decoded, else as "BW0 burst, data not decoded (too weak or damaged)" (see Limitations). A burst with BW1's preamble whose Walsh-coded data ends after 25 symbols is named STANAG 4538's BW5 (fast link set-up), after 16 or 24 by that length; their coding is not public, so they are named, not decoded (all 22 3G bursts in the user's recordings were of these kinds, none a 36-symbol BW1) |
| 1000 .. 3600 Hz, detected at most 4 kHz wide | Serial modem: STANAG 4285, 4529, 4539, MIL-STD-188-110A (recognised, not decoded) | the symbols the modem sends the same way every frame, found (below): reported as "STANAG 4285 recognised by its 80-symbol synchronisation sequence, every 106.7 ms (2400 Bd): score 1105 (317 times the median alignment's), carrier +40 Hz from the emission's centre; the traffic is not decoded" |
| 1100 .. 2200 Hz | Akula (recognised, not decoded) | a burst of 500 Bd on a 1000 Hz shift ending in the published end group (at most 2 of its 30 bits wrong) with the published sync group (at most 3 of 36 wrong) a whole number of 6-bit words before it. Reported as "burst with Akula's sync and end groups, 155 six-bit words between them; content encrypted, not shown" |
| a measured 2-FSK signal | "4:3 code" (a code recognised, nothing decoded): at 50 and 100 Bd, and at a measured 36, 75 or 150 Bd; not 100 Bd on 170 Hz (SITOR) | 45 of 60 consecutive 7-bit words with four bits of one kind and three of the other (chance: 27 %, about 40 % at the best alignment). Reported as "7-bit words of constant weight 4:3 (83 % of 60 in a row): the kind of code CIS-36-50 and CIS-50-50 (T-600), SITOR and several ARQ systems use; content not read". The rate and shift (the consistent modes) say which of them it can be |
| a window or marker with "Voice" only | Voice by pitch, pauses and changing spectrum (the pipeline's `VoiceFinder`, above, finds voices by itself; transcribed only on the operator's request, see below) | two 6 s windows of speech: voiced pitch (80 to 300 Hz) in 15 % of the frames or pauses in 10 %, a spectrum that changes 1.01 to 1.40 between 32 ms frames (data modems keep their shape, under 1.0; MFSK hops, 1.55 and more) and no tone holding 30 % of them (FSK). "Voice (LSB)" or "(USB)" from the sharp edge of the suppressed carrier, else "sideband not clear" (`core/include/hfc/voice.hpp`) |
| FT8/FT4 sub-band | FT8, FT4 | any message passing LDPC and CRC; at most 50 per slot. Each slot is decoded with 5.12 s of audio before it and 4.5 s after (FT4: 2.0 s each side), so signals are found from 6.7 s before to 7.8 s after the slot start this PC's clock gives (FT4: 2.5 s before to 4.7 s after); ft8_lib alone allows 1.6 s before and 3.1 s after. A PC without internet drifts, and the IQ arrives late: on the user's PC every signal came 2 to 6.4 s after the slot start by its clock, and none decoded without the margins. Results come 4.5 s (FT4: 2 s) after the slot's end |

**Morse** (`core/include/hfc/cw.hpp`): the emission's audio mixed to 0 Hz
at its tone, low-passed to about 0.75 / dot length, its power every 5 ms;
noise and keyed levels fitted around each 5 ms (2 s before, 1.5 s after) as
a mixture of an exponential and up to three Ricians (fading, stations
taking turns), and the level near each frame from the frames likely key
down within five units. Then **the carrier is followed**, strength and
phase: a sender's oscillator runs on between its marks (on the user's
recordings the phase goes on from mark to mark within 5 to 20 degrees, also
on a station 7 dB under the noise in 2500 Hz), and the path turns both
slowly. It is taken for a smooth complex Gaussian process (Matern 3/2, its
time constant 0.12 to 1.6 s as predicts best) seen through the frames
likely key down; a Kalman filter forward and one backward predict it at
each frame from the marks on either side (without the frames that share its
noise), and the frame's likelihood ratio of key down is that of a carrier so
predicted, with the prediction's own uncertainty, against noise. A mark in
a fade is expected weak there, not taken for a space; noise of the wrong
phase is no mark. Where the phase does not go on from mark to mark (an
oscillator keyed itself; measured, under 0.32 where 1 is exactly), or
explains the marks nearby worse than strength alone, strength alone counts.
From these a segmental Viterbi search over marks (dot, dash, a held carrier)
and spaces (in a character, between characters and words, a pause), each
scored by its frames and by how well its length fits the sender's timing
(learnt from the decoded path), through the Morse code tree weighted by
how often each character is sent. (The search keeps the best length of each
piece where many fit about as well; 1.5 is added to each piece's logarithm
for them, or three dots in a fade cost more than one dash.) The path is read
2 s behind. **The speed** is the one of 22 (5 to 60 WPM) at which the last
seconds fit best as Morse, their likelihood added up over every way of
cutting them into marks and spaces; until one fits clearly better than the
others and than noise, nothing is decided (up to 4 s), so the first
characters are read at the right speed, and later a speed 1.25 times faster
or slower takes over only where it explains the keying better. **A turn**
(keying after a second or more without, as when the other station of a
contact or the next station of a net begins, and the first keying after a
pause, `CwDecoder::pause`) is checked from its first 3 s before any of it
is decided: its tone, to the hertz within the search span, taken where it
has twice the power of the tone in use and stands three times over the
span's median (a turn found on noise, its seconds without keying, took the
loudest noise up to 150 Hz away, and the decoder stayed there, deaf, for
the rest of the emission), and its speed, taken at 1.25 times faster or
slower when clearly measured. The same sum
for other keying (random bits of one length; any lengths) says **whether it
is Morse at all**, whatever the text: `CwStatus::morse`, the difference of
the logarithms added up over the stretch, on the user's recordings 0.28 to
0.51 for each mark of Morse, weak or strong, and under 0.2, mostly below 0,
for data signals, modems' lines and fading carriers. The alphabet has the four **Cyrillic letters** without a Latin
letter's code (Sha ----, Che ---., Yu ..--, Ya .-.-, given out in UTF-8);
the others are read as the Latin letter with their code. Morse sent by frequency
shift: a second keyed tone 60 to 450 Hz away whose power falls as the
first rises, element by element; the key-up tone is the one that holds
beyond a dash. Its shadow: keyed in step with a station at least 6 dB
stronger 60 to 450 Hz away (its key clicks), not read. Words run together
are split where the pieces read as traffic ("CQCQDEOS5Z"); where one does not,
only at a space long for the sender, or when the others outweigh it (plain
words begin and end like those of traffic too: "KOMANDOWANIEM", "SNEGE").
When an emission ends, its Morse decoder waits up to 90 s for the
next emission within 25 Hz (the detector ends emissions at pauses: a
contest exchange, a contact's two sides, five-figure groups came as
several) and goes on without a break (a gap up to 4 s is filled with
silence; after a longer one, `CwDecoder::pause`, it starts reading at the
new audio's first sample: before, its frames waited for the silence it
had added to close its last letter, up to 2.5 s, and the station's first
letters were lost). The next emission is matched by the decoder's tone or by the
last emission's frequency (a strong station's power-weighted centre moves
with its key clicks; only while the tone is within 100 Hz of it, since a
decoder that went over to another station goes on with that one), also
when its session adds a Morse decoder later; of
decoders as near (within 10 Hz), the one that passed, then one that found
Morse sent by frequency shift (both tones of such a station are emissions,
each with a decoder waiting at the key-down tone).
What the decoder read before it passed, in the earlier emissions, goes to
each of them as its own text and identification (by when the decoder read
it: it reads behind the audio, so characters it decided after the next
emission began can still be the earlier one's): every piece of a station
is labelled, not only the one where its decoder passed. A sender's spaces
between words may be four or five units long: the latest 48 spaces after
characters, where they are plainly of two lengths, tell where the words end
(`noteGap`). Measured with
`hfc_cw --bench` against `decoders/morse`, and with `hfc_cw --weak` (letter
groups through fading in which the phase wanders too, -12 to 0 dB in 2500
Hz): 60 % of the characters wrong by strength alone, 35 % now; at -6 dB 59 %
and 25 %; and with `hfc_cw --net`, a net (a weak main station's letter
groups, two answers 5 to 21 dB stronger after each of its turns) fed as a
lock feeds its decoder. See the changelog.

**Plausible text** (CW, PSK, RTTY, which have no error detection of their
own): over the last 16 whole words, at least 6 of them, at least 30 % are
callsigns, words of a vocabulary of radio traffic, English, German and
weather words, or signal reports (also a contest's, with the serial or
zone run on: "5NN15", "599014", "5NN2T" with the letters sent for
figures); with two different strong ones among them (callsigns with two
or three letters after the digit, or repeated; "CQ"; vocabulary words of
three letters or more; contest reports, not "ENN", which noise keyed as
Morse makes easily), or a callsign and "DE";
and fewer than a third of the words garbage (letters and digits mixed in
a word that is no callsign, or more than 12 characters). Or most words are
five-character groups (coded traffic), or, in four or five words, three
groups of five figures or more (a naval station's groups in one 36 s
emission: "D599 25785 30547 03674 32261"; random keying makes no groups of
five figures). The vocabulary holds utility and naval procedure words too
("VVV", "QTC", "QSA": "VVV RMX RMXRMX DE UCTA5 UCT S QSA ?"). Or, in three to five words, a call:
"CQ", "TEST" or "DE" with one callsign sent twice, every word known ("CQ
F4AIF F4AIF TEST", read clean on a user's recording, was too short to be
judged and never shown). The callsign and garbage rules came
from sigidwiki's THROB sample, which the Morse decoder made into
"NO0EO9 ET1N H5HEYN ... OR1N" (`tools/sigidwiki_bench.py`).
Without this rule, these decoders printed garbage on signals of other
modes: 40 to 80 false "CW", "PSK63" and "RTTY" decodes per test scene of
21 random-data FSK, MFSK, BPSK and keyed signals; with it, none in 24 such
scenes. The price: PSK or RTTY text that matches none of these (a language
other than English or German, without callsigns) is not decoded. (Morse is
believed by its timing as well, see above.)

**QPSK** (fldigi's QPSK31 to QPSK500, decoded with a Viterbi decoder in
either sense of rotation): the decoder's quality is the consistency of the
fourth power of the phase changes, which reads 0.2-0.4 on a weak signal its
convolutional code still decodes cleanly (where BPSK of the same rate reads
about 0.8). Its squelch opens, and its gate passes, at 0.25 instead; the
plausible-text rule keeps out what it prints on other signals (nothing on
the test scenes of other modes' signals).

The first candidate to pass wins the emission; the others are dropped. Its
text is published in lines (or 64-character chunks, or after 3 s, cut at a
space) as `DecodeEvent`s; the first marks the emission's identification.

### Features of every emission

Each emission given a session (every one up to 2.6 kHz wide, decoded or
not; those no decoder takes only while three quarters of the sessions are
free) is measured on its first 8 s of audio by `FeatureMeter`
(`features.hpp`):

- **envelope**: its variation (standard deviation / mean), the same while
  the signal is on (gaps between frames do not count), the same within
  200 ms windows (the median over the windows where the signal is on), and
  the fraction of time it is off. Fading changes a signal's level over
  seconds, hardly within 200 ms: there a faded FSK signal or carrier is
  steady, while PSK (its envelope moves within each symbol) and keying are
  not;
- **keying**: gaps of 15 ms or more below a fifth of the level within
  150 ms around them, per second of the time the signal is there. Morse
  makes several a second, also in a short exchange between pauses; a phase
  reversal's dip (PSK31: 4 ms) none, also in a fade; deep fades a few a
  minute. OOK needs half a gap a second or more, and three;
- **ARQ bursts**: bursts (the envelope, averaged over 10 ms, above 0.3 of
  its usual level; gaps under 30 ms bridged; those cut by the start or end
  of the audio left out) whose long ones (at least half the longest: not
  the other station's short acknowledgements) start at a regular period:
  three intervals or more, and 70 % of them, within 3 % of the median
  interval or of twice it (one missed), 0.2 to 2 s. An ARQ link sends a
  block and waits for its acknowledgement: SITOR-A every 450 ms, PACTOR
  every 1.25 s. Shown as "bursts of 210 ms every 450 ms";
- **FSK and MFSK tones**: the peaks of the histogram of the frequency
  discriminator; if that shows fewer than two, of the discriminator
  smoothed over a third of a symbol of a keying rate found (so that
  MFSK16's tones, 15.6 Hz apart, separate; smoothing first put 200 Bd FSK
  on a false third level between its tones). They count when the envelope
  is constant while on, the discriminator spends 60 % of its time on them
  and no more than 80 % on one (a PSK signal sits on its carrier), and no
  fast single carrier explains the band (below). Two levels that hold the
  signal tightly (over half its weight within a tenth of their gap, a deep
  dip between them) count with a varying envelope too (up to 0.35 while
  on: a receiver's filter, selective fading) and against a line that looks
  like a single carrier's rate, unless the edge clock says that line is the
  clock itself (a PSK signal idling on a pattern) and not a multiple of it
  (FSK keyed through a filter);
- **FSK symbol rate** (two levels): edges from a trigger with hysteresis
  (a fifth of the shift either side of the middle), each timed where the
  discriminator crossed the middle. The clock comes from the intervals
  between edges of the same direction: a threshold off the middle (unequal
  tones, a filter's slope) lengthens every mark and shortens every space by
  the same amount, which those intervals do not see. The unit is the
  largest at which the intervals are coherent (0.5 or more, and within 0.6
  of the best: shaped keying moves the edges of short elements, so that a
  third or a sixth of the unit often fits better); the bit is half the
  shortest interval that is common (a tenth of them or more), which is a
  mark and a space of one bit each, whatever fraction of a bit the unit is
  (RTTY's 1.5-bit stop bits put its edges on a half-bit grid). The signal
  counts as off only after 5 ms below half its level: tones that are
  cross-faded, as sound-card programs send RTTY, dip at every transition.
  More than two levels: the intervals between consecutive crossings,
  doubled when none is one unit long;
- **frame**: the period at which the signal repeats itself, from the
  autocorrelation of its complex baseband at lags of 10 to 650 ms (by FFT;
  each lag normalised by the energy of the two stretches it compares). A
  modem that sends the same known symbols in every frame repeats at its
  frame: STANAG 4285's 80-symbol preamble every 256 symbols gives 106.67 ms
  at a strength |R(T)|/R(0) of about 0.31. Taken only when the peak stands
  8 times above the median of all the lags searched, 3 times above that of
  the lags around it (a carrier, two FSK tones' beat and MFSK's symbols
  correlate broadly, not at one lag), above max(0.05, 8 / sqrt(bandwidth x
  duration)) (random data stays near 1 / sqrt of that), and repeats at
  twice the period or at most of twice, three and four times it (a single
  echo, such as a cyclic prefix, does not). The shortest such period within
  6 dB of the strongest is the frame. (A steady line in a modem's band adds
  its own correlation, raising the lags around a short frame and, turning
  with the lag, cancelling some of its repeats: with 4 times and "twice"
  alone, a user's HFDL read as 50, 75 or 150 ms instead of its 25 ms);
- **single carrier (PSK)**: a line in the spectrum of the power envelope
  between 0.3 and 1.25 times the occupied band, at least 15 dB above its
  surroundings (noise alone reaches about 10 dB in that search): the
  symbol rate explains the band (PSK31: 31 Bd in about 60 Hz; serial modems:
  2400 Bd in 2.4-3 kHz). A frame puts a line at every multiple of 1/frame
  in that spectrum, so on a framed signal a line must also stand 13 dB
  above the frame's six lines on either side: without that, the wiki's
  STANAG 4285 and 4529 samples read as 342 to 1474 Bd. The frame's lines
  are not tones either (close lines, under 60 Hz apart, spaced at a small
  multiple of 1/frame). A wide framed signal with a varying envelope and no
  carriers is PSK even without a rate line (a narrow roll-off leaves almost
  none: STANAG 4529's 1200 Bd in 1240 Hz), and so is a framed one whose
  rate fills most of its band, in bursts or fades. A wide signal whose rate
  fills half its band or more is PSK also when it is off between bursts
  (HFDL, 3G ALE: off a quarter to a half of the time), and a narrow one
  when it is off now and then without being keyed (a faded PSK31 signal's
  reversals dip to nothing in a fade: off up to 30 %);
- **occupied band** (ITU-R SM.443), on the averaged spectrum less the
  noise: the 99 % band and the -26 dB band, "estimated" when the peak
  stands less than 30 dB above the noise (no -26 dB band under 29 dB). When
  a wide emission's 99 % band is 10 % wider than the band the detector gave
  (a weak or fading modem's edges sink into the noise frame by frame, not
  over 8 s), what follows is measured over the wider one (at most 600 Hz
  more: the session's audio holds 300 Hz either side): a rate's line needs
  both of the band's edges. HFDL given 1.4 kHz of its 2.4 kHz read as
  1000, 1040 or 450 Bd, now 1800 Bd;
- **lines on a wide signal**: up to six strong narrow lines in a band 1 kHz
  wide or more (14 dB above its median, down 9 dB within 9 Hz), holding
  under half of its power, are a carrier or interference on top of a modem
  and are taken out of the baseband (+-4 Hz) first: their own correlation
  hid the modem's frame, their beats made lines that read as rates (HFDL
  as 900 Bd beside lines 450 Hz apart). When they hold more (FSK's tones;
  a modem faded beneath steady lines), no rate is read off the envelope;
- **one tone at a time**: with five or more evenly spaced tones (lines, or
  the spectrum's periodicity when keyed tones overlap, as 2G ALE's), the
  share of the tones' power in the strongest, in frames one spacing long:
  MFSK 0.73 to 1, also faded; multi-carrier modems 0.07 to 0.24. Over 0.7 it
  is MFSK, whatever the envelope does (on a two-path channel each of 2G
  ALE's tones fades differently, and every symbol steps the envelope);
- **the other tone of an FSK pair**: a narrow emission (under 150 Hz) read
  as PSK, OOK or nothing may be one tone of a weak FSK signal the detector
  split. A line 60 to 450 Hz away in the session's audio, whose level falls
  when this one's rises within 50 ms (two Morse stations taking turns rise
  and fall in turn over seconds), is the other tone: placed by the
  spectrum of the audio while this one is off, the pair is measured as FSK
  of that shift;
- **multi-carrier**: 6 or more evenly spaced lines with dips between them,
  or, when each subcarrier's keying makes its hump overlap the next, a
  periodicity of the band's spectrum (its log, detrended, autocorrelated;
  the fundamental lag, confirmed at twice the lag), only for a band at least
  6 dB above the noise around it; the per-tone rate from a line below 0.3
  times the band;
- **modulation**, only when the measurements agree: OOK (one tone, keyed),
  carrier (steady over 8 s, or within 200 ms when faded), FSK, MFSK (3 to 64
  evenly spaced tones), PSK, multi-carrier.

On synthetic signals at 20 dB SNR (`tests/test_features.cpp`) it measures
2-FSK at 45.45/170, 75/850, 100/170 and 50/450, and asynchronous RTTY
with pauses, to within 10 Hz and 0.6 Bd; 8-FSK at 125 Bd and 250 Hz;
MFSK16; BPSK31; 2400 Bd serial PSK; 12 overlapping DQPSK subcarriers 200 Hz
apart (CIS-12's layout); a 16-tone parallel modem; Morse and a carrier; and
reports nothing for noise. It finds the frames of 8PSK modems built like
STANAG 4285 (106.67 ms, also at 3 dB SNR), 4529 (213.33 ms), 4539 (119.58
ms, 31 known symbols in 287) and CIS BPSK 1200 (426.67 ms), and none for
random 8PSK, BPSK31, FSK, MFSK, the CIS-12 layout, Morse or a carrier.
Through simulated HF paths it is scored by `tools/hfc_measure_bench` (see
below and `docs/MEASUREMENTS.md`). These are measurements: the UI shows them as
"≈ 2-FSK, shift 850 Hz, 75 Bd" for emissions no decoder recognised, never
as an identification. They are kept in the log (`emissions.features`,
JSON) and in the exports.

Scored on the Signal Identification Wiki's samples (2026-11-10; the band
found from each sample's spectrum, the first 8 s measured, against the
modulation the wiki's page names and the rates and shifts in file names):
of the samples of FSK pages, 149 of 247 measure as FSK (105 before the
rules above; PSK pages as PSK 123 of 203, unchanged); the 17 RTTY samples
named by shift and rate have the shift right in all and the rate in 11
(none before; the rest are 85 Hz shifts and 100 Bd at 170 Hz, where the
tones are barely apart); of 51 FSK and MFSK samples whose name gives a
rate, 34 are within 3 % (20 of 45 before). MFSK pages measure as MFSK in
70 of 152, multi-carrier pages as multi-carrier in 20 of 88: those are the
weak spots now.

**Through an HF path** (`tools/hfc_measure_bench.cpp`, 2026-11-30): synthetic
emissions through a Watterson channel (`testing/hf_channel.hpp`: ITU-R
F.1487's quiet, moderate and disturbed mid-latitude paths and flutter;
two paths, Rayleigh fading with a Gaussian spectrum) and white noise, at
-3 to 30 dB SNR in 3 kHz, 4 runs each. The share right, over all paths and
SNRs, before and after the changes of 2026-11-30 (`docs/MEASUREMENTS.md`
has the curves):

| Emission | Modulation | Rate | Frame | Catalogue lists it |
|---|---|---|---|---|
| HFDL (bursts) | 83 > 99 % | 89 > 91 % | 60 > 79 % | 76 > 99 % |
| 3G ALE (bursts) | 21 > 77 % | 76 > 77 % | | 21 > 77 % |
| 2G ALE | 11 > 72 % | 39 > 73 % | 48 > 48 % | 10 > 71 % |
| PSK31 | 57 > 76 % | 96 > 96 % | | 57 > 76 % |
| PSK125 | 58 > 73 % | 90 > 90 % | | 58 > 73 % |
| MFSK16 | 28 > 47 % | 64 > 66 % | | 24 > 29 % |
| carrier | 27 > 63 % | | | |

(Listed: HFDL and 2G ALE also through their frames, now in the catalogue.)
Unchanged: STANAG 4285 (99 % right, rate 93 %, frame 79 %: flutter breaks
the frame), RTTY, SITOR-B, Morse. Still weak: MFSK16 and Olivia on the
disturbed path and in flutter (their tones are not found), the per-tone
rate of multi-carrier modems (CIS-12, 39-tone: not measured), RTTY 75/850's
rate in fading (59 %).

**On the user's recordings** (89 whole-band recordings, emissions a decoder
read, `tools/eval`):
- HFDL's modulation right on 8 of 12 (3 before), its frame on 8 (3; 4 were
  read at a multiple before, none now), its catalogue entry listed on 8
  (2);
- 3G ALE's modulation right, and listed, on 8 of 8 (2);
- T-600 tones the Morse decoder read as random letters now measure as FSK,
  and its 4:3 code was recognised 6 more times.

Every other decode stayed the same.

### Most likely: the catalogue

`Catalogue` (`catalogue.hpp`) compares the features with the `match`
blocks of `catalogue/modes.json` (embedded at build time): the family must
be the same, and every parameter both sides have must agree (shift within
7 %, rate within 3 %, spacing within 6 %, tones within the block's range or
2 of a listed count). A frame period within 2 % of the catalogued one
counts for the mode, and never against it (a modem also repeats in its
preamble, an idle pattern, or over several frames); when it agrees, a rate
that does not is taken as one of the frame's lines and counts as
unmeasured. The modes found are ranked by the parameters matched, then
frame matches first, complete before partial, then by provenance
(documented, measured, vendor, observed, guess; a match takes the weakest
provenance of the parameters that agreed), and the first five go with the
features as `consistent`. The UI lists them as "consistent with" for
emissions no decoder recognised, with "frame matches" where it did. It is
not an identification: several catalogued modes often share every
parameter that is measured (SITOR-A, DSC-HF and CODAN Selcal are all
100 Bd / 170 Hz FSK). The frame tells apart the serial modems whose frame is
catalogued: STANAG 4285 (106.67 ms), 4529 (213.33 ms), 4539 (119.6 ms),
MIL-STD-188-110 serial (66.67 or 200 ms) and CIS BPSK 1200 (426.67 ms); and
HFDL (25 ms: 30 data and 15 known symbols, as its decoder here reads it)
from other 1800 Bd PSK, and 2G ALE (its 392 ms words, which a call repeats);
not 3G/4G ALE or Link-11 SLEW, whose frames are not catalogued. An ARQ
burst period within 3 % counts the same way (SITOR-A 450 ms, PACTOR I
1.25 s).

What goes with the features as `consistent` and is shown, though, are the
likeliest modes as probabilities (`Catalogue::score`), with the probability
that it is none of the catalogue's (`none_p`): a naive Bayes over the
parameters. Each parameter a block lists counts for the mode when the
measured one agrees and against it when it does not (not measured:
nothing); an agreeing frame or burst period counts strongly, and so does
the family for a mode the family alone describes (CW is OOK: 99 % of the
decoded emissions measured as OOK on the user's recordings were Morse);
then the mode's prior (`prior` in the catalogue: CW 3, Feld Hell 0.05),
amateur modes likelier inside the amateur bands and less likely outside,
and a frequency list naming the mode there. The weights were fitted to the
emissions decoders read or labels name on the user's recordings
(`C:/src/hf-eval/p4/score.py`, not in the repository; the C++ test checks
the same numbers): the first mode was right for 77 % of the Morse, 83 % of
STANAG 4285, 67 % of HFDL, 78 % of 2G ALE, 71 % of SITOR-B, all of DSC;
voice, time signals and DRM, which have no parameters in the catalogue,
came out "none" 70-100 % of the time; of the 1057 emissions named at 80-90
%, 99 % were right. Shown at least 3 %, at most five; the table names the
first only when it is likelier than none ("STANAG 4285? 97 %").

**Serial-tone modems recognised by their known symbols**
(`serial_modem.hpp`): STANAG 4285 sends an 80-symbol synchronisation
sequence (the 31-chip m-sequence of x^5 + x^2 + 1, two-phase) at the start
of every 256-symbol frame; MIL-STD-188-110A, between its data, probes of
known symbols (16 after every 32 data symbols at 2400 and 4800 bps, 20
after 20 below), scrambled by a fixed 160-symbol sequence (a 12-bit
register, x^12 + x^6 + x^4 + x + 1 from 0xBAD, 8 shifts a symbol). The
session's audio is mixed to baseband at the emission's centre, low-passed
at 1.5 kHz, filtered over one symbol (5 samples at 12 kHz; every timing
phase tried); each symbol is multiplied by the conjugate of the one before
and its magnitude dropped. These differential symbols only turn by the
same angle every symbol whatever the carrier's phase and an offset up to
about 200 Hz, so they can be summed position by position over the
pattern's period (106.67, 200 or 66.67 ms), over the whole emission, and
the sums correlated with the pattern's differential symbols at every
alignment. The score |X|^2 / N (N the symbols summed) is about
exponential(1) where the pattern is not; a pattern counts as found at 30
or more, 25 times the median alignment's or more (another modem's
structure correlates a little at many alignments, and that grows with N
too), at the same alignment in two checks a second apart, after 2 s or
more. The rotation gives the carrier, to +-1.2 kHz. On the user's 14
labelled STANAG 4285 transmissions: all 14 recognised, most within 3 s,
the weakest (1-6 dB, six pieces to the detector) in each piece; synthetic ones at -3
dB in AWGN and at 3-6 dB in fading in 3 s; HFDL, 3G ALE, voice and noise
scored 5 to 10. 110A's scrambler and frame layouts follow the standard as
Willt125's MIT-licensed implementation transcribes it (its author checked
them on real recordings); on the user's recordings it was recognised 14
times (7.8, 8.1, 4.5, 3.7 and 6.6 MHz), and in 10 of them the feature meter
had measured 110A's frame (66.7 ms) on its own. Two transmissions the
detector makes one emission get the label of the first recognised (110A
and HFDL sharing 6619-6621 kHz). STANAG 4539 and 4529 are not recognised
this way (their sequences could not be checked).

**MIL-STD-188-110A's preamble** (`readMil110aPreamble`), sent once before
the data: 3 segments of 200 ms (short interleaver, or none) or 24 (long),
480 symbols each: the channel symbols 0 1 3 0 1 3 1 2 0, D1 and D2 (the
data rate and the interleaver), three count symbols (the segments still to
come) and 0; each channel symbol 32 tribits (8 of phase 0 or pi, 4 times)
plus a fixed 32-tribit scrambler, as Willt125's transcription gives them.
The first 6 s of a session's symbols are kept; once, then (or when a
pattern is found sooner), they are correlated by FFT with a segment's 318
known differential symbol pairs at every alignment and timing phase; where
|X|^2 / N reaches 30, D1, D2 and the counts are read (each of its 4
possible values tried on the symbol's own 31 pairs, turned by the
correlation's rotation), and the longest run of segments that follow one
another as they must (480 symbols apart, the same D1 and D2, the count one
less each time) counts, from 2 segments. It names the rate and the
interleaver ("600 bps, long interleave (D1 4, D2 6; 10 segments, counted
down 9 to 0)"), added to what the probes found, or on its own: at 75 bps
110A sends no probes. The count is read as the transcription reads it,
which departs from the standard's Table XII as printed; the user's
recordings bear the transcription out (their counts fall by one a
segment: 9 to 0 at 8144.4 kHz, 600 bps long; 23 to 14 at 4504.1 kHz,
1200 bps long; 2 to 0 at 7770.7 kHz, 75 bps short). Played back, the
program reads the same three and nothing else on November's and
2026-12-01's whole-band recordings; only the start of a transmission has a
preamble, so a recording or emission that starts later shows none.

**STANAG 4285's data mode** (`stanag4285.hpp`), found by decoding it once
the recogniser has found 4285 (the waveform as the GPL-3.0 decoder of
hcab14/signal-analysis implements it, read in its fork
luwangg/signal-analysis; the original is no longer published). The frames
are found from the 80-symbol sync (differential symbols folded at the
frame, every timing phase, over the first 12 frames), and demodulated one
by one: the timing checked a sample either way, a gain and a phase ramp
fitted to the frame's 128 known symbols (a residual offset to +-30 Hz),
then the channel (10 taps, -1.25 to +2.5 ms) estimated by least squares
from the known symbols whose neighbours are all known (the sync and the
inside of each probe), and a 15-tap MMSE equaliser computed from it (its
output unbiased; its SINR the frame's weight for the soft bits). The data
symbols are descrambled and kept. After 124 frames (13.2 s: the long
interleaver's 93 and 31 to decode), or at the end with 40 or more (short
interleaver only), every mode is tried: soft bits by the mode's Gray map
(8-PSK with an erasure after its 3 bits: rate 2/3 punctured from 1/2),
deinterleaved (32 delay lines, line i of incr x (31 - i), read out in the
order (9 i) mod 32; incr 12 per coded bit of a symbol for the long
interleaver, 1 for the short), pairs summed over the repetition (2, 4, 8
at 300, 150, 75 bps), and up to 1500 pairs decoded by a soft Viterbi (K =
7, 133 and 171 octal); the decoded bits are encoded again and compared
with the received ones, and the same is done with the same soft bits in a
shuffled order: the mode's chance (83 %; 89 % for 8-PSK, a quarter of whose
bits are erasures). The mode whose agreement beats its chance by 0.05 more
than the median mode's does, and by 0.03 more than the next best's, is
named; else nothing is said. On
synthetic transmissions: 600 bps long at +3 dB (14 points over chance, the
next mode 7), 1200 bps short in moderate fading at +12 dB (12 and 3), 2400
bps long at +15 dB (10 and 6), 150 bps short at 0 dB (14 and 1); nothing
named for uncoded 8-PSK data in 4285's frames, even where only the short
interleaver's modes can be tried, nor for 8-PSK without them (2 points at
most). On the user's recordings: 600 bps with the long interleaver on 28 transmissions (4.6 to 10.3 MHz), 1200 bps with it on 14 (4.64, 6.39, 8.55 and 14.54 MHz), and 600 bps with the short interleaver on 2 (7.51 and 6.76 MHz), up to 100 % of the bits agreeing;
played back, 44 of the 67 transmissions recognised long enough.
Those left are mostly ones whose constellation never showed (the lock or
the carrier lost, or a channel the equaliser does not span).

### Known frequencies

`FrequencyList` (`frequency_list.hpp`) holds what is listed as transmitting
where: the GMDSS DSC and NAVTEX frequencies (built in, from the ITU), and
EiBi's schedule (built in, `catalogue/eibi/`; replaced by a `sked-*.csv`
of the user's), and the lists the user puts in the `frequencies` folder
of the data folder (`--frequencies DIR`), read at start and again when the
UI asks. An entry keeps how to listen to it (the list's demodulator, or
what its mode implies) and, from EiBi, its hours on the air: lookups for
an emission leave out entries that are off the air at its start. It reads what such lists look like
without needing to know whose they are: lines of text with the frequency
first (commas, semicolons, tabs or spaces), and JSON with entries as arrays
starting with the frequency or objects with a `frequency`. One unit per
list, from its largest number (Hz, kHz or MHz). KiwiSDR's own label file
(`dist.dx.json`, 872 entries) reads completely; of its labels, 229 name a
mode of the catalogue (129 HFDL, 32 DSC, 22 NAVTEX ...).

A list is evidence, never an identification. An emission whose band holds
a listed frequency (150 Hz of slack), or lies up to 2.5 kHz above one
(lists often give the dial frequency of a USB receiver), gets the entries
with its features ("listed on this frequency"); a catalogued mode the list
names goes first among the modes the measurements are consistent with; and
a decoder the list names is tried from the start, whatever the measured
bandwidth: SITOR-B, DSC, CW, PSK, and RTTY at the listed rate and shift.
The decoders' own gates still decide what is believed.

### HFDL

`hfdl.cpp` decodes the aircraft data link of ARINC 635: bursts of 1800 Bd
BPSK, QPSK or 8PSK on a 1440 Hz subcarrier. A burst is found by its
preamble (a 127-symbol sequence sent twice; correlated in 16 pieces, so
that a tuning error of 100 Hz does not hide it), the next 127 symbols name
the bit rate and the length, and the known 15 symbols after every 30 data
symbols give the channel's phase and level, interpolated over the data.
Then: unscrambling, the 40-row deinterleaver, a soft-decision Viterbi
decoder (K = 7, rate 1/2; at 300 bit/s every coded bit arrives twice), and
the frame check of the PDU's header. Only PDUs that pass are reported: who
sent what to whom (ground station by name, aircraft by its link ID), the
bit rate, the kind of each LPDU, and the 24-bit aircraft address where a
log-on or log-off carries it. The contents of data LPDUs (ACARS text,
position reports) are not read yet.

Where it runs: on every channel a frequency list names for HFDL inside
the receiver's band (at most 16), all the time, like the FT8 sub-bands;
and on any emission 1800 to 3600 Hz wide. The first matters: played as
unlisted emissions, the wiki's recordings gave 2 of their 21 bursts (the
detector merges and splits bursts that follow each other closely, and a
session starts too late for a burst's preamble); as a listed channel, 19.
The two misses are in the longest recording (one a QPSK burst): there is
no equaliser yet, so multipath hurts, the higher rates first.
8PSK (1800 bit/s) is tested only against the file's own modulator.
The protocol's constants are as dumphfdl has them (GPL: read, not copied).

### Radiofax

`fax.cpp` receives pictures sent as radiofax (weather charts, press
photos): the frequency of the audio is the shade, black 800 Hz below
white, one line after another. It demodulates the frequency, takes black
and white from the signal itself (the 3rd and 97th percentile, so that a
receiver tuned a few hundred hertz off, or a station with the narrow
shift of long wave, still gives a full picture), and looks at how the
signal repeats: a fax repeats after one line (0.5 s at 120 lines a minute;
60, 90 and 240 are tried too) and not in between. After 20 s of that the
emission is named FAX, unless its level goes up and down within the
second (a keyed carrier, a time signal's pulses), its frequency goes well
below black (the sync pulses of SSTV) or it also repeats after a third or
a fifth of that line (SSTV's shorter lines): the first version named three
SSTV samples and a time signal of the wiki a fax at 60 lines a minute.
Random two-tone FSK on the same two frequencies, noise and a steady tone
are not named either (tests).

The picture: the line's true length is measured from how the picture
repeats 1, 10 and 100 lines later, because a clock that differs by one
part in a thousand slants a chart by its whole width in 500 lines (a
recording of the wiki, off by 0.4 %, comes out straight). Phasing lines
(one shade with a short pulse of the other), when received, set where a
line begins; otherwise the picture is cut where reception began. A stop
tone (450 Hz), a new start tone (300 or 675 Hz, which also gives the index
of cooperation) or the end of the emission ends the picture; it is written
as a PNG (the program's own writer: rows as differences from the row
above, run lengths) into the `pictures` folder and shown in the window
with the emission's text. 30 minutes at most per picture.

Limits: nothing under 20 s is named; the picture of an emission the
detector splits (deep fades) comes in pieces; the index of cooperation is
576 unless a 675 Hz start tone was received; no noise filtering.

### SSTV

`sstv.cpp` receives amateur slow-scan television: frequency modulation as
radiofax, with sync pulses at 1200 Hz below the picture's 1500 to 2300 Hz,
and a header (VIS) that names the mode with seven bits and a parity bit.
Decoded: Martin M1 and M2, Scottie S1, S2 and DX, Robot 36 and 72, PD 50
to 290 (line timings of N7CXI's specification). A picture is taken up at
its header (parity right, a code of one of these modes), or, when
reception began inside it, from at least six sync pulses one line apart:
only for Martin, Scottie and PD, whose line times are their own (Robot's
are shared by modes not decoded), and only when the pulses have the
mode's length and the 300 Hz between sync and black are nearly empty (a
picture received with the sidebands swapped has neither, and is left
alone: the first version made a wrong picture of the wiki's one). The
line's length and start are fitted to the sync pulses found, the tuning
error taken from the header's tone or the sync's frequency, so a clock
0.3 % off and a receiver 120 Hz off give the same picture (tests).

Limits: Robot 8, 12, 24 and the black-and-white modes are not decoded;
a picture that is mostly black is detected as a narrow carrier at its
black level and gets no SSTV decoder; a header lost while the session
starts over leaves a Robot picture unnamed.

### Time signals

`timesig.cpp` watches the level of the carrier (within about 50 Hz of the
strongest frequency in the session's first second) and of the whole
channel, 100 times a second. A time station is taken to be anything whose
level, folded over exactly one second, has a clear shape, while folded over
0.95 or 1.05 s it has none, for 12 s. That finds DCF77, MSF, RBU, RWM, CHU,
JJY, WWVB and WWV in the wiki's recordings (13 of 20 recordings); BPM's and
TDF's are missed (BPM's 10 ms ticks inside its voice and Morse, TDF's
phase modulation). Morse, steady carriers and noise are not taken (tests,
and none of the wiki's other entries), nor what comes back more often than
once a second: an idling telegraph's tone, a carrier under a radar of ten
sweeps a second. Of ten pulses a second RWM's are told by the one on the
second, twice as long as the others.

DCF77 and MSF send the date and time once a minute. DCF77: the carrier
drops to 15 % for 0.1 s (a 0) or 0.2 s (a 1) at each second, and not at
second 59, which marks the minute; MSF: the carrier is off 0.1 s at each
second, 0.1 s more for bit A and again for bit B, and 0.5 s at second 0. A
minute is reported only if all its checks pass: DCF77's three even
parities, bit 20, the summer and winter bits; MSF's four odd parities on
bits B and its fixed 01111110 on bits A 52-59; and for both, BCD digits
in range, a real date and the weekday that date has. The time is the one
the station sends (CET/CEST, UTC/BST). JJY's and WWVB's codes are not
decoded: no recording of a whole minute of either to check them on.

### WSPR

`wspr.cpp` decodes WSPR beacons in the sub-band at each WSJT-X dial
frequency inside the receiver's band, one 2-minute slot at a time, on
the FT8 worker thread (about 0.15 s of CPU per slot and band). It looks
for the 162-symbol sync vector over the 200 Hz sub-band (in steps of
half a tone, 0.73 Hz) and the slot's start (in quarter symbols), then
decodes the convolutional code (K = 32) with a sequential stack decoder.
WSPR has no checksum, so a message is believed only if its callsign has
a callsign's form, its locator is on the grid, its power is one of the
allowed values, and, coded again, it agrees with at least 75 % of the
strongest received tones. Standard messages only (type 1): compound
callsigns and 6-character locators are not decoded. Synthetic slots
decode down to about -25 dB SNR in 2500 Hz (WSJT-X's decoder reaches
about -28 to -31 dB); the reported SNR is an estimate.

### DRM

`drm.cpp` recognises DRM by the guard interval of its OFDM symbols: the
end of every symbol's useful part is sent again before it, so the signal
correlates with itself one useful-part length later, during the guard
interval of every symbol, at every carrier. The detector takes the audio
to complex baseband (a correlation of real audio can cancel out, as the
channel's frequency shift turns its phase by an arbitrary angle), folds the
correlation at each robustness mode's useful length (24, 21.3, 14.7 or 9.3
ms) over the mode's symbol length, and names the mode when the guard
interval's peak stands out in three 2 s windows in a row, and nothing like it
at 0.6 of that lag: a telegraph of 50 Bd has bits as long as mode C's
symbols, and passed for it before. Since any slice
of the carriers shows it, a 2.8 kHz session of a 10 or 20 kHz broadcast
is enough. Emissions wider than 3.6 kHz, for which there was no decoder,
now get a session for this; and such an emission keeps its session when
its measured width wavers around 3.6 kHz (it used to start over and
over). Signals narrower than 3.2 kHz are labelled "DRM-type OFDM": the
amateur WinDRM and EasyPal use DRM's modes, and other systems may (it
labelled the wiki's "Russian MFSK-OFDM-chirp hybrid modem", whose OFDM part
I cannot check). The broadcast's programme is not decoded.

### Morse on top of a modem

`Detector::findLines`: in the band of a serial modem (or of a wide region
the slow layer accepted) each bin is compared, frame by frame, with the
median 45 to 350 Hz beside it, the higher side's. On the user's recordings
of 6494.5 kHz the upper quartile of that over 6 s is 13 to 38 dB where the
Morse is, and at most 8 dB for a STANAG 4285 alone. From 9 dB on (14 dB:
after 3 s), present in half the frames and leaving its level three times or
more, it is a line of its own (below 14 dB: after three evaluations in a
row), unless another line's power falls whenever its rises (FSK), another is
keyed with it (correlation 0.5 or more, up to 700 Hz beyond the modem's
edges), or two others stand out too: a modem with lines 160 and 320 Hz apart,
its pattern 5.9 s long (6446, 8314, 4232, 8589 kHz), was read as "T 00000 T 0"
before that. A line that turns out so is given up, and none is taken near it
for 10 minutes. Its emission is `overlaid`: Morse only, no measuring, the
tone looked for within 45 Hz. 3 s after the last mark seen the decoder pauses,
unless it has read the station before: then it listens on, and what it reads
is held back until its next looks at the keying find Morse (two that do not,
or none for 8 s: dropped, and it pauses).

### A station read though not seen

In fades, and most of all beside and on top of a modem, the Morse decoder still
reads a station whose line the detector no longer sees (on an empty band both
go about as deep). So while the decoder of a session or a lock reads (what the last 12 s
added to `CwStatus::morse` is 5 or more; a pause or noise adds under 5), the
emission lasts at least to the end of the last character read
(`DecoderHost::beingRead`, `Detector::heard`, asked once a second), and is held
15 s after it. On the user's recordings a Russian weather report at the edge of
a STANAG 4285 (6451.97 kHz, 2026-12-16) went from two pieces of 148 and 76 s
to one of 358 s, its text whole.

### The radio log

`trafficLog` (`traffic_log.hpp`) joins emissions into entries and proposes
an operator's fields from the decoded text. Callsigns count only where the
procedure puts them ("X DE Y", "FOR X Y", "X K", "X R 376"), and one read
wrong is joined to the one it is nearly; in a text with long words, words of
five letters and more are none ("DE SROKA RAJONAH" in a weather report). Three
words of a weather forecast, in Russian or English, make it one. In 2G ALE the
station that calls first ("TO 639 ... TIS 762") is the main one, and the entry's
frequency its dial. A voice's entry has its dial as the
frequency, and the designator it was received with for longest. An entry's
`text` is all that its decoders wrote, remarks on the signal included
("STANAG 4285 recognised by its 80-symbol ..."); `received` is without them,
each call on a line of its own and the same one counted, and `detail` is what
the remarks have for a log: a voice's sideband, a modem's rate. In a month's
log of the user's, 427 of 1843 entries had received text. How often the proposals are right
has not been measured: there are no logs kept by hand to compare with.

### Interference near the receiver

`InterferenceModel` (`interference.hpp`) learns steady narrow lines that
come back at the same frequencies, in combs: a line every `spacing` Hz
from an offset. On the user's recordings, from 1.6 to 14.6 MHz on every
date: a 4 kHz source's harmonics, at k x 3999.994 Hz (its clock 1.5 ppm
slow against the receiver's: 15 Hz below k x 4000 Hz at 10 MHz), and
lines every 8 kHz at 8000 k + 600 Hz and at 8000 k + 5200 Hz that drift
by up to 10 Hz in an hour; measured as carriers, or as "PSK 35 Bd" or
"2 tones" where they carry sidebands. The automatic recorder kept
recording them as unknown signals.

- **A line**: an emission detected at most 150 Hz wide, measured over 8 s
  as on without a break (off under 10 % of the time), not keyed, not FSK,
  not decoded. Lines within 8 Hz are one; its frequency follows its last
  few sightings (a drift).
- **A comb**: 4 lines or more on offset + k x spacing (spacing 1 to
  16 kHz, within 32 spacings: a line far away that falls on the
  progression by chance is none of it) within 8 Hz, filling half the
  positions they span or more; spacing and offset fitted by least squares,
  and again as lines join or drift. One receiver's span holds few of a
  comb's lines (8 of an 8 kHz comb in 62.5 kHz), which fix its spacing to
  half a hertz only, so such a comb holds within 2 spacings of its lines.
- **Across HF**: when the lines of two combs of about the same spacing,
  50 spacings apart or more (another band, another day), fit one comb
  within 12 Hz whose spacing is within 10 ppm of a whole number of hertz,
  agrees with each comb's own lines (within 3 standard errors), and is the
  only such comb, they are one comb across HF (so is a comb whose own
  lines span 50 spacings, with a spacing within 0.2 Hz of a whole number).
  A crystal's harmonics are that: a whole number of hertz on the source's
  clock, and the two clocks a few ppm apart. From lines 500 spacings apart
  or more the spacing is fitted (3999.994 Hz for the 4 kHz harmonics);
  below that, it is the whole number. Without the agreement with each
  comb's own lines, two unrelated groups of lines 10 MHz apart could be
  bridged by chance (a replay of 2026-12-01 made one "every 7997.921 Hz").
- **Labelled, never hidden**: a line on a comb is labelled "Interference"
  ("a line of a comb every 8000 Hz (+600 Hz from its multiples), 13 of its
  lines seen since 2026-11-16: interference near the receiver, most
  likely"), its session ends, and the emission gets no other; lines
  measured before their comb was found are labelled when it is, if still
  on the air. Measured first, always: the 4 kHz harmonics pass within a
  few hertz of every round 4 kHz below 5 MHz, and within 16 Hz at 10 MHz,
  where stations on round frequencies are (the 10 MHz standard frequency,
  naval Morse at 10332 kHz on the user's recordings), which keying tells
  apart, or a frequency list naming a station within 100 Hz, where no line
  is labelled. Never one measured as keyed, or one a decoder read; never
  in a window the user gave a decoder.
- **Not recorded**: the automatic recorder leaves alone a narrow emission
  (at most 150 Hz) that starts within 12 Hz, or a quarter of its width as
  first detected, of a line measured there before, on a comb
  (`DecoderHost::knownInterference`), except where a frequency list names a
  station, in a decode window, or with "Interference" switched off. It
  asks again every second: one that widens is recorded then.
- **Kept**: in the data folder (`interference.json`), every five minutes
  and at the end, shared by the receivers; lines and combs unseen for
  7 days go. Playing a recording starts without it (its lines are its
  own). The "Interference" family in Settings switches it off.

On the user's recordings (whole-band of 2026-11 and 2026-12): see the
changelog for how many lines were labelled.

### What the processing goes to

The decoder host's policy (`DecoderHost::Config`, changeable while
running with `setPolicy`): at most `maxSessions` emissions at once; an
emission no enabled decoder fits is measured once (`measureUnknown`) and
its session then ends; when the sessions are full, an emission with
decoders takes the place of one that is only being measured; a session
whose decoders have read nothing `giveUpSeconds` after it started (and
after it was measured) ends, and its emission gets no new one; emissions
below `minSnrDb` get none; `disabled` decoder families are not started,
and those running end. **The Morse band service**: a contest band has more
stations on the air at once than sessions (on the user's 40 m recordings
of 2026-11-29, a quarter of the strong stations' pieces never got one).
When the sessions are full, an emission Morse may be gets a session with a
Morse decoder only (no other decoders, no measuring) outside
`maxSessions`; up to `maxSessions` of these, sessions whose winner is
Morse counted among them (a decoded Morse station no longer holds one of
the `maxSessions`), so the user's limit, lowered for a slow computer,
limits these too. One that has read no Morse for 20 s makes room for a
waiting one. `ignore(id)` leaves an emission on request. The
user's **locks** (`DecodeLock`, `Config::locks`: a frequency, a band, a
decoder) are outside all of this: each has one decoder for good, on a
channel that stays on its frequency whatever the detector finds. It is fed
while the detector has an emission in its band (its centre within the
band, not much wider than the channel, not a radar, broadcast or wideband
modem), from 0.5 s before that emission began (the channel's last 3 s are
kept while nothing is there), until 1.5 s after the last one ended; then
it decides what it holds (Morse: `CwDecoder::pause`, the tone, speed and
levels kept) and waits, however long. Emissions in its band get no
session; its text is theirs (the nearest to the tone it follows), with
`DecodeEvent::lock`, and all of it is published (no gate: the user said
what it is). A Morse lock reports its speed (`lockTiming`) when it reads
Morse (by its timing) at a new speed, for the user to see. A lock made while its station is being read takes over the decoder
reading it (a session's, or one parked there), its text so far published
first. (A new run's Morse lock measures the speed afresh: the one read
last may have been the station's partner's.) `CwDecoder::expectTone` puts a new Morse lock's search, or its tone
after a long silence, where the detector has the station. The
time each piece of work takes is measured with the steady clock (each
decoder per block, the meter, the channels' audio, the FT8/FT4 and WSPR
worker, the HFDL channels; the spectrum and detector as the rest of the
pipeline's time) and reported by `usage()`, with what each session is
doing. Timing costs about 30 ns per decoder and block.

### The learned family model

`FamilyModel` (`family_model.hpp`) is a random forest of 40 trees over a
vector of 86 numbers that the feature meter computes for every emission
(`EmissionFeatures::vector`: the spectrum's shape, where the instantaneous
frequency dwells, the amplitude's distribution, a fourth-order cumulant,
lines of the squared and fourth-power signal, and the meter's own
measurements). It is trained offline on the Signal Identification Wiki's
samples (`tools/ml/`), embedded as text (`catalogue/family_model.txt`), and
run without any library. It gives the most probable of seven families (FSK,
MFSK, PSK, multi-carrier, OOK, sweep/pulse, analogue) and its probability,
and names it only at 0.5 or more; otherwise it is "not sure".

It is a prediction, and the program keeps it apart from what it measures:
the features carry it as `predicted` (family, confidence, sure, model
version), the UI shows it as "Model's opinion". It does not change the
measured family, the consistent modes or which decoders run, and it never
names a system. On wiki pages held out of training, models of this kind
name the right family for 59 % of signals (the rule-based meter: 44 %),
and for 87 % of the 44 % they are sure of; `tools/ml/README.md` has the
protocol, the comparison with other models and the limits.

### Measured sensitivity (synthetic signals, white noise, no fading)

Lowest SNR at which the test message decoded, two noise seeds each,
through the whole chain (IQ at 62.5 kS/s, channelizer, detector, decoder
host). SNR is signal power over noise power in 2.5 kHz. Measured in steps
of 3 dB down to -3 dB (FT8 to -24 dB), so "-3 dB" means "at least as low as -3 dB".

| Mode | Lowest SNR decoded |
|---|---|
| FT8 | -22 dB |
| PSK31, CW (22 WPM), RTTY 45.45/170, NAVTEX | -3 dB |
| ALE 2G | 0 dB (one of two at -3 dB) |

These are not figures for real HF: fading, interference and real
transmitters are not in them. Recordings (milestone 7) will give those.

## What the API gives and what this code adds

Documented by SDRplay (WebSocket API 1.0.3):

- JSON text messages `{event_type, property, value, device}`; binary messages
  with a 2-byte type: IQ is type 2 (primary) and 5 (secondary), signed 16-bit
  interleaved.

Not documented, measured by a third party on an RSP1A (RESEARCH.md 1.2):

- IQ arrives at `device_sample_rate`, about 20 messages a second, within 1 %
  from 250 kS/s to 2 MS/s;
- a refused setting (3 MS/s) gets no answer at all, and so does a setting
  that changes nothing;
- a slow reader gets about 2.5 s of buffering, then SDRconnect drops IQ
  without closing the connection.

What this code does about it:

- **Refused settings.** `setAndConfirm` waits for `property_changed`; if
  none comes it asks with `get_property`. The caller compares the answer
  with what it asked for.
- **No timestamps.** `IqClock` numbers samples, dates each block from its
  arrival time and the reported rate, and detects lost IQ: when samples are
  lost, the blocks arrive late *for good* (their lateness stays up, the same
  for every block); when the reader merely stalls, they arrive in a burst
  whose lateness falls as it catches up. So a gap is the minimum lateness
  over a whole second of arrivals rising above its baseline by more than
  0.2 s, *and* the lateness steady over that second. The gap is then placed
  at the first block that arrived late, and the UTC estimate re-anchored.
  Tested with stalls of 0.5 to 2.4 s (SDRconnect buffers about 2.5 s) and
  with samples lost during a stall.
- **The reported rate, not the measured one**, is what IQ is processed and
  recorded at (`IqBlock::nominalRate`): the measured rate varies from block
  to block. IQ that arrives before SDRconnect has reported its rate is not
  used.
- **Retunes.** IQ carries no tuning information, and IQ that arrives just
  after a retune may still be from before it. Blocks that arrive within
  0.1 s of a `device_center_frequency` change are flagged `settling`.
- **Slow readers.** Handlers run on the reader thread and must return fast;
  `sdrc_record` queues and writes on another thread.

## Parameters

| Parameter | Value | Where |
|---|---|---|
| Gap threshold | 0.2 s | `IqClock::Config::gapThresholdSeconds` |
| Gap detection window | 1.0 s (detection lags a gap by up to this) | `gapWindowSeconds` |
| Measured-rate window | 5 s | `rateWindowSeconds` |
| Retune guard | 0.1 s | `guardSeconds` |
| Clock-drift tracking | 60 s time constant | `baselineTimeConstant` |
| Largest WebSocket frame accepted | 64 MiB | `WsFrameDecoder` |

| Detector frame | 0.128 s | `Detector::Config::frameSeconds` |
| CFAR threshold | 7 dB above the floor | `thresholdDb` |
| Weak wide regions: median window, threshold, width, strongest segment | 180 Hz, 3 dB, >= 600 Hz, < 15 dB | `wideSmoothHz`, `wideThresholdDb`, `wideMinHz`, `wideMaxPeakDb` |
| Slow layer: average; steady (median change a frame) over; for; edges; line; gaps bridged | 1 s; 1 dB over 3 s; 2.5 s; 3 dB; < 10 dB; 300 Hz | `slowSeconds`; `steadyDb`, `steadySeconds`; `acceptSeconds`; `edgeDb`; `slowLineDb`; `slowBridgeHz` |
| Confirmation / hold | 3 frames / 3 s | `confirmFrames`, `holdSeconds` |
| Wide signals: window; narrowest repeating band, flat block; what stands out of one, beyond the threshold; a radar held, others | 2 s; 7 kHz, 9 kHz; 3 dB; 60 s, 10 s | `WideSignalFinder::Config`; `wideMarginDb`, `wideHoldSeconds` |
| Serial modems by their frames: width; repeats at least; a station in one | 1 to 3.6 kHz; 0.11, twice any other time; 20 dB over it | `wide_signal.cpp`; `modemLineDb` |
| A modem's session: moved when its band's middle is off by; after; times. Measured again | 130 Hz; 5 s; 2. Up to 3 times | `kMoveHz`, `kMoveAfterSeconds`, `kMoves`; `kMeasurements` (`decoder_host.cpp`) |
| Edges ignored | 4 % of the band; 8.3 % at 12 kS/s (the program's recordings hold 10 kHz) | `edgeGuard`; `Pipeline::build` |
| Keyed narrow emission (Morse) held through pauses: hold; width; duty; seen | 15 s; <= 200 Hz; <= 0.95; >= 3 s | `keyedHoldSeconds`; `keyedMaxHz`; `keyedMaxDuty`; `keyedMinSeconds` |
| Burst over an emission on the air: width; times its 99 % band; on the air for; apart while seen for less than | 400 Hz; 2.5; 1 s; 2 s | `burstMinHz`; `burstRatio`; `burstAfterSeconds`; `burstSeconds` |
| Grouping: onset, gap, SNR difference | 0.4 s, 1100 Hz, 10 dB | `groupOnsetSeconds`, `groupGapHz`, `groupMaxSnrDiffDb` |
| Decoder sessions at once (and as many more decoding Morse only) | 48 (+ 48) | `DecoderHost::Config::maxSessions` |

## Limitations

- **Run with a real SDRconnect on one PC only** (the desktop program, API
  1.0.3, and an RSPduo). Tested besides against the fake SDRconnect in
  `testing/`, which follows the API document and the third-party
  measurements; `tools/sdrc_probe` is how the real behaviour on a PC gets
  measured.
- **Absolute UTC accuracy** is limited by SDRconnect's processing delay,
  which is unknown and not corrected. A guess, not a measurement: tens of
  milliseconds. Relative timing inside a stream is exact (sample counts).
- **Small gaps go unnoticed.** Losses shorter than the 0.2 s threshold are
  not detected; the arrival-time jitter of ~20 messages a second does not
  allow less. Losses between 0.2 s and 1 s are detected up to 1 s late; the
  blocks in between carry UTC times that are off by the loss.
- **Little-endian samples** are converted explicitly, so any host works;
  only x86-64 Linux and Windows (MinGW cross-build; MSVC in CI) are built.
- **Retunes made in SDRconnect** are known only when SDRconnect reports
  them (third-party measurements: about 0.5 s later). IQ in between is
  processed as if at the old frequency. Retunes made by this program
  (*Centre receiver here*) mark the IQ as settling from the moment they are
  asked for.
- **The first ~0.4 s of an emission is not decoded**: a session starts when
  the emission is confirmed (3 frames), and replays 0.75 s from before. A
  CW call's first letter is not lost when the same frequency had an
  emission in the last 90 s (its decoder goes on); NAVTEX phasing, PSK
  preambles and ALE scanning calls cover it.
- **Morse sent by frequency shift: the first characters on the key-up
  tone** may be misread, until the second tone is found and known to be
  the key-up one (a few seconds; the key-down tone's emission reads them).
- **Grouping by onset is a heuristic.** Two unrelated signals that start
  within 0.4 s, less than 1.1 kHz apart and at similar levels become one
  emission (outside the FT8/FT4 sub-bands; not in WSPR or JS8 sub-bands
  either, which are not excluded). Tones of one signal that start apart are
  separate emissions until they overlap.
- **A serial modem can be recognised in a neighbouring emission's
  channel**: a session's audio is 3 kHz wide around its emission, and a
  STANAG 4285 1.7 kHz off an emission's centre was recognised there (on a
  user's recording, where the modem was not an emission of its own and the
  detector later made that emission 17.7 kHz wide). An emission wider than
  4 kHz gets no serial-modem recogniser, and loses it when it grows so wide
  before the modem is found.
- **A weak burst over a longer emission is still taken as part of it.**
  Since 2026-12-04 a burst over an emission on the air for a second (a
  segment at least 400 Hz wide and 2.5 times the emission's 99 % band) is
  an emission of its own, kept apart while seen for less than 2 s, and the
  emission under it keeps its decoder (a 3G call over a Morse station: both
  read). Only the threshold's segments count: a burst only a few dB above
  the floor is found as a weak wide region, which is not taken for a burst
  (a weak modem's pieces are found the same way), nor is one over a strong
  signal (no weak region is made there). The wiki's one real 3G BW0 burst
  (7 dB, 0.6 s, 700 to 2900 Hz over a 0.9 kHz signal) is such a weak one.
  A wide signal that starts over narrow ones and lasts is reported on its
  own for its first 2 s, then merged into the earliest of them as before.
- **The power-weighted centre** of an FSK emission leans towards the tone
  sent more often; the middle of the occupied band (`occLoHz`, `occHiHz`) is
  the better centre there, and is what ALE sessions use.
- **Unknown text is not decoded**: see the plausible-text rule above.
- **The decoders' figures are from synthetic signals** (each decoder's own
  generator, through IqScene, with white noise); no fading. The only real
  signals so far are sigidwiki's audio samples (`tools/sigidwiki_bench.py`,
  results in the README): short, mostly strong clips, made into IQ.
- **3G and 4G ALE PDUs do not decode on sigidwiki's real samples, because
  they are protected**: the three real bursts (Deep WALE and Fast WALE at
  19 dB SNR, 3G BW0 at 7 dB) arrive as exact code words (no received coded
  bit off the code word decoded), which confirms the waveforms, scramblers,
  interleavers and codes on independent signals, but their CRCs fail; the
  WALE PDUs' under every bit order, tail-biting rotation and CRC-16 variant
  tried (about 43,000), and they form no link setup header. That is what
  linking protection produces: WALE encrypts each PDU (HALFLOOP-96) before
  coding. The NAVTEX plugin's `docs/ALE.md` ("Real recordings") has the
  details. They are reported as "received intact, data encrypted (linking
  protection) or not to the standard"; the PDU layouts and CRCs are still
  checked only against the standards, not against a real unprotected PDU.
  The other 3G samples are data waveforms (BW2-BW4, and 36 s of STANAG 4539
  traffic), which are not decoded at all.
- **Frame periods**: measured only from 10 to 650 ms, and only when the
  signal repeats at twice the period within the 8 s measured (so not on a
  burst shorter than about 1.5 s plus twice its period). A strong steady
  tone in the band (a pilot) raises the correlation at every lag and can
  hide a frame. On the wiki's samples (`docs/RESEARCH.md` section 3.7) the
  frame was found on every STANAG 4285 and 4529 sample and on 19 of 20
  MIL-STD-188-110 serial samples, but STANAG 4539 repeats at 119.6 ms on
  only 2 of 5 (its probes vary, so on others at a multiple of it), and
  CIS BPSK 1200 at 426.67 ms on 1 of 3. 110A-MOD's symbol rate is still
  misread (its envelope has strong lines every 75 Hz); its frame still
  matches the catalogue.
- **Known frequencies**: a list's entry is matched by frequency alone
  (and by its hours, where the list gives them; not by the day of the
  week or the season, which EiBi also gives), and different stations share
  frequencies. Lists give dial frequencies, carriers or centres without
  saying which, hence the 2.5 kHz allowance, which can attach an entry to
  a neighbour. Shipped: the nine ITU frequencies and EiBi's schedule,
  whose terms allow it; the other hobby databases state no such right.
  The shipped schedule is one season's (B26) and goes stale.
- **Akula and the 4:3 code are recognised by structure, on little
  evidence so far.** Akula's groups are those analysts published; the
  program finds them in an Akula recording (two bursts,
  155 words each), but that recording is where they were first checked
  (`docs/RESEARCH.md` section 3.6), so it is no independent test; there is
  no other Akula recording yet. Bursts without the sync group ("data-only"
  ones) are not reported: the end group alone, tried first, turned up in a
  KG-STV sample of the wiki. The 4:3 code names a code, not a system:
  it is found on 4 of the wiki's 5 CIS-36-50 and CIS-50-50 samples, and
  equally on its POL-ARQ, SWED-ARQ, ARQ-E3 and ARQ-N samples, which use
  codes of the same weight (a first version labelled all of them
  "T-600"). T-600's own start and end sequences are not searched for.
  Neither detector reads or keeps any traffic.
- **DSC** is implemented from ITU-R M.493 as remembered, not re-read; the
  four real HF calls among the wiki's samples decode with their check
  characters right, which confirms the code, the phasing and the two
  copies, but the wording of rarer fields (geographic areas, distress
  relays, expansions) is unchecked, and symbols it does not know are
  printed as numbers. VHF DSC (1200 Bd) is not decoded.
- **FT8/FT4 need exact 12 kHz channels**, which every SDRconnect rate
  gives; for a rate that does not (the channelizer then runs slightly off
  12 kHz), FT8/FT4 decoding is off and the other decoders run at the real
  channel rate.
- **FT8/FT4 dial frequencies** are the WSJT-X defaults as listed in
  `ftx_decoder.cpp`, not verified against the WSJT-X source.
- No TLS: SDRconnect's WSS exists only in headless 1.0.10 and is not needed
  on 127.0.0.1.
- **No keep-alive**: if SDRconnect's host vanishes without closing the
  connection, the client waits. Irrelevant on 127.0.0.1; matters only for
  SDRconnect on another machine.

## Voice transcription

`hfc/transcriber.hpp` (`core/src/transcriber.cpp`, its own library
`hfc_transcriber`, with whisper.cpp when built with `HFC_WHISPER`, the
default): what the operator hears, written down on request. The app feeds
it SDRconnect's audio stream (48 kHz, what the demodulator plays) while
the UI's "Transcribe what I hear" is on. It resamples to 16 kHz, cuts at
pauses (0.8 s once a stretch is 10 s long, 3 s sooner, at most 25 s:
whisper encodes 30 s whatever the length, so few long stretches cost
less), queues at most two (the oldest dropped when it falls behind) and
runs whisper in one thread. Before cutting, `VoiceCleaner`
(`hfc/voice_clean.hpp`, on unless turned off) cuts steady tones by 40 dB
and lowers the steady hiss (a Wiener gain on a minimum-tracked noise
estimate, at most 12 dB): a pilot tone or heterodyne otherwise hid the
speech from the cutting, and nothing was transcribed. With "auto" the
language three stretches with speech agree on (three quarters of the
votes) is used from then on; beam search (5) when nothing waits, greedy
when behind. Lines whisper makes up on noise are dropped
(`transcriptLooksInvented`, `no_speech_prob`, repeats). The effect, on
text-to-speech put through an SSB passband with noise: see the changelog. With
`ggml-silero-*.bin` beside the model, whisper's VAD runs first unless the
speech filter is turned off. `tools/hfc_transcribe FILE.wav --model M`
runs the same on a file. Measured on the user's 7053 kHz LSB clip (60 s,
distorted: recorded with the receiver mistuned), i5-7500, 3 threads,
without the filter: `small` 466 MB 1.5 x real time, `small` q8_0 264 MB
1.08 x real time with nearly the same text; with the filter this
distorted speech was almost all skipped.
