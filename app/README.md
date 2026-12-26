# app: hf_classifier and HFClassifier

The program: SDRconnect's IQ (or a SigMF recording) in; emissions,
decodes, a log and a web UI out.

| File | What it is |
|---|---|
| `classifier_app` | One `Pipeline` per receiver in its own thread, the SQLite log, the web server and its API |
| `auto_recorder` | Automatic recording: which emissions are recorded, the recordings of single emissions (a `Pipeline` tap each) and of the whole band, what is kept, the limits |
| `crash_guard` | A crash's exception, module and offset in the log and a crash dump (Windows); the worker's side of the supervisor |
| `sdrconnect_source` | The live source: connection, set-up, reconnection, starting `SDRconnect_headless`, the connection state shown in the UI, the UI's `listen` and `tune` commands |
| `runner` | Options and settings, single instance, the live loop (restarted when the source settings change), playback of SigMF recordings, `--report` |
| `diagnostics` | The diagnostic report: one ZIP with the program's and Windows' versions, the settings, the connection state, SDRconnect's install, version and port, the probe's measurements, and the logs |
| `settings` | `settings.json` in the data folder: reading, checking, writing |
| `platform` | What comes from the operating system: finding SDRconnect, whether it runs, starting and stopping a program, opening the window, the system language |
| `main.cpp` | `hf_classifier.exe`: the program in a console |
| `tray_main.cpp` | `HFClassifier.exe` (Windows): the program without a console, in the notification area |
| `ui/index.html` | The whole UI (HTML, CSS, JavaScript, Bulgarian and English, no external files), embedded into the program at build time by `cmake/embed.cmake`, with `resources/hf_classifier.png` as its icon |

## Data folder and settings

`%LOCALAPPDATA%\HF Classifier` on Windows (`$XDG_DATA_HOME/hf_classifier`
or `~/.local/share/hf_classifier` elsewhere) holds `settings.json`, the
log `hf_classifier.db`, and for `HFClassifier.exe` its messages,
`hf_classifier.log` (new each run, each line with the time it was written,
the date at the top; the run before's is kept as
`hf_classifier.previous.log`, and a second start that only opens the
running one's window leaves both alone), and diagnostic reports in
`reports`. Paths may contain any characters
(Cyrillic user names): files are opened through Windows' wide-character
functions.

| Key | Default | |
|---|---|---|
| `language` | `""` | `bg`, `en`, or `""` for the system's display language |
| `theme` | `""` | the window's colours: `light`, `paper`, `dark`, `black`, `amber`, `green`, `red`, or `""`: light or dark as Windows is (an unknown name is as `""`) |
| `waterfall_colors` | `""` | the waterfall's: `classic`, `soft`, `grey`, `amber`, `green`, `red`, or `""`: those that go with the window's |
| `sdr_host`, `sdr_port` | `127.0.0.1`, 5454 | SDRconnect's WebSocket server |
| `tuner` | `1` | `1`, `2` or `both` |
| `dual_serial` | `""` | switch this RSPduo to dual tuner mode first |
| `start_headless`, `headless_path` | true, `""` | start `SDRconnect_headless` when nothing answers; `""` = find it |
| `http_port` | 8073 | the window's port |
| `open_window` | true | open the window at start |
| `ft8` | true | decode the FT8/FT4 sub-bands |
| `max_sessions` | 48 | emissions decoded at once |
| `log_keep_days`, `log_max_mb` | 0, 2000 | the log: what is older than so many days goes (0: no limit by age); while it holds more than so many megabytes, the oldest goes (0: no limit; else 50 at least). Applied at once; checked once a minute (`Store::trim`) |

Automatic recording (applied at once; what is being recorded is finished
and judged first):

| Key | Default | |
|---|---|---|
| `auto_record` | false | record automatically (`--auto-record`: for one run) |
| `auto_unknown`, `auto_match`, `auto_everything` | true, `""`, false | what: what no decoder reads (not plain carriers, nor the FT8/FT4/WSPR sub-bands); what a decoder, the measurements or the model call one of these comma-separated words (a word of the name, any case); everything |
| `auto_ranges` | `""` | only inside these ranges, kHz (`"7000-7300, 14070-14100"`; `""` anywhere) |
| `auto_min_snr_db`, `auto_min_seconds` | 10, 5 | only at least this peak SNR and this long on the air |
| `auto_min_bw_hz`, `auto_max_bw_hz` | 0, 0 | only this wide (0: no limit) |
| `auto_max_seconds` | 120 | the longest recording |
| `auto_whole_band` | false | the receiver's whole IQ instead of the 10 kHz around the emission |
| `auto_per_hour`, `auto_max_mb` | 20, 2000 | at most so many kept an hour, so many megabytes in all (0: no limit) |
| `auto_delete_oldest` | false | when full, delete the oldest automatic recordings (else stop) |
| `auto_again_minutes` | 10 | a frequency recorded is not recorded again for this long |

A recording of one emission is a tap of the receiver's channelizer
(`Pipeline::addTap`): 12000 complex samples a second around it, cf32_le,
replayed from 0.75 s before the emission was detected; at most six at a
time per receiver. It is written as `partial_*` and, when its emissions
have ended (3 s after, as a station may come back on the frequency and
the recording goes on), kept and renamed `<UTC>_<what>_<kHz>kHz` or
deleted. The whole band's recording starts once an emission has been on
the air the minimum time and fits so far, from 2 s before its start (a
buffer of the IQ), one at a time and never during a manual recording;
it is judged the same way. Leftover `partial_*` files (a crash) are
deleted at the next start. The limit an hour counts the recordings kept,
checked again when one would be kept.

A missing file means the defaults; a file that is not JSON is reported and
the defaults are used. The file is written to `settings.json.new` and then
renamed over the old one. The Settings dialog saves only what it changed,
so the file never takes up a run's command-line options. Changing the
SDRconnect settings reconnects at once; `ft8`, `http_port` and
`max_sessions` take effect at the next start.

## Connection states

What the live source is doing, shown in the status chip and, when something
needs the user, in a banner with steps and buttons:

| State | When |
|---|---|
| `connecting` | trying to connect |
| `connected`, `view_only` | connected; `view_only` when SDRconnect does not accept control |
| `starting_headless` | `SDRconnect_headless` was started, waiting up to 20 s for it to answer |
| `headless_failed` | it did not answer, or could not be started |
| `websocket_off` | the SDRconnect window runs (process `SDRconnect.exe`) but nothing answers: its WebSocket server is off |
| `not_installed` | nothing answers, and no `SDRconnect_headless.exe` was found |
| `no_answer` | nothing answers (another computer, the headless start turned off, or not Windows) |
| `playback`, `playback_done`, `playback_failed` | playing a recording |

When SDRconnect reports its receiver not started (`started` false: its
play button), the program starts it (`device_stream_enable true`), once it
has set up the connection and again when the IQ stops; so the receiver need
not be started before the program, nor after SDRconnect was closed and
opened again. (A user who stops the receiver while the program is connected
sees it started again.)

The connection is watched: when SDRconnect has sent nothing for 5 s, the
program pings it (a WebSocket ping), and after 30 s of silence it closes
the connection and connects afresh (a hung SDRconnect or network looked
connected for ever). When the IQ stops while the connection stays up
(SDRconnect's device reset or reopened), the program first asks for the
stream again, then, 20 s without IQ, connects afresh and sets up again;
every minute after three such attempts in a row. The log says when the
program closed the connection itself, and why.

The headless program is started only for an address on this computer,
when the SDRconnect window is not running, at most once a minute, hidden,
with `--websocket_port=N`; it is stopped when the program exits or the
settings change. Where SDRconnect is installed is looked up in
`Program Files\SDRplay\SDRconnect` and in Windows' list of installed
programs (`InstallLocation` of an entry named "SDRconnect…").
**Unverified:** the process name, the folder, and the option, until tried
with a real installation. The program does not notice the SDRconnect window
being opened while the headless SDRconnect it started runs; both would want
the receiver, so exit HF Classifier first (or turn the headless start off).

## HFClassifier.exe

The program runs as a worker process, `hf_classifier.exe` beside it, in a
Windows job that ends it if `HFClassifier.exe` goes; the worker's messages
go to `HFClassifier.exe`'s log. A crash of the worker (which used to look
like SDRconnect dropping the connection) ends only the worker, and it is
started again within seconds, a balloon saying so; one whose window's
port stops answering for 60 s is ended and started again. After 5
restarts within 10 minutes it gives up with a message. The worker stops
when asked (a named event) or when `HFClassifier.exe` ends, and is ended
if it has not stopped 20 s later. A crash writes the exception and where
it happened (module and offset) to the log and a crash dump to `crashes`
in the data folder (the newest 5 kept) with the same lines in a
`crash-<time>.txt` beside it (the newest 20; written straight to the file,
as the log may die with the process); the diagnostic report carries the
newest of each. `HFClassifier.exe` has the same guard. `HFC_CRASH_TEST=SECONDS` in the environment crashes the
worker on purpose, for testing all this.

No console. A notification-area icon: click to open the window, right-click
for a menu (open the window, open the data folder, exit). Without the window
opened at start, a balloon says where the program went. Start-up problems
(the port in use, bad options) are shown in a message box. A second start
opens the first one's window and exits: the first answers `GET /api/status`
on the port. Windows shutting down, *Exit*, or `WM_CLOSE` to its window (the
installer and uninstaller send that) stop it cleanly: the headless SDRconnect
it started is stopped and the log closed. The window is an app window of
Edge or Chrome (`--app=URL`, found through `App Paths` in the registry),
else the default browser.

## Threads

```
SDRconnect reader thread (Client) --IqInput--> queue (<= 5 s) --> receiver thread: Pipeline
                                                                   | emissions, decodes -> Store (SQLite), browsers
                                                                   ` waterfall rows     -> browsers (dropped for slow ones)
FT8/FT4 worker thread (DecoderHost) -> results picked up by the receiver thread
web server: accept thread, one thread per connection, one sender thread per WebSocket client
```

The queue keeps the WebSocket reader fast, which matters because SDRconnect drops
IQ when a reader falls about 2.5 s behind. When processing cannot keep up,
blocks beyond 5 s of queue are dropped and counted. The UI shows the count.
IQ is processed at the sample rate SDRconnect reports; blocks that arrive
before it has reported one, and the 0.1 s after a retune, are skipped.

A browser that falls behind loses waterfall rows; one that stops reading
altogether (4096 messages queued) is disconnected. A browser that connects
gets what is on the air and this run's last 200 decodes, then the changes;
on reconnecting it starts afresh.

## Web interface

`http://127.0.0.1:8073/`, listening on 127.0.0.1 only. Requests whose
`Host` is not this machine, and WebSockets opened from another site's page
(`Origin`), are refused. This keeps other web pages from tuning your receiver.

| Path | |
|---|---|
| `/` | the UI |
| `/ws` | WebSocket: live status, emissions, decodes (JSON text), waterfall rows (binary), commands |
| `/api/emissions`, `/api/decodes` | the log as JSON. Filters: `from`, `to` (Unix seconds or ISO UTC), `min_khz`, `max_khz`, `label` (decoder name, or `-` for undecoded), `text` (in capitals or not), `decoded=1` (only what a decoder named), `limit` (default 1000, at most 100000). `/api/decodes?session=S&rx=R&emission=E` gives one emission's text (each receiver numbers its emissions from 1) |
| `/export.csv`, `/export.json` | the same filters, but up to 100000 emissions unless `limit` says otherwise; one row per emission with its decoded text (CSV), or emissions with their decodes (JSON), and the lines that belong to none (voice transcripts, some FT8) as rows with the emission 0. The header `X-Total-Count` says how many rows there are. With `place` (empty at first) a part of up to 2000 emissions, the latest first, and in the header `X-Next-Place` the `place` of the next part, empty after the last: so the window exports a log of any size |
| `/api/export` | the same rows for the window's Excel file: what was received apart from the decoders' remarks (`received`, `detail`), `modulation`, and the `features`; with `count=1` only how many there are |
| `/api/status` | mode, connection state, receivers, rates, centres, dropped samples, settings, system language, log path |
| `/api/markers` | entries of the frequency databases: `lo_khz`, `hi_khz` (a band), `text` (a search), `limit`. Each has its frequency, label, catalogued mode, source, how to listen (`demod`), whether it is on the air now, and its hours if the list gives them |
| `/api/databases` | the databases loaded with their entry counts, and their folder |
| `/api/tasks` | the recording tasks (`catalogue/recording_tasks.json`), each with the frequencies the databases list for it and how many recordings there are |
| `/api/my_markers` | the user's markers (`my_markers.json` in the frequency folder): id, frequency, label, note, mode, when added, decoder, and `cw_wpm` (the Morse speed its station was read at, 0 none) |
| `/api/marker_history` | a frequency's register from the whole log: `hz`, `width` (Hz either side, default 150), `limit`; the emissions there (all runs) and their decodes, newest first |
| `/api/usage` | where each receiver's processing went in the last 2 s (the last `usage` message of each) |
| `/reports/NAME.zip` | a diagnostic report from the reports folder, as a download |
| `/api/windows` | the user's frequency windows (`decode_windows.json` in the frequency folder: id, `lo_hz`, `hi_hz`, `decoder` or `none`), the decoders a window or marker can be given, and whether they can be saved |
| `/api/zoom?rx=&lo=&hi=&since=` | the window's close view: the latest 32 s between `lo` and `hi` (Hz) at the detector's resolution, the rows later than `since`, binary (`core/include/hfc/fine_history.hpp`); kept while a window is open |
| `/api/radio_log?from=&to=&min_khz=&max_khz=&lead=` | the radio log (`core/include/hfc/traffic_log.hpp`): `entries`, each with the program's proposals (`auto`, with the emissions' `ids`; `text` is all that the decoders wrote, `received`, where it differs, what of it was received, and `detail` what is known of a signal that was not read: "LSB", "600 bps, long interleave") and the user's values (`edit`, if any), read from `lead` seconds before `from` (default 6 h) so that an entry on the air then is whole, and `complete` (false: only the newest emissions were read, 20000 or `limit`, from `since` on); `ids=all` gives the numbers of all an entry's emissions, not of the latest 400; the command `log_save` (`entry`: the `auto` object, `edit`: the user's fields as a JSON object, `{}` takes them back) changes one |
| `/api/locks` | the user's locks (`locks.json` in the frequency folder: id, `hz`, `width_hz` (0: the decoder's usual), `decoder`, `label`, `added`, `cw_wpm`), the decoders a lock can have with their usual band (`decoders`: `name`, `width`), and whether they can be saved |
| `/icon.png` | the program's icon |

Commands on the WebSocket beyond `listen` and `tune`: `record` (`rx`,
`task`, `freq`, `seconds`; or `stop`), which writes the receiver's IQ as
SigMF into the recordings folder and reports with `recording` messages
(the receiver header's "● Record (min)" sends it with `task` "manual"
and 1-10 minutes; a recording ends when the receiver's sample rate or
centre frequency changes: `rate_changed`, `retuned`);
`reload_databases`; `download_databases` (fetches the lists into the
frequency folder in the background, reporting with `download` messages:
each list's name, file, ok, entries, error); `marker_save` (`hz`,
`label`, `note`, `demod`, and `id` to change one) and `marker_delete`
(`id`), after which a `my_markers` message goes out; `ignore` (`rx`, `id`: leave that emission for good);
`open_folder` (`which`: `frequencies`, `recordings`, `auto` or `reports`);
`window_save` (`lo_hz`, `hi_hz`, `decoder`: one of `/api/windows`'
decoders, `RTTY <baud>/<shift>`, or `none`; `id` to change one) and
`window_delete` (`id`), after which a `windows` message goes out (the
receivers get the new rules from their next block: windows, and markers
with a `decoder`, which `marker_save` now takes, as ±1.5 kHz around them);
`lock_save` (`hz`, `decoder`: one of `/api/locks`' decoders or `RTTY
<baud>/<shift>`, `width_hz`: 0 or 20-3000, `label`; `id` to change one: to
another decoder, or a frequency outside its band, its `cw_wpm` goes) and
`lock_delete` (`id`), after which a `locks` message goes out (the
receivers take the locks from their next block: DecoderHost's
`DecodeLock`, core/README.md). A lock's decodes carry `"lock":ID`, and its
entry in a `usage` message's sessions (state `locked` while it reads,
`waiting` while nothing is in its band) too;
`diagnostics` (`rates`: `1` to measure each sample rate too), which makes a
diagnostic report in a thread of its own and reports with `diagnostics`
messages (`state`: `running`, `line` with a line of the probe's progress,
`done` with `file` and `path`, `failed` with `message`). Live, the probe
runs on the source's own connection: the source reports the state
`measuring`, IQ goes to the probe instead of the receivers, and the
connection is set up again afterwards (`SdrconnectSource::probe`). The
status says whether reports can be made (`diagnostics`). `listen` with `dial: 1` sets the VFO to `freq` itself (a
list's entry) instead of placing `freq` in the middle of the passband.

WebSocket messages:

- Server to browser: `{"type":"status",...}`, `{"type":"emission","event":"start"|"update"|"end",...}`, `{"type":"decode",...}`, `{"type":"result",...}`.
  An emission's measured features (core/README.md, *Features of every emission*) come in an `update` once measured,
  as `"features":{"modulation":"FSK","tones":2,"spacing_hz":850,"symbol_rate":75,...,"summary":"2-FSK, shift 850 Hz, 75.0 Bd",`
  `"consistent":[{"mode":"RTTY (other rates and shifts)","provenance":"observed","partial":false},...]}` (the catalogue modes they
  are consistent with, best first);
  `/api/emissions` and the JSON export carry them too, the CSV export their summary.
- Browser to server: `{"cmd":"listen","rx":0,"freq":HZ,"mode":"USB"|"LSB"|"CW"|"AM","bw":HZ}`, `{"cmd":"tune","rx":0,"centre":HZ}`,
  `{"cmd":"settings", key: value...}` (any of the settings keys above) and `{"cmd":"reconnect"}`.
- A `result` that failed carries a code (`not_connected`, `not_controllable`, `bad_port`, `bad_host`, `save_failed`, ...)
  that the UI puts into words in its language.

A waterfall row is binary: `WF01`, the receiver (u8), the number of bins
(u16), then UTC, low and high edge in Hz (f64), all little-endian. Then one
byte per bin: 40 + 4 × (dB above the row's median noise floor).

## Click to listen

`listen` sets SDRconnect's demodulator, filter bandwidth and VFO so that the
emission sits in the middle of the passband. In USB the VFO is set to centre − bandwidth/2;
in LSB to centre + bandwidth/2; in CW and AM to the centre. **Unverified:** this
assumes SDRconnect's `device_vfo_frequency` is the suppressed-carrier (dial)
frequency in USB/LSB, the usual convention. The API document says only
"VFO tuned frequency"; third-party programs that set the VFO to the FT8 dial
frequency in USB and decode SDRconnect's audio support it. SDRconnect also
has an `ssb_lowcut_frequency` that this program does not set: if the SSB
passband runs from VFO + lowcut, emissions sit lowcut/2 off-centre (some
100 Hz; still audible). If emissions sound off-centre, tell me what you hear. `tune` sets
`device_center_frequency`; the classifier follows the new centre from the
IQ, discarding the 0.1 s after a retune, which may still hold the old frequency.

Both need SDRconnect to accept control (`can_control`); otherwise the UI
says so. In playback they are not available.

## Transcribing what the operator hears

`transcribe` (`rx`, `on`: `1` or `0`) starts or stops a transcription of
receiver rx's audio (`core/include/hfc/transcriber.hpp`). On: the model is
looked for in `<program folder>\models`, then `<data folder>\models`;
the transcriber starts, then the source turns SDRconnect's audio stream on
(`audio_stream_enable`, kept on across reconnections) and passes it to
`ClassifierApp::feedAudio`. Off: the stream goes off and what was heard is
still written down in a thread of its own (the state stays `transcribing`
meanwhile, the UI says "finishing"). One receiver at a time. A failed
`result` says why: `model_not_found`, `not_built`, `not_controllable`, or
the source's `not_connected`. Each line is a decode (`decoder`
`Transcript`, `id` 0, `freq` the receiver's VFO as SDRconnect last
reported it, text `[language, demodulator] words`) and is logged like any
other. `transcription` messages carry the state: `available` (built with
whisper.cpp), `model` (the file found, or empty), `rx` (-1: off),
`state` (`off`, `loading`, `listening`, `transcribing`,
`error:model_failed`), `queued`, `dropped` (seconds of speech skipped
because it fell behind), `language`, `language_fixed` (on "auto": the
language agreed on is used now), `threads`, `error` (of the last
command). Settings: `transcribe_language` (`auto` or a code),
`transcribe_threads` (0: the fast cores less one), `transcribe_filter`
(whisper's VAD first), `transcribe_clean` (`VoiceCleaner` first: steady
tones cut, the hiss lowered; on by default). The first click shows a reminder that others'
radio communications may be protected by law.

## Limitations

- Run with a real SDRconnect on one PC only: the desktop program (API
  1.0.3) with an RSPduo, one tuner. SDRconnect_headless ends with an
  access violation of its own after opening the radio, and both tuners of
  the RSPduo at once are not confirmed with a real one. Tested besides against the fake
  SDRconnect (one tuner, both tuners, following a retune, listen and tune
  commands) and on synthetic recordings.
- One processing thread per receiver for the spectrum and the detector;
  the decoding sessions run on a pool of threads besides it (as many as the
  processors less one, at most 16 per receiver). Measured speed of the
  spectrum and detector alone, on one core of the development machine (a
  cloud VM), with the band empty of signals:

  | Sample rate | Faster than real time by |
  |---|---|
  | 2 MS/s | 8.9× |
  | 6 MS/s | 2.9× |
  | 10 MS/s | 1.7× |

  On a busy band the decoders cost more than the spectrum. On
  `make_busy_scene`'s synthetic band (2.048 MS/s, about 120 signals, 30 s)
  the development machine (4 processors) takes 17 s; with one thread, as
  0.4.0 did, 37 s, which is slower than real time. When the processing
  falls behind, IQ is dropped and the window says so (each `usage` message
  carries `dropped`, the seconds dropped so far). At 10 MS/s the FFT (KISS
  FFT, 320000 points), which runs in one thread, takes most of the time.
- The log grows without limit. It is an ordinary SQLite file: delete it, or
  pass `--db` to start another.
- The browser keeps the newest 2000 emissions. *Search log* queries the whole database.

Every 2 s, while IQ arrives, each receiver sends a `usage` message: `cpu`
(% of one processor core over the interval, all threads together, so it
can pass 100 %), `busy` (% of the interval the receiver's thread was
processing: at 100 % it cannot keep up; the UI's load chip shows it),
`dropped` (seconds of IQ dropped so far), `left_ids` (emissions still
known that were left: `g` given up, `i` stopped, `m` measured only),
`load` (processing time over IQ time, %), `items` (by activity: "spectrum and detector",
"decoder CW", "measuring signals", "FT8/FT4 sub-bands"...), `sessions`
(each: emission, centre, width, SNR, `state` decoding / trying / measuring,
decoders, age, `pct`), `counts` and `left` (emissions given up, ignored,
measured with nothing to decode them). The times are measured with the
steady clock around each piece of work in the receiver's thread and the
FT8/WSPR worker; the spectrum's share is the rest of the receiver thread's
time.
