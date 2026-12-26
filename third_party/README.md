# third_party

The program is licensed GPL-3.0-or-later (`LICENSE` at the top); every
licence here is compatible with it. Code added here keeps its licence file
and must be under one the GPL-3.0 can take (GPL-3.0, GPL-3.0-or-later,
LGPL-3.0, MIT, BSD, Apache-2.0, public domain; not GPL-2.0-only, not
"non-commercial" ones), and its notice goes into
`installer/THIRD_PARTY_NOTICES.txt` as well.

| Folder | What | Version | Licence | Local changes |
|---|---|---|---|---|
| `ft8_lib/` | FT8 and FT4 encoder/decoder by Kārlis Goba, https://github.com/kgoba/ft8_lib: `ft8/`, `common/monitor.*`, `common/common.h` | commit 9fec6ca39886edbf96f4f5e71edc76da5074e871 (2025-08-24) | MIT (`ft8_lib/LICENSE`) | Six, each marked "Local change (SDRconnect_classifier)": a fixed array instead of a variable-length one in `ft8/decode.c`; no `stpcpy` in `ft8/message.c`; work buffers allocated in `monitor_init` instead of variable-length arrays in `monitor_process` (these three for MSVC); `common/monitor.c` logs warnings only, not the FFT sizes of every slot; `monitor_config_t` has a `slot_time` (0 = the protocol's slot), so the waterfall can hold a slot with margins before and after it; `ftx_find_candidates` in `ft8/decode.c` searches time offsets up to 6 symbols past the waterfall's end instead of a fixed 20 (the same for an FT8 slot of 15 s; FT4's slot was searched only to 0.96 s, now to 2.7 s) (these two for a receiver clock seconds off). The repository's `ft4_ft8_public/` folder (WSJT-X Fortran) is not copied |
| `ft8_lib/fft/` | KISS FFT by Mark Borgerding, as bundled with ft8_lib; also used for this program's own FFTs | as in ft8_lib | BSD-3-Clause (file headers) | none |
| `whisper.cpp/` | Speech recognition by Georgi Gerganov and the ggml authors, https://github.com/ggml-org/whisper.cpp: `include/`, `src/` (without its CoreML, OpenVINO and Vitis AI folders), `cmake/`, `CMakeLists.txt`, and of `ggml/` only `include/`, `cmake/`, `src/*` and `src/ggml-cpu/` (the CPU backend; no GPU backends) | v1.9.5 | MIT (`whisper.cpp/LICENSE`) | none in the code; folders left out as listed. Built as shared libraries with `GGML_BACKEND_DL` and `GGML_CPU_ALL_VARIANTS` (see `CMakeLists.txt`). The model is not here: the release job fetches `ggml-small-q8_0.bin` (Whisper weights, MIT) and `ggml-silero-v5.1.2.bin` (Silero VAD, MIT) for the installer |
| `sqlite/` | SQLite amalgamation, https://www.sqlite.org | 3.50.4 | Public domain | none |
