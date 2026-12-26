# How often the program names a signal right: figures from real recordings

Roadmap Phase 2 asks for figures from real reception instead of synthetic
signals and short wiki clips. This page has them for 0.7.0, on one user's
recordings (an RSPduo with the desktop SDRconnect, HF, November and
December 2026). It is remade with:

```
python tools/eval/hfc_eval.py run --bin BUILD\Release --out RUN --set NAME
python tools/eval/hfc_eval.py figures RUN_NOV RUN_DEC01 RUN_DEC04 RUN_DEC04AUTO --md figures.md
```

## What is scored, and against what

Every emission gets, from what is measured on it alone (none of these looks
at what a decoder read):

- **the meter's modulation**: OOK, FSK, MFSK, PSK, multi-carrier, carrier,
  or none (`core/src/features.cpp`);
- **the learned family model**'s family and whether it is sure
  (`core/src/family_model.cpp`, trained on the Signal Identification Wiki's
  samples, not on these recordings);
- **the catalogue's probabilities** for its modes and for "none of them"
  (`core/src/catalogue.cpp`). Its family is the family whose modes add up
  to the most, if that is more than "none"; its mode is the likeliest mode,
  if likelier than "none".

The truth is the mode of emissions known for sure:

- **a decoder whose reading checks itself**: a CRC or an error-correcting
  code (HFDL, 2G ALE, DSC), or the waveform's known symbols found by
  correlation (STANAG 4285, STANAG 4539, MIL-STD-188-110A, 3G ALE);
- **a decoder whose text must read like the service's traffic** (SITOR-B
  and NAVTEX, RTTY, the 4:3 code): weaker, marked "text" in the tables;
- **Morse** only where the decoder read at least two words that are
  callsigns, five-figure groups or the usual Morse words (CQ, DE, 5NN, TU
  ...). Garbage read from noise or a carrier does not count;
- **labels** written by hand from spectra and measured frame periods
  (`recordings/labels`), for emissions no decoder read: weak STANAG 4285
  modems.

FT8, FT4 and WSPR are decoded in channels of their own, not on the
detector's emissions, so they are not in these tables.

Since 0.7.0 an emission that ended as part of another (`merged_into` in
the log: a weak modem's piece reported before the slow layer saw the
whole modem, a tone of an FSK signal) is not scored unless something was
decoded from it: the emission it became part of is scored instead. Runs
made with 0.7.0 have no such column, and every emission is scored.

## Read the figures with these limits

- **The truth is biased towards what decodes**: strong, clean signals of
  modes the program decodes. Voice, broadcasting, carriers and the many
  signals nothing reads have no truth here; what the program says about
  them is shown only as shares (the last table).
- **Precision is among emissions with a truth only.** An emission called
  PSK that nothing decoded is not counted as wrong or right.
- **Not held out.** Several of the catalogue's measured values (frame
  periods, the weights of its probabilities) and the meter's thresholds were
  set on the November recordings. December's (1 and 4 December) were used
  to check changes, seldom to set a value, so they are the fairer test. The
  tables are per set.
- **One PC, one antenna, a few weeks.** Other places, bands and seasons may
  differ.

## Figures for 0.7.0

Run on 2026-12-08 with the 0.7.0 candidate: the November recordings (88,
of whole bands), 1 December (25), 4 December (30 of whole bands, and 1,214
made automatically by the program, `dec04auto`: those are biased towards
what the program already decoded or found, since that is what made it
record).

**In short:**

- The meter names a family for fewer than half of all emissions (none for
  53-64 % of them, per set): mostly short, weak or crowded ones, which
  have no truth here either.
- Where the mode is known, the catalogue names the right family for 84 % of
  Morse, 76 % of FSK, 48 % of MFSK and 85 % of PSK emissions (73 % on
  average over the four), and is almost never wrong when it does: of what
  it calls PSK, 100 % is; Morse 96 %, FSK 77 %.
- **Its probabilities can be trusted when high**: 99 % right at 0.8 or
  more (937 emissions), 91 % at 0.6-0.8, but only 54-60 % below 0.6.
- **The learned family model is weak on real signals** (51 % on average;
  PSK 42 %, MFSK 13 %), except when it says it is sure (86 % right). The
  window shows it marked as unsure otherwise.
- **The weakest modes**: 2G ALE (48 % named exactly: the detector often
  splits it into one or two of its eight tones), 3G ALE (0 %: its 2400 Bd
  PSK fits three modes alike, and nothing measured tells its bursts from
  the two STANAG modems), STANAG 4539 (0 of 6), and weak STANAG 4285 that
  nothing decodes (42 %).

The tables below are those of the run; the columns are the sets.

Emissions measured: 21412; with a known mode: 1292 (6 %).

### Where the truth comes from

| Source | Family | How it is checked | dec01 | dec04 | dec04auto | nov | All |
|---|---|---|---|---|---|---|---|
| CW | OOK | words | 16 | 28 | 84 | 435 | 563 |
| 4:3 code | FSK | text | 10 | 10 | 16 | 11 | 47 |
| DSC | FSK | code | 2 | 2 | 2 | 3 | 9 |
| RTTY 45.45/170 | FSK | text | 0 | 0 | 0 | 3 | 3 |
| RTTY 50/450 | FSK | text | 0 | 5 | 12 | 0 | 17 |
| SITOR-B | FSK | text | 4 | 3 | 1 | 65 | 73 |
| ALE 2G | MFSK | code | 5 | 1 | 10 | 7 | 23 |
| ALE 3G | PSK | code | 5 | 10 | 4 | 10 | 29 |
| HFDL | PSK | code | 0 | 30 | 11 | 15 | 56 |
| MIL-STD-188-110A | PSK | code | 18 | 11 | 31 | 19 | 79 |
| STANAG 4285 | PSK | code | 14 | 62 | 145 | 114 | 335 |
| STANAG 4539 | PSK | code | 0 | 3 | 2 | 1 | 6 |
| label: STANAG 4285 | PSK | label | 0 | 0 | 0 | 52 | 52 |

### The meter's modulation

Rows: the truth; columns: what was said.

| Truth | n | OOK | FSK | MFSK | PSK | multi-carrier | carrier | none | Recall |
|---|---|---|---|---|---|---|---|---|---|
| OOK | 563 | 470 | 8 | 2 | 8 | 0 | 0 | 75 | 83 % |
| FSK | 149 | 11 | 109 | 0 | 14 | 0 | 4 | 11 | 73 % |
| MFSK | 23 | 0 | 0 | 8 | 6 | 2 | 0 | 7 | 35 % |
| PSK | 557 | 2 | 0 | 0 | 484 | 5 | 0 | 66 | 87 % |

Macro recall (families with a truth): 70 %. Precision, among these emissions: OOK 97 % (483); FSK 93 % (117); MFSK 80 % (10); PSK 95 % (512); multi-carrier 0 % (7).

Recall by mean SNR:

| Truth | < 3 dB | 3-10 dB | >= 10 dB |
|---|---|---|---|
| OOK | - | 74 % (19) | 84 % (544) |
| FSK | - | 48 % (23) | 78 % (126) |
| MFSK | - | 17 % (12) | 55 % (11) |
| PSK | 89 % (18) | 87 % (333) | 86 % (206) |

### The learned family model

Rows: the truth; columns: what was said.

| Truth | n | OOK | FSK | MFSK | PSK | multi-carrier | analogue | sweep/pulse | Recall |
|---|---|---|---|---|---|---|---|---|---|
| OOK | 563 | 423 | 64 | 5 | 8 | 16 | 31 | 16 | 75 % |
| FSK | 149 | 13 | 113 | 3 | 18 | 1 | 0 | 1 | 76 % |
| MFSK | 23 | 0 | 0 | 3 | 6 | 11 | 0 | 3 | 13 % |
| PSK | 557 | 9 | 7 | 0 | 233 | 159 | 12 | 137 | 42 % |

Macro recall (families with a truth): 51 %. Precision, among these emissions: OOK 95 % (445); FSK 61 % (184); MFSK 27 % (11); PSK 88 % (265); multi-carrier 0 % (187); analogue 0 % (43).

Recall by mean SNR:

| Truth | < 3 dB | 3-10 dB | >= 10 dB |
|---|---|---|---|
| OOK | - | 21 % (19) | 77 % (544) |
| FSK | - | 17 % (23) | 87 % (126) |
| MFSK | - | 8 % (12) | 18 % (11) |
| PSK | 17 % (18) | 29 % (333) | 65 % (206) |

When the model says it is sure: 528 emissions, right on 86 %.

### The catalogue's likeliest family (its modes' probabilities summed)

Rows: the truth; columns: what was said.

| Truth | n | OOK | FSK | MFSK | PSK | multi-carrier | none | Recall |
|---|---|---|---|---|---|---|---|---|
| OOK | 563 | 474 | 11 | 5 | 1 | 3 | 69 | 84 % |
| FSK | 149 | 20 | 113 | 1 | 0 | 0 | 15 | 76 % |
| MFSK | 23 | 0 | 7 | 11 | 0 | 0 | 5 | 48 % |
| PSK | 557 | 2 | 16 | 0 | 473 | 1 | 65 | 85 % |

Macro recall (families with a truth): 73 %. Precision, among these emissions: OOK 96 % (496); FSK 77 % (147); MFSK 65 % (17); PSK 100 % (474); multi-carrier 0 % (4).

Recall by mean SNR:

| Truth | < 3 dB | 3-10 dB | >= 10 dB |
|---|---|---|---|
| OOK | - | 79 % (19) | 84 % (544) |
| FSK | - | 52 % (23) | 80 % (126) |
| MFSK | - | 50 % (12) | 45 % (11) |
| PSK | 94 % (18) | 84 % (333) | 85 % (206) |

### The exact mode

| Truth | n | Likeliest is right | Among the consistent | Likeliest is another mode | None likelier |
|---|---|---|---|---|---|
| ALE 2G | 23 | 48 % | 61 % | 17 % | 35 % |
| ALE 3G | 29 | 0 % | 62 % | 7 % | 93 % |
| CW | 563 | 84 % | 84 % | 3 % | 13 % |
| DSC | 9 | 78 % | 100 % | 11 % | 11 % |
| HFDL | 56 | 89 % | 98 % | 2 % | 9 % |
| MIL-STD-188-110A | 79 | 82 % | 82 % | 0 % | 18 % |
| RTTY 45.45/170 | 3 | 0 % | 0 % | 100 % | 0 % |
| RTTY 50/450 | 17 | 53 % | 53 % | 41 % | 6 % |
| SITOR-B | 73 | 79 % | 90 % | 11 % | 10 % |
| STANAG 4285 | 335 | 94 % | 94 % | 1 % | 5 % |
| STANAG 4539 | 6 | 0 % | 50 % | 0 % | 100 % |
| label: STANAG 4285 | 52 | 42 % | 42 % | 2 % | 56 % |

How far the likeliest mode's probability can be trusted (emissions where a mode was likelier than none):

| Probability | n | Right |
|---|---|---|
| 0.0-0.2 | 0 | - |
| 0.2-0.4 | 62 | 60 % |
| 0.4-0.6 | 13 | 54 % |
| 0.6-0.8 | 45 | 91 % |
| 0.8-1.0 | 937 | 99 % |

### What is said about every emission

| Said | dec01 | dec04 | dec04auto | nov |
|---|---|---|---|---|
| meter: OOK | 7 % | 6 % | 9 % | 21 % |
| meter: FSK | 3 % | 3 % | 2 % | 2 % |
| meter: MFSK | 0 % | 1 % | 3 % | 1 % |
| meter: PSK | 31 % | 30 % | 14 % | 16 % |
| meter: multi-carrier | 1 % | 1 % | 2 % | 1 % |
| meter: analogue | 0 % | 0 % | 0 % | 0 % |
| meter: carrier | 2 % | 5 % | 4 % | 3 % |
| meter: sweep/pulse | 0 % | 0 % | 0 % | 0 % |
| meter: none | 55 % | 53 % | 64 % | 56 % |
| a mode likelier than none | 24 % | 26 % | 21 % | 39 % |

## Since 0.7.0

| Change | What it did to the figures |
|---|---|
| Two or three keyed tones are Morse (`core/src/features.cpp`) | Morse named by the meter 83 % > 89 %, by the catalogue 84 % > 89 % (its precision unchanged, 97 % and 96 %); exact mode CW 84 % > 89 %. Good Morse words in November 5504 > 5528, December unchanged |
| 3G ALE comes in bursts, the serial modems do not (`catalogue/modes.json` `envelope`, `core/src/catalogue.cpp`) | 3G ALE named exactly 0 % > 52 % (another mode named 7 %, unchanged); every other row the same. On these recordings 15 of 18 3G ALE emissions at 2400 Bd were bursty, none of 144 STANAG 4285, 4539 and MIL-STD-188-110A |
| Pieces that become part of a wider emission say so (`merged_into`; `core/src/detector.cpp`, `core/src/store.cpp`) | 9,493 of the 27,424 emissions (35 %) were such pieces, 392 of them with something decoded. Left out of the figures: emissions measured 21,411 > 16,155; with a known mode 1,293 > 1,273 (20 labelled pieces of weak STANAG 4285, of which it now has 32 emissions, 38 % named right); the rest within a point. Every decode the same |
| Wide signals one emission each, modems by their frames, weak Morse (`core/src/wide_signal.cpp`, `core/src/detector.cpp`, `core/src/cw.cpp`; run 2026-12-15) | More emissions have a truth, and weaker ones: 1,273 > 1,449 (Morse read with words 564 > 707, STANAG 4285 335 > 398, MIL-STD-188-110A 79 > 82). On them the meter names Morse 89 % > 87 % (precision 97 % > 98 %), PSK 88 % > 91 %, MFSK 35 % > 30 % (23 emissions); the catalogue Morse 89 % > 87 %, PSK 86 % > 88 %. Exact mode: CW 89 % > 87 %, STANAG 4285 94 % > 90 %, MIL-STD-188-110A 82 % > 78 %, 3G ALE 52 % > 53 %, 2G ALE 48 % > 45 %, HFDL 89 % > 91 %. The 32 labelled pieces of weak STANAG 4285 are now part of their modems (one left). Good Morse words in November 5,317 > 6,352 |

## What the figures say to work on

1. **3G ALE** (done since 0.7.0, 52 %): the rest are measured as another
   family (100 Bd FSK, nothing) or are long and steady.
2. **2G ALE in pieces**: one emission for its eight tones, so that the
   meter sees the 8-FSK; its 392 ms frame is measured even on a piece.
3. **Weak serial modems** (the labelled STANAG 4285, 38 % of 32): the
   pieces before the slow layer accepts the modem are now marked as its
   own; what is left are pieces after it lost the modem (on 8409 kHz from
   66 s to the end), too short or narrow to show the frame: the slow layer
   should take a modem it had back sooner.
4. **The learned family model**: retrained on these recordings (November
   to train, December to test), or shown only when it is sure.
5. **Voice and broadcasting** have no truth yet: a few recordings labelled
   by ear would give them one.
