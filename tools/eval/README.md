# tools/eval: measuring a change on real recordings

`hfc_eval.py` plays recordings through `hf_classifier` at full speed, one log
database each, and measures what came out. It also compares two runs and
says what got worse. Every change to detection or classification is checked
this way before it is kept: a change that helps one signal must not cost
others (on 2026-11-29 a detector change that joined a weak modem cost a
sixth of the voice recognitions on a busy band, and was undone).

Python 3, standard library only. The recordings and their labels stay in
`recordings/` (never in Git); the results go wherever `--out` says (best
outside OneDrive: each run writes a database per recording).

## Use

Build, keep a copy of the program to compare against (the build folder is
overwritten by the next build), and run both:

```
python tools/eval/hfc_eval.py run --bin C:\src\hf-eval\bin_base --out C:\src\hf-eval\base --set guard -j 2
python tools/eval/hfc_eval.py run --bin C:\src\hf-build\Release --out C:\src\hf-eval\new --set guard -j 2
python tools/eval/hfc_eval.py compare C:\src\hf-eval\base C:\src\hf-eval\new
python tools/eval/hfc_eval.py report C:\src\hf-eval\new [--detail]
```

`--bin` is the folder of `hf_classifier.exe` (with its DLLs). `--set` is a
set of `sets.json` (it can be given more than once); `--match` takes
recording names with wildcards instead. `-j` runs that many recordings at
once (each uses several cores; 2 on a 4-core PC). The settings are
`settings.json` (decoding as installed, automatic recording off), or
`--settings`.

`compare` exits 1 when something got worse:
- fewer decodes of any decoder;
- 2 % fewer Morse characters;
- a labelled transmission no longer found, in more pieces, merged with
  another, or no longer recognised;
- processing over 20 % slower. Runs made while other runs use the cores
  measure slower: compare times only between runs made alike.

Morse text that changed is also shown as a similarity, by frequency. Not
every decode is right: when the counts move, read the text (garbage read
from an FSK signal as Morse is not a loss).

## Sets (`sets.json`)

| Set | What |
|---|---|
| `guard` | What a detector or classifier change must not lose: SSB voice on a busy 40 m band (41 recognitions), Morse on 40 m and 80 m (contest, net), NAVTEX |
| `wide` | Weak serial modems (STANAG 4285) that came out in pieces, labelled; and recordings where the slow layer accepts regions |
| `older7` | The seven recordings every change was checked on from 2026-11-27 |
| `nov29` | The whole-band recordings of 2026-11-29 |
| `all` | Every whole-band recording |
| `auto` | The automatic recordings (one emission each) |
| `dec01` | The whole-band recordings of 2026-12-01 (the user's test of the phase 3 installer) |
| `dec01auto` | The automatic recordings of 2026-12-01, kept beside the whole-band ones (so in `all` too) |

## What is measured

Per recording, and in all:

- **emissions**, and **chains**: emissions on the same band less than 10 s
  apart counted as one. Many emissions in few chains means signals broken
  into pieces.
- **long**: emissions of 5 s or more, 10 dB or more; **unread** of them.
- **carriers**, **with a rate** (a symbol rate measured), **wide** (1.5 kHz or
  wider) and their chains.
- **decodes** per decoder, **Morse characters**, **voice** recognitions.
- **processing**: the program's own figure, seconds of processing for the
  seconds of IQ.
- **measurements on emissions of a known mode**: those a decoder read
  (HFDL: PSK, 1800 Bd, 25 ms frame; 3G ALE: PSK, 2400 Bd; 2G ALE: MFSK, 125
  Bd, 250 Hz; SITOR-B and DSC: FSK, 100 Bd, 170 Hz; T-600's 4:3 code: FSK;
  PSK31/63; Morse: OOK; STANAG 4285 and MIL-STD-188-110A as their
  recogniser names them), and those covering half the band or more of a
  label whose `expect` gives a modulation. Per kind: how many have the right
  modulation, rate (3 %), frame (2 %) and tone spacing (6 %), a wrong rate
  or another frame, the mode among the likeliest ones (`listed`), and the
  mode first and likelier than "none of the catalogue's" (`first`, from the
  probabilities). `compare` calls fewer right, or more wrong, worse.

## Labels

`recordings/labels/<recording>.json` says what is really in a recording (for
a recording in a subfolder, `/` becomes `__`):

```json
{
  "recording": "2026-11-29T18-36-13_tur600_5155.3kHz",
  "items": [
    {"class": "wide-modem", "lo_hz": 5160700, "hi_hz": 5163300, "start_s": 0, "end_s": 60.5,
     "note": "STANAG 4285 5161.9 weak (4-8 dB)",
     "expect": {"label": ["4285"], "modulation": "PSK", "baud": 2400}}
  ]
}
```

Frequencies are RF in Hz, times are seconds from the recording's start (its
SigMF capture time). Per label:
- **found**: emissions on its band cover at least half its time;
- **pieces**: how many emissions there are on it (one is right);
- **merged**: one of them also covers another label;
- **band**: how far the longest one's edges are from the label's;
- **right**: whether one of them is what `expect` says:
  - a word in its label, or a decoder that read it (`"decoder": ["CW"]`);
  - or the modulation, and the symbol rate within 3 %.

The labels so far (2026-11-30) are the STANAG 4285 transmissions of six
recordings. Each was measured from 1 s spectra (band, on-time), and the
106.67 ms frame was found on its pieces.

## Figures (`figures`)

```
python tools/eval/hfc_eval.py figures RUN_NOV RUN_DEC01 ... [--md FILE]
```

How often the program names an emission's family and mode right from what
it measures alone (the meter's modulation, the learned family model, the
catalogue's probabilities), on the emissions whose mode is known for sure:
a decoder whose reading checks itself (a CRC, a code, a waveform's known
symbols), a decoder whose text reads like the service's traffic (marked
"text"), Morse with at least two real words, or a label. Each run folder is
one column (its name after the first `_`). The tables, and how to read
them, are in `docs/FIGURES.md`.
