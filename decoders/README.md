# decoders: copies of your existing decoders

The decoders this program runs on emissions it can decode. They are copied,
unchanged, from the author's SDRuno plugin repositories; their documentation, design
notes and measured results stay there.

| Folder | From | Commit | Library | Decodes |
|---|---|---|---|---|
| `navtex/` | `SDR_plugin_NAVTEX` `core/` | dd57b4dded9f842afb7a4d119ce141d28e233221 | `navtex_core` | NAVTEX, SITOR-B, RTTY / any FSK, ALE 2G/3G/4G |
| `morse/` | `SDR_plugin_OOK` `core/` | 9a6fd13cfcbf2b6a65b69437856a550555d38830 | `morse_core` | Morse (CW), 5–50 WPM: no longer used for decoding here (see below); its code table and signal generator are |
| `psk/` | `SDR_plugin_PSK` `dsp/` (without `AudioInput.h`, which is plugin glue) | 717a132e6994df3098911429d5de0b9ad960a1d3 | `pskdsp` | BPSK31, BPSK63, BPSK125, BPSK250, BPSK500; QPSK31, QPSK63, QPSK125, QPSK250, QPSK500 |

To update one, copy the folder again from a newer commit and change the
commit here; do not edit the copies.

They are the author's own code, licensed here under the program's licence
(GPL-3.0-or-later, `LICENSE` at the top). A decoder taken from another
project goes in its own folder here, with its licence file, its origin and
commit in this table, and must be under a licence the GPL-3.0 can take
(GPL-3.0, GPL-3.0-or-later, LGPL-3.0, MIT, BSD, Apache-2.0, public domain;
not GPL-2.0-only, not "non-commercial" ones).

**Morse is decoded by this program's own decoder**, `core/src/cw.cpp`
(`hfc::CwDecoder`; see `core/include/hfc/cw.hpp`), not by `morse/`:
maximum likelihood (soft decisions and a Viterbi search over the Morse
alphabet) instead of a threshold, Morse sent by frequency shift, and a
station's text kept across the detector's pauses. On synthetic Morse it
reads at 5 to 6 dB lower SNR than `morse/` (`hfc_cw --bench`). `morse/`
stays for its code table (`morse_table`), its signal generator (`synth`,
for the tests and the benchmark) and for comparison (`hfc_cw --old`).
`cw.cpp` depends on nothing of this program but `hfc/dsp.hpp` (an FFT
and an oscillator) and the code table, so it can be carried over to
`SDR_plugin_OOK`. They all take real audio at any sample
rate; `core/src/decoder_host.cpp` feeds them USB audio made from SDRconnect's
IQ, one emission at a time.

**Local change, to carry over to `SDR_plugin_NAVTEX`** (each place marked
"Local change (SDRconnect_classifier)"): `navtex/` names a 3G burst with
BW1's preamble whose Walsh-coded data ends after 25 symbols as STANAG
4538's BW5 (fast link set-up), and after 16 or 24 symbols by that length,
instead of decoding the noise after it as the rest of a BW1 (36 symbols)
and reporting it as too weak or damaged. Found on real STANAG 4538 traffic
(the user's recordings, 2026-11-16 to 18: 22 such bursts at up to 30 dB,
none a 36-symbol BW1). Their coding is not in MIL-STD-188-141B appendix C,
which the receiver follows, so they are named, not read
(`PskWaveform::Bw5`, `PskBurst::recognised`, `AleEvent::recognised`, in
`ale_psk.hpp/.cpp`, `ale.hpp` and `ale_decoder.cpp`). Tested in
`tests/test_ale3g.cpp`.

Their own test suites stay in their repositories. Here they are tested
end to end on IQ: each decoder's own signal generator makes audio, the
audio is placed into IQ at an RF frequency, and the text has to come out of
this program (`tests/test_pipeline.cpp`).
