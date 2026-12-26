# Improvement plan from the deep-research report (2026-11-30)

Source: the deep-research report "Improving an HF Signal Classifier: Best Current Methods for
Detection, Classification, Decoding and RFI Handling" (in the repository folder, not committed).
Its 15 ranked improvements are referred to as R1–R15.

## Status (2026-12-02)

- **Licence:** GPL-3.0-or-later (`LICENSE`), so GPL code can be reused.
- **Phase 0 done.**
  - `tools/eval/hfc_eval.py` (README there) runs sets of recordings,
    measures, compares two runs and says what got worse.
  - Baseline runs of all 89 whole-band and 222 automatic recordings.
  - Labels for 14 STANAG 4285 transmissions in 6 recordings
    (`recordings/labels`, not in Git).
- **Phase 1 done, differently from planned below.**
  - *Explain-away* (masking the bins of narrow tracks) proved unnecessary.
  - *Shape* tests could not tell weak speech from a modem.
  - What works on the recordings is a **slow layer** (frames averaged over
    1 s) whose wide regions are accepted only when:
    - their power hardly changes from one 128 ms frame to the next (median
      change: speech about 4 dB, with pauses; a fading modem 0.4 to 0.6 dB);
    - their edges are sharp (a hump of noise has none);
    - no line stands 10 dB above them (a carrier, Morse, FSK tones), before
      acceptance only: a carrier that came up inside an accepted modem
      split it again.
  - Notches up to 300 Hz are bridged.
  - Result: the 14 labelled STANAG 4285 transmissions went from 17 pieces
    each to 6 on average, 9 of them to one emission. Every decode of the
    guard recordings is unchanged, and processing fell (fewer pieces to
    decode). Still in pieces: the very weak (1 to 6 dB), and pieces from the
    first ~5 s before a region is accepted.
  - The baud-line check can wait: the steadiness and edge tests alone left
    speech and Morse untouched on all the recordings.
  - **FCME floor: not needed.** The busiest 8 kHz segments of the
    recordings are 10 to 18 % occupied (worst frames 27 to 43 %), so the
    10th and 30th percentiles the floor uses are still noise.
- **Found on the way, for phase 3:** the Morse decoder reads 50 Bd 2-FSK
  (T-600, 6342-6504 kHz) as Morse sent by frequency shift and prints random
  letters. Which emissions get a decoding slot decides whether it shows.
- **Phase 2 done (2026-11-30), measured first and then changed where the
  measurements were wrong.**
  - Measuring sticks:
    - `testing/hf_channel` is a Watterson channel (ITU-R F.1487: two paths,
      Rayleigh fading with a Gaussian spectrum; quiet, moderate, disturbed,
      flutter).
    - `testing/signals` holds synthetic emissions, among them serial
      modems with root-raised-cosine pulses, frames and bursts, and 2G
      ALE's repeated words.
    - `tools/hfc_measure_bench` gives the error-versus-SNR curves
      (`docs/MEASUREMENTS.md`).
    - `hfc_eval` scores the measurements on emissions a decoder read or a
      label names.
  - What was wrong:
    - bursts counted as keying (HFDL and 3G ALE had no modulation, or OOK);
    - fading made 2G ALE multi-carrier or PSK, PSK31 Morse, and a carrier
      nothing;
    - a steady line in HFDL's band hid its 25 ms frame (50, 75 or 150 ms
      instead), and its beats made a 900 Bd line;
    - a band the detector gave too narrow cut off the rate's line (1000 or
      450 Bd for 1800).
  - What changed: see `core/README.md` (features) and the changelog.
  - Results:
    - On the simulated paths, the share measured right rose: HFDL 83 to
      99 %, 3G ALE 21 to 77 %, 2G ALE 11 to 72 %, PSK31 57 to 76 %, a
      carrier 27 to 63 %. Nothing fell (`docs/MEASUREMENTS.md`).
    - On the recordings: HFDL right on 8 of 12 decoded emissions (3), its
      frame on 8 (3), listed on 8 (2); 3G ALE right on 8 of 8 (2).
    - Decodes: 4:3 code 5 to 11 (T-600 tones now measured as FSK). Lost:
      QPSK63 garbage, Morse garbage, and three SITOR-B duplicates.
    - Processing: 2 % slower.
  - Not as planned:
    - **Squaring for the frame** was not needed: the frame was already
      found on weak modems (13 of the 14 labelled STANAG 4285
      transmissions, down to 1-6 dB). What hid it was steady lines, not
      the modulation.
    - **A second rate estimator** was not needed either: the wrong rates
      were explained by the band, beats and envelope steps, each now
      handled where it arises.
    - **Snapping rates** stays as it was: the catalogue's 3 % tolerance and
      the decoder host's own snapping cover it.
    - **The tone histogram with a comb search** became the one-tone-at-a-time
      test, on the tones the spectrum or its periodicity gives.
    - **Matching the catalogue on the necessary bandwidth** is left for
      phase 4's scoring: the band is now measured and logged
      (`band99_hz`, `band26_hz`, `band_estimated`) and shown in the
      emission's details, but no match is refused on it yet.
  - Still weak:
    - MFSK16 and Olivia on the disturbed path and in flutter (their tones
      are not found);
    - the per-tone rate of multi-carrier modems (CIS-12, 39-tone);
    - RTTY 75/850's rate in fading;
    - flutter in general (it destroys frames and rate lines);
    - a weak FSK signal's second tone is placed to within 10-20 % only.
- **Phase 3 done (2026-12-01), smaller than planned below.**
  - What was done (`core/src/decoder_host.cpp`; `core/README.md` and the
    changelog say how):
    - **The Morse band service** (R6's aim): when the sessions are full, a
      Morse decoder alone per emission, beyond `maxSessions` and up to as
      many again; sessions decoding Morse no longer count against the
      limit. No bank of 50 Hz channels: the detector already finds every
      station, and a Morse decoder per emission costs about 1.5 % of a
      core.
    - **Tracking a station across its pauses** (R5, for Morse only): the
      decoder already waited 90 s for the next emission within 25 Hz. Now
      the next one is also found by the last emission's frequency (while
      the decoder's tone is within 100 Hz of it), a session that adds
      Morse later takes the waiting decoder, and every
      piece gets the text read in it, not only the piece where the text
      check passed.
    - **The text check**: contest reports ("5NN15"), a contest's many short
      characters when the words are plausible, calls too short to be
      judged before ("CQ F4AIF F4AIF TEST"), and five-figure groups with a
      misread figure on a keyed tone; on T-600's FSK (a 4:3 detector
      beside it) only real words. PSK decoders stop on a keyed tone.
    - Of two Morse decoders waiting for the same station, the one that
      passed or found Morse sent by frequency shift goes on (the 4538 kHz
      station's two tones).
    - Strong stations whose key clicks widened their measured band get a
      Morse decoder (detected <= 150 Hz, 99 % band <= 1600 Hz).
  - Results on the 40 m contest recordings of 2026-11-29: emissions
    labelled 149 to 595 and 163 to 545, Morse decodes 453 to 1361
    and 449 to 1269; processing 144 % to 212 % and 205 % of a core
    there (58 % to 61-62 % over all whole-band recordings). The
    7016 kHz case (LZ5R, 7016.3 kHz) reads at least as much with the new
    decoder as with the old one (offline, its whole 120 s: "TEST LZ5R" and
    the exchanges in both, a few more characters right in the new).
  - Not done:
    - **Several speeds at once and a change-point test (R7, R8)**: carried
      across pauses, the decoder already reads the contest stations; a
      new station on the same frequency is read by the same decoder, its
      timing learnt again. Tried on 2026-12-02 and not kept: a "turn" (a
      mark after a pause of a second, the keyed tone 12 dB over the noise)
      whose speed was measured from it alone with the detection filter
      opened 2.2 times, taken over at once at 30 % off and the turn
      decided again from its start. Synthetic QSOs at 30 and 15 WPM went
      from 46 % of the characters wrong to none (16 and 28 WPM: 13 % to
      none; the benchmark 29.1 to 28.9 %), but on the user's contest
      recordings callsign-like and QSO words fell 3.8 % (40 m 5 %, 80 m
      10 % with more garbage): in a contest a turn changes every few
      seconds, and the filter opened at each one and the quick takeovers
      from a second of signs cost more than they gave. Done on 2026-12-05
      that way: a turn (keying after a second's silence) waits for 3 s of
      lookahead, its tone found again, its speed measured from a wide
      filter of its own (the decisions' filter left as it is) and taken at
      1.45 times off: QSO benchmark 34 % > 12 % of characters wrong, contest
      words +2.7 %.
    - **A callsign list (R9)**: none was chosen whose licence allows
      shipping it; the text is shown raw.
    - Other modes' pieces (PACTOR's cycle, ALE bursts) are not joined:
      not needed so far: an ARQ cycle's gaps (PACTOR 0.29 s, SITOR-A 0.24 s)
      are within the detector's 3 s hold, so its bursts are one emission.
  - Still weak:
    - the strong T-600 signal at 6504 kHz is still read as Morse (no 4:3
      code is found on it), and some keyed carriers' random letters, as
      before;
    - a contest band costs about two cores at full speed (the session
      limit limits it);
    - whether the strong contest stations now come out live is for the
      installer on the SDR PC to show.

- **Phase 4 done (2026-12-01), in part as planned.**
  - **Correlators on known sequences (R10)**: STANAG 4285's synchronisation
    and MIL-STD-188-110A's probes (`core/include/hfc/serial_modem.hpp`), on
    differential symbols folded at the pattern's period (no carrier or
    frequency search). STANAG 4285's sequence was checked on the 14
    labelled transmissions (all recognised); 110A's follows Willt125's
    MIT-licensed transcription of the standard and was recognised 14 times
    on the recordings, 10 of them where the meter also measured its frame.
    STANAG 4529 and 4539 (2026-12-04, from the wiki's samples, downloaded
    with the user's leave): 4529 sends 4285's sequence at 1200 Bd every 256
    symbols; 4539's mini-probe is the 16-symbol Frank sequence sent
    cyclically, 31 symbols after every 256 data symbols. Recognised on 3 and
    2 of the 5 samples each (two more too short for the checks).
  - **110A's preamble, read (2026-12-02)**: the data rate and interleaver
    from D1 and D2, and the countdown, as Willt125's transcription gives
    them; found on 3 transmissions of the user's recordings (600 bps long,
    1200 bps long, 75 bps short), where the counts fall by one a segment as
    the transcription reads them (not as the standard's Table XII prints
    them). 110A at 75 bps, which has no probes, is found by it alone.
  - **Demodulating STANAG 4285 (2026-12-02)**, the plan's "afterwards":
    for its data mode, decoded in every mode with the decoded bits encoded
    again; the mode whose code words fit is named (600 bps with the long interleaver on 28 transmissions (4.6 to 10.3 MHz), 1200 bps with it on 14 (4.64, 6.39, 8.55 and 14.54 MHz), and 600 bps with the short interleaver on 2 (7.51 and 6.76 MHz), up to 100 % of the bits agreeing on the
    user's recordings). The traffic is not shown. 110A's data is not
    demodulated: its preamble names its mode.
  - **PACTOR-I by its rhythm**: ARQ burst periods are measured (SITOR-A
    450 ms, PACTOR 1.25 s) and matched in the catalogue (`burst_ms`).
    No PACTOR or SITOR-A was found on the recordings.
  - **CODAN** stays catalogued as before (no public specification).
  - **Scoring as probabilities (R12)**: `Catalogue::score`, a naive Bayes
    over the measured parameters with mode priors, the amateur bands and
    the frequency lists, fitted to the decoded emissions of the recordings.
    The likeliest mode was right for 94 % of STANAG 4285, 88 % of the Morse
    measured as OOK, 67-100 % of HFDL, SITOR-B, DSC and 2G ALE; of the 1057
    emissions named at 80-90 %, 99 % right. The per-parameter weights are
    global, not per SNR from phase 2's curves (too few decoded emissions to
    fit them).
  - Still weak: 3G ALE is never named first (every 2400 Bd modem shares
    its measurements); a modem at the edge of an emission that later grew
    wide can name it; two transmissions the detector made one emission get
    the label of the first recognised.

- **Phase 5 done in part (2026-12-01), after the user's test of the phase 3
  installer.**
  - Their 572 recordings of 2026-12-01 first: naval Morse that never
    passed the text check in short emissions (five-figure groups, "VVV ...
    QSA"), and narrow emissions measured over a band wider than their
    channel ("418 tones"): both fixed (changelog). A coast station's marker
    at 4209.5 kHz (100 Bd FSK reversals and a Morse call sign, "TAH") stays
    unnamed: two kinds of signal in one emission.
  - **Site interference model (R11)**: `core/include/hfc/interference.hpp`.
    Steady narrow lines kept, combs fitted (4 lines or more, within 8 Hz),
    merged across bands into one comb when one spacing within 10 ppm of a
    whole number of hertz fits them all and each band's own lines; lines on
    a comb labelled "Interference", never hidden, never keyed or decoded
    ones; kept between runs, forgotten after 7 days unseen. The recordings
    show three combs: a 4 kHz source's harmonics (k x 3999.994 Hz, its
    clock 1.5 ppm off the receiver's), 8000 k + 600 Hz and 8000 k + 5200 Hz
    (drifting by up to 10 Hz in an hour). Corrected on 2026-12-02, after a
    replay of the user's lines in time order: the spacing across HF fitted
    rather than rounded to a whole number (which left the 4 kHz harmonics
    15 Hz off at 10 MHz and kept the 8 kHz comb from joining across
    bands), lines and combs following a drift, and a far line on a band's
    progression no longer keeping that band's comb from being found.
    Lines with 50/100 Hz sidebands as evidence of their own: checked on
    2026-12-05 and not added: in the spectra (about 1 Hz bins) of 40 of the
    user's whole-band recordings, the known comb lines had peaks at +-50 or
    +-100 Hz as often as at +-37 or +-73 Hz (45 % both), the other lines less
    (16 % against 25 %): no sign of mains at this site. Not done: lines
    switching on and off together; the antenna-off check.
  - **Scheduling (R14)**: a comb's lines end their decoder sessions once
    measured (8 s), and get no other; the automatic recorder leaves alone
    an emission starting on a line measured there before, on a comb (100
    of the 547 automatic recordings of 2026-12-01 were made for such
    lines; their six places were taken meanwhile). Not skipped unmeasured
    by the decoders: the 4 kHz harmonics pass within a few hertz of
    stations on round frequencies (the 10 MHz standard frequency, naval
    Morse at 10332 kHz), which only measuring (keying) or a listing tells
    apart. Not done: the
    priority of heavy decoders by likelihood, value, novelty and time left:
    nothing on the recordings showed the sessions short for want of it
    since phase 3's Morse band service.

## What the report gets right, and where it needs correcting

Checked against the code:

- **The 5161 kHz signal is not CIS-36-50.** The report is right that a 2.5 kHz, 2400 Bd PSK signal
  cannot be CIS-36-50. The catalogue is correct already (its CIS-36-50 entry is 2-FSK at 50/100 Bd).
  The wrong name was in the research prompt. The signal is a serial-tone PSK modem: STANAG 4285,
  STANAG 4539 or MIL-STD-188-110. The correlators of phase 4 will tell which. No catalogue change is
  needed.
- **R7 (Bayesian Morse) is half there.**
  - `core/src/cw.cpp` already fits the noise and key-down levels around each moment (an exponential
    plus a Rician mixture: the role of the report's EM step). It also re-measures the speed when
    another station takes over.
  - What is missing:
    - weighing several speeds at once, instead of committing to one;
    - an explicit change point that starts a new "over", with its own speed, level and offset.
- **R3 (noise floor).** Today's floor is P30 + (P30 − P10) per ~8 kHz segment: an order statistic
  already, but one that rises in a crowded segment. FCME is worth measuring against it, not assumed
  better.
- **R4 (frame period).** STANAG 4285's 106.7 ms frame is already found on strong signals (the table
  shows "frame 106.7 ms · STANAG 4285?"). The gain to expect is on weak signals, from the
  squared/4th-power signal and from band-limiting first.
- **R13 (bandwidth).** The detector already measures the 99 % band. What is missing:
  - subtracting the noise per bin;
  - masking neighbours;
  - the −26 dB band;
  - a "valid / estimated" flag when the SNR is too low for a 99 % figure (below about 30 dB peak).
- **Licences.**
  - This repository has no licence file.
  - Copying GPL-3.0 code (SparkGap, hcab14 signal-analysis, hf-0.8) would make the whole program
    GPL-3.0.
  - MIT code (Willt125 MIL-STD-188-110, ggmorse) can be used either way.
  - Without a decision, the plan below writes its own code from the standards and papers, and
    reads GPL code only as a reference.
- **No internet on the SDR PC.** Anything the program needs, such as a callsign list (MASTER.SCP),
  must ship in the installer, and its licence must allow that.

## Rule for every change (from the 2026-11-29 lesson)

A change that helps one signal must not cost others. Every phase is measured on the same recordings
before and after, and goes no further if any of these get worse:

- voice recognitions on `2026-11-29T18-19-00_unknown_7276.1kHz` (41 today);
- Morse characters on `2026-11-16T12-07-52_unknown_7074.8kHz` and the 80 m recordings of 2026-11-20;
- every decode count on the 7 older recordings and the 25 of 2026-11-29;
- the 159 tests.

Each phase ends with a new installer for testing on the SDR PC. Nothing is committed until you
approve it.

## Phase 0: measuring stick (R1)

The scripts used so far live in a temporary folder. Make them part of the repository:

- `tools/eval/` (Python, run offline) plays every recording at full speed into a database. It then
  reports, per recording and in total:
  - emissions;
  - fragmentation (emissions per real transmission);
  - merges;
  - carriers;
  - symbol rates found;
  - decodes per decoder;
  - Morse characters;
  - voice recognitions.
- It also compares two runs and prints what got worse, so a regression is seen at once.
- **Labels.**
  - Labels are kept beside the recordings in `/recordings`, never in Git, as SigMF annotations.
  - Labelling is done here, from the decodes and the spectra: for each real transmission, its
    band, time and what it is.
  - You only review the doubtful ones.
- **One recording with the antenna disconnected (or a 50 Ω load)** would show exactly which lines
  are local interference: the ground truth for phase 5. Only you can make it.

Done when one command gives the baseline figures for all 32 recordings.

## Phase 1: detection at two time scales (R2, R3, hysteresis)

This targets the weak wide modems that come out in pieces, without the narrow-signal losses of
2026-11-29.

1. **Narrow layer:** the 0.128 s frames, as today.
2. **Wide layer:** the same frames averaged over about 1 s.
3. **Explain-away.** Before wide regions are formed, the bins of confirmed narrow tracks (plus 1–2
   bins) are replaced by the floor. A wide region therefore cannot swallow Morse or voice formants.
   This is the step the reverted change lacked.
4. **Acceptance.** A wide region becomes an emission only if:
   - it is flat inside, with steep edges (a modem's shape, unlike voice); **and**
   - within 2–3 s, it shows a symbol-rate or frame line (from phase 2's estimator, run cheaply on
     the region).
5. **Hysteresis.** A wide emission keeps going while it stays above floor + 1.5 dB, so a 7–9 dB
   modem in fading does not flicker into pieces. Holes under 300 Hz left by masked narrow signals
   are bridged.
6. **FCME floor.** Measured against today's percentile floor on the recordings; kept only if it
   does better.

Done when:
- the 5161 kHz modem is one emission (fragmentation ≤ 0.2);
- the voice and Morse figures above are unchanged.

## Phase 2: better measurements (R4, R13)

- **Symbol rate:**
  - the line in the spectrum of |x|² after band-limiting to the occupied band, refined by
    interpolating its peak;
  - checked against a second estimator (autocorrelation with zero crossings);
  - a confidence from the peak-to-median ratio: below about 6 dB, report no rate rather than a
    wrong one;
  - snapped to the usual HF rates only when within tolerance.
- **Frame period:** autocorrelation of the squared or 4th-power signal, which strips PSK modulation
  and shows the known sequence's repetition on weak signals.
- **Bandwidth per ITU-R SM.443:**
  - averaged spectrum, noise subtracted, neighbours masked;
  - 99 % band and −26 dB band;
  - "estimated" when the SNR is too low;
  - catalogue matching on the necessary bandwidth (e.g. baud × 1.25 for PSK).
- **FSK and MFSK tones:** a histogram of the instantaneous strongest tone (drift-corrected), and
  the spacing found by a comb search.
- **Tests:** synthetic signals through a Watterson HF channel (a C++ simulator of about 200
  lines, in `testing/`), giving error-versus-SNR curves for baud, bandwidth and tones. These curves
  feed phase 4's scoring.

## Phase 3: Morse as a band service (R5–R9)

This targets contest Morse that stays "unknown" live, the 48-session limit, and callers taking
turns.

- **Transmission tracker above emissions (R5).**
  - Pieces of one station, split at its pauses, are joined by frequency (±30 Hz), level, speed and
    family.
  - Gaps are timed per mode (Morse 8–15 s, PACTOR's 1.25 s cycle, ALE bursts).
  - Two or three hypotheses are kept until the next piece decides.
- **Morse front end (R6).**
  - A bank of ~50 Hz channels over the Morse parts of the band, with a light decoder state per
    trace.
  - These states do not count against the 48 heavy sessions. Those stay for modems, voice and so
    on.
- **Decoder (R7, R8).**
  - The existing Viterbi decoder, with several speeds weighed at once.
  - A change-point test on level, offset and speed, after a word space, starts a new "over" with
    fresh priors. A returning station is recognised by its fingerprint.
  - Test case: the 7016.6 kHz contest case, where the old decoder read more.
- **Callsigns (R9).**
  - Callsign candidates are checked against a callsign list and pattern rules.
  - One-character corrections are weighted by Morse similarity.
  - A call counts as heard only after it repeats.
  - The raw text is always shown; corrections serve the classification and confidence only.
  - The list must ship in the installer and its licence must allow that.

Done when:
- the strong contest stations of 2026-11-29 come out as Morse live (not only offline);
- no Morse is lost for lack of sessions;
- the 7016.6 kHz case reads at least as much as the old decoder.

## Phase 4: naming the exact mode (R10, R12)

- **Correlators on known sequences:**
  - STANAG 4285: 80-symbol sync every 106.67 ms;
  - STANAG 4529: 1200 Bd, 213.33 ms;
  - STANAG 4539 / 110 App C: 287-symbol frames, preamble every ~8.6 s;
  - MIL-STD-188-110A serial: preamble, then its known blocks, giving rate and interleave.

  These work below the SNR at which baud or bandwidth can be measured. They are written from the
  standards (the MIT Python code of Willt125 is a reference that may be used).
- **PACTOR-I** by its 1.25 s burst-and-reply rhythm.
- **CODAN** stays "CODAN-like", with lower confidence (no public specification).
- **Catalogue scoring as probabilities.**
  - Each measurement is weighed by how far off it may be at that SNR and duration (from phase 2's
    curves). A missing measurement counts as unknown, not as a mismatch.
  - Correlator hits weigh strongly.
  - The output is the top 3 with probabilities, or "unknown" when nothing fits well.
  - The weights are calibrated on the labelled recordings.
- **Afterwards (separately, larger):** actually demodulating STANAG 4285 / 110A. That needs an
  equaliser, and only makes sense once the correlators show how much of that traffic you receive.

## Phase 5: interference and scheduling (R11, R14)

- **Site interference model.**
  - A long-term inventory of steady lines, with combs fitted (f = k·f0).
  - Members of a comb, and lines with 50/100 Hz sidebands, are labelled local interference,
    including when they switch on and off together.
  - Labelled, never hidden. Never applied to a line with keying or a symbol rate.
  - Expires when unseen for days.
  - The antenna-off recording of phase 0 checks it.
- **Decoder scheduling in tiers:**
  - interference and carriers get no session;
  - cheap checks (baud, frame, correlators, FT8/WSPR slots) always run;
  - heavy decoders (equalised modems, Whisper, DRM) by priority: likelihood of decoding × value ×
    novelty × time left, with 10–20 % kept for rare modes.

## Later, only if needed

- **ML second opinion (R15):**
  - a small CNN (about 550k parameters, ONNX Runtime on the CPU) as one more input to phase 4's
    scoring, for modes with no structure to correlate (Olivia, Contestia, MT63, voice versus
    data);
  - `tools/ml` already trains the family trees, so the data generator can be extended there.
- **A learned spectrogram detector (YOLO-type):** only if phase 1 stops improving. There is no
  suitable HF training set.

## Decisions needed from you

1. **Licence.** May the program become GPL-3.0, so that GPL code (SparkGap's Morse skimmer, the
   STANAG 4285 frame detector) can be reused? Otherwise everything is written here, which is
   slower but leaves the licence open.
2. **An antenna-off recording** (or one with a 50 Ω load), a few minutes over the usual band, for
   the interference ground truth.
3. **Order.** Recommended: phases 0 → 1 → 2 → 3 → 4 → 5, testing the installer on the SDR PC after
   each.
