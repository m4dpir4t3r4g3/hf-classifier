# Changelog

## Unreleased

Fixed
- **A long note of a marker no longer costs the window its connection.** The
  marker's name and note, and any list's label, were cut at 120 bytes, which
  could split a Cyrillic letter; the browser then closed the connection, again
  at every retry ("No connection to the program"). Now 120 characters are
  kept, and nothing that is not valid text is sent to the window.
- **A window that is open but frozen no longer stops the program.** On
  Windows, once some 4,100 messages waited for it, the program waited for it
  for ever, reception included. It is let go now, and connects again by itself.
- **The close view no longer stays black** when one of its requests to the
  program is never answered: it asks again after 5 seconds. Before, it was
  black for every signal until the window was loaded again.
- **A web page open in the same browser can no longer end the program.** One
  odd request for the radio log (a number that is no number) made it crash,
  and any site's page could have sent it.
- **A window left open for days no longer keeps growing in memory.** In
  Bulgarian it kept thousands of old copies of a long text, and a lock's box
  kept every line of a transmission without a pause. The window shows the
  latest 60,000 to 80,000 characters of a signal and 3,000 lines of a lock;
  the log and *History* have everything.
- **Closing the program no longer waits for a download** from a site that does
  not answer (45 seconds and more), nor for the last words of a transcription
  just switched off. A command from the window at that moment no longer makes
  the program end with a crash.
- The size of the automatic recordings' folder stays right when a recording
  ends while the rules are being changed.
- **A full disk is no longer passed over in silence.** When the log cannot be
  written, the load display turns red and says so; the log goes on by itself
  once there is room. What was received in between is not in the log.
- **The log's limit in megabytes also holds in one long session of few
  signals with much text;** nothing was deleted there before.
- The last second of the log is saved also when nothing follows it.
- When the computer's clock is set to another time, nothing is deleted from
  the log by age for an hour: a wrong date, soon put right, does not cost the log.
- The signals left undecoded are no longer remembered one by one for as long
  as the program runs.
- **A radiofax decoder that waits longer than half an hour** (a lock, or a
  window with *FAX* chosen) no longer reads memory it has given back, which
  could end the program, and reads the next chart whole.
- An interference comb whose every other line was measured first is learnt with
  its right spacing once the lines between are measured; they were left as
  unknown signals before.
- Morse at the very edge of what is measured beside a modem is no longer
  compared with a value from outside it.
- A receiver's name is no longer read while a new connection changes it, nor
  the measurements of a diagnostic report used once it has ended.
- A marker's and a lock's name may have 80 letters in Cyrillic too, not 40,
  and a marker's note 300.
- Commands to the program are checked more strictly: no message over 1 MB, no
  impossible frequency passed on to SDRconnect, no broken characters, no
  frequency list nested without end.

## 0.9.4 (2026-12-27): twelfth preview release

Fixed
- **The decoders' sentences are in Bulgarian in the Bulgarian window.** What
  the program itself says of a signal (that a STANAG 4285 was recognised and
  by what, a telegraph's rate and shift, a radar's sweeps, what a DSC call,
  an HFDL message or an ALE command means) was in English in the emissions
  table, the decoded text, the frequency history, the radio log and the Excel
  files. So were some kinds' names (Voice, Radar, Interference) and the
  recording tasks' titles. What a station sent stays as it was received, and
  so do the names of systems and stations.
- The log keeps these sentences in English, so what was logged before is in
  Bulgarian too, and in English again when the language is changed. The
  search finds them by the words of either language. The emissions' CSV and
  JSON, for other programs, stay in English.
- **A radiofax is no longer taken for a voice as well.** Its lines come back
  as a voice's harmonics do, and its decoder can name it only half a minute
  after it began. Now no voice is looked for there from the start tone on,
  and one found earlier is dropped when the fax or an SSTV picture is
  recognised. The same goes for Akula, whose bursts could pass for a voice.
- **Two narrow signals side by side are no longer taken for a radar** when
  they come back after the same time by chance, as a DSC call beside a
  radiofax's start tone did in the demo.
- **SSTV pictures are no longer missed when their header is.** The header
  begins as a single tone, and the decoder that started once the picture
  made the signal wide often heard only its end: two of three Robot 36
  pictures were lost. It now hears the signal from its start.
- A modem whose rhythm fits a radiofax's line rate by chance is no longer
  taken for one.
- Help says what green means: the kind of signal was recognised. Text comes
  with most kinds, but of some (F1B, 4:3 code, STANAG 4285, radar, voice)
  only the kind is known.
- *Processing* says why a line of local interference is no longer processed.
  It showed an internal name instead.

## 0.9.3 (2026-12-17): eleventh preview release

New
- **The emissions as an Excel file.** *Export* above the emissions table asks
  for a period and says how many emissions that is, with the filters above
  the table and with or without the unrecognised. *Excel* makes a table like
  the radio log's: date, start and end to the second, frequency, duration,
  width, signal to noise, kind, the radio log's fields, what was measured and
  the text received; with filters, and ready to print.
- **All of it, however much.** The log is read a part at a time, and
  reception goes on: with a log of 168,000 emissions exported again and again
  while a busy band was received, no sample was lost. That log, 150,000 rows,
  becomes an Excel file in 10 seconds. Closing the window stops the export.

Fixed
- **The export stopped at 1000 emissions** and did not say so, in CSV and in
  JSON. It also left out the lines that belong to no emission: every voice
  transcript, and some of FT8, FT4 and HFDL.
- The CSV, called one for Excel, has commas between its columns: a Bulgarian
  Excel, which expects semicolons, put all of them into one. It is for other
  programs now; the Excel file takes its place.
- A text is found in capitals or not, Latin, Greek or Cyrillic, also in the
  whole log and in the export, as it was in the table.
- Searching the whole log is quicker (23 ms instead of 450 with 168,000
  emissions): emissions of a wide band were looked up by frequency.
- Above the table it said that all emissions found were shown, when only the
  newest 500 are. Now it says "the newest 500 of 1,840".
- While a recording is played, the radio log's periods count from the
  recording's time, not the clock's.
- The program could stop answering when settings were saved at the very moment
  the connection to SDRconnect changed.

## 0.9.2 (2026-12-17): tenth preview release

New
- **The radio log as an Excel file.** *Excel* in the radio log's window makes
  a workbook (.xlsx) of the rows shown: a table with filters, its head and
  the first four columns fixed, columns as wide as what is in them, dates and
  times as such (UTC), frequencies with three decimals, rows of four lines at
  most (a longer text is whole in its cell), and what the user entered in
  bold. The line under the title says from when to when, how many entries,
  and which search. On paper, A4 landscape, an entry's fields are on one page
  and its texts beside them on the next.
- **Its text is what was received.** Of STANAGs, voices and other signals
  that are recognised but not read the log has a decoder's remark of a few
  lines, often many times over: in a month's log of the user's that was the
  text of three entries in four. The workbook leaves it out and says what a
  log wants to know: "LSB", "600 bps, long interleave", "4:3 code".
  Repeated ALE calls are counted ("TWAS 5 (sounding) ×14").

Fixed
- Until now the log went to Excel as CSV, which has no widths and no kinds of
  values: dates stood as ########, headings and words were cut, and callsigns
  of digits lost their zeros in front (007 became 7). *CSV* is still there,
  for other programs.

## 0.9.1 (2026-12-17): ninth preview release

New
- **Colours to choose.** The window was light, or dark only when Windows is.
  *Colours* at the top (also in *Settings*) now offers eight looks with a
  picture of each: like Windows, light, paper (warm, without glaring white),
  dark, black, amber (no blue light), green, and red for a night watch, in
  which everything, the waterfall included, is red alone.
- **The waterfall's colours** go with the window's, or are chosen by
  themselves: classic (as before), soft, grey, amber, green, red. But for the
  classic ones a strong signal no longer fills the view with white. What is
  already shown is painted anew at once.
- The choice is kept in the settings (`theme`, `waterfall_colors`), is the
  same in every window of the program, and changes nothing for the decoders.

Fixed
- In the dark window the scroll bars and lists stayed white, and the strip of
  emissions and the stations' labels were as bright as in the light one.

## 0.9.0 (2026-12-17): eighth preview release

New
- **Any frequency can be chosen, also inside a wide signal.** A click on the
  waterfall inside a STANAG or a radar chose the modem or the radar, whatever
  was under the pointer. Now it takes the narrow signal or the voice there,
  or else the exact frequency, with everything a lock, a marker, listening
  and recording need, steps of 10 and 100 Hz, and a list of what else is on
  it. *Close up* shows 2 to 16 kHz around it for the last 32 s, at 15 Hz and
  0.13 s a point, where a Morse station on top of a modem can be seen and
  clicked (the click takes the line nearest to it).
- **Voices have a dial, a sideband and a designator.** They were found by
  their rhythm, in pieces, "sideband not clear". Now the whole band is
  searched for the one frequency that a voice's harmonics are whole
  multiples of its pitch away from: its dial, to some 10 Hz. The side they
  are on is the sideband; a line on the dial makes it R3E or H3E, both sides
  AM. On 306 recordings 90 voices were found outside the broadcast bands, 80
  of them on round dials (16 would be by chance); in the amateur bands 53 of
  55 on the sideband used there. Each is one emission through its pauses.
- **USB, LSB or AM by hand.** *Voice: received in* in the selected emission's
  panel shows what was found and changes it, with the dial; also where the
  program found no voice. The choice is kept for that frequency.
- **The radio log's fields beside every emission.** Modulation, kind and type
  of traffic, number, main station, correspondents, affiliation, purpose and
  note are in the selected emission's panel, where a click changes one, and
  (*Radio log fields*) in the table. A weather forecast is known by its
  words, and words of such a text are no longer taken for callsigns. Of 2G ALE
  calls it has the stations: "TO 639 ... TIS 762" is 762 calling 639.
- **Locks: only those on the air, and the receiver moved to them.** *On air
  only* hides the silent ones; *Centre the receiver* tunes to a lock outside
  the band; *Listen* does so first when it has to. A silent lock says so when
  a station is read just beside its band, and one click moves it there: on
  December 16 the station of 6494.5 kHz was received on 6494.97, and the lock,
  150 Hz either side, could not hear it.
- **Telegraphs (F1B) are known as such**, with rate and shift ("50 Bd · 200
  Hz") and whether they send or idle, as one emission; RTTY, SITOR-B and the
  4:3 code are tried at the rate measured. 0.8.0 called some of them time
  signals, two Morse stations or DRM.
- **2G ALE calls are found by their eight tones.** A weak call came out as
  eight emissions, and no decoder got it whole. Now it is one, with its dial
  (4137.0 kHz USB), and its decoder gets the last 6.5 s before it: on 198
  recordings 76 frames are read instead of 45, some stations for the first
  time (TWAS FC1FEM1 on 14567 kHz, TO 68001 TIS 663603 on 6806, TIS B03 on
  6441). One that cannot be read is still named. 3G bursts are read more often
  too (247 instead of 229).
- **Weak Morse is read through its fades.** Beside and on top of a modem the
  decoder still reads a station whose line no longer stands out, but its
  emission ended in every fade, and the decoder with it. Now it lasts while
  its decoder reads it (what is read unseen on a modem is held back until it
  proves to be Morse), and ends with the last character read. The
  weather report on 6451.97 kHz is one emission of six minutes, its text
  whole; it was two pieces with the middle missing.
- **Morse words hold together.** A sender's own space between words is
  learnt: "VVVUCTA5UCTA5UCTA5DERMPRMPQSA?K" reads "VVV UCTA5 UCTA5 UCTA5 DE
  RMP RMP QSA ? K". And words are no longer cut where they begin or end like
  an abbreviation: "KOMANDOWANIEM", "KARTA", "BEREGOM", "SNEGE", not "K OM
  AND OWANIEM", "K AR TA".
- **The receiver's scale.** When the voices on the band are all off round
  frequencies by the same amount, the window says so and by how much: the
  frequency correction (PPM) in SDRconnect has probably changed, and a lock
  (150 Hz either side for Morse) may miss its station.

Fixed
- A very strong modem (5248.4 kHz, 50 dB) was some fifty emissions: its
  skirts, and copies of it every 13.8 kHz that the receiver makes. One now.
- Lines at multiples of 50 and 100 Hz about strong carriers (hum) were
  emissions, some read as Morse.
- "Time signal" for idling telegraphs and for carriers under a radar of ten
  sweeps a second; "DRM-type OFDM" for telegraphs of 50 Bd and what is beside
  them.
- Broadcasters' carriers 5 kHz apart were labelled interference.
- The log search follows the label and the text chosen, not only those set
  before it.

Compared with 0.8.0 on 198 recordings (November 16 to December 16): as many
readable Morse words (7,093 and 7,111), with whole words where they were cut;
NAVTEX, RTTY, FT8, FT4, DSC, MIL-STD-188-110A and DRM as before; emissions nothing
is known of 6 % shorter in all. On the busiest one (80 m, 16 December) it needs
17 % less processor time.

## 0.8.0 (2026-12-16): seventh preview release

New
- **Morse on top of a modem is read.** A Morse station inside the band of a
  serial modem (the user's 6494.5 kHz, on a STANAG 4285) was taken in by
  the modem's emission: no session, nothing for a lock to read, and a
  Morse marker or window there gave the *modem* the Morse decoder. The
  detector now looks inside modems for a line that goes on and off as
  Morse does, and follows it as an emission of its own
  (`Emission::overlaid`), read by a Morse decoder that pauses while the
  station is silent instead of reading the modem. Steady carriers, the
  tones of an FSK signal and a modem's own lines are not taken for one. A window over the modem
  ("do not decode") no longer silences the station on it, and a narrow
  mode's marker no longer takes the modem. Measured with Morse added to a
  strong STANAG 4285 recorded off the air: without an error down to 8 dB
  below the modem's power, most of it at -11 dB, pieces at -14 dB.
- **A radio log** (*Radio log*; in Bulgarian *Радиообмен*). The emissions
  on one frequency, with pauses up to 5 minutes, are one entry with the
  fields an operator writes down: modulation (A1A, F1B/50 Bd, J3E...), kind
  and type of traffic, number, main station and correspondents,
  affiliation, purpose, start and end. The program proposes them from what
  was decoded (callsigns by the procedure around them, message numbers,
  groups of five, a ship's weather report with its position); the user's
  corrections go before the proposals and are kept in the log for good.
  Search, and CSV for Excel. Voice
  radiograms of a set form (УФР: "Убор я 12345, как ме чуваш?",
  "приемете сигнал 15") are known by their phrases, Bulgarian or Russian,
  where voice transcription was on. Proposals, not facts: R3E is
  proposed for those, not measured; H3E is the user's to choose, and the
  country is only that of the callsigns' ITU series.
- **Locks: a decoder kept on a frequency for good.** "Lock a decoder on
  this frequency" on an emission (or a click on the waterfall) keeps the
  decoder that reads it on that frequency, saved with the markers
  (`locks.json` in the frequency folder). Its channel stays where it is;
  it reads whatever the detector finds in its band (Morse: 300 Hz), from
  just before it begins, and keeps what it learnt, the tone, speed and
  levels, however long the station is silent (after the program is
  started again it measures the speed afresh: the last speed read there
  may have been the station's partner's). A station back after minutes or days is read from its
  first signal on, short messages included ("R 5NN K"), since everything
  a lock's decoder reads is shown: the user said what it is. Locking an
  emission being read takes over the decoder reading it, nothing lost or
  twice. Each lock has its own box of text under *Locked frequencies*,
  which only grows: what the log holds for it from earlier runs, then
  what its decoder reads, a line for each transmission, with its time.
  Locks are drawn in yellow over the waterfall; *Edit* changes or unlocks
  one.
- **The text in the window is added to, not redrawn.** The selected
  emission's text box was drawn again every time the panel changed (its
  duration and level, twice a second while it is on the air): a word
  being selected was lost, and the box flickered. New text is now added
  to what is shown, and the box follows the end unless it was scrolled up.
- **Morse after a pause: the first letters are read.** A Morse decoder
  carried over a pause skipped the first second or two of what came next
  (it waited for its own silence, added to close the last letter, to pass
  in real time), and with it the station's first letters: "R 5NN K" came
  out as "HNN K". On the user's recordings readable Morse words went from
  6,352 to 6,463 in November (up 1.7 %), 115 to 121 on December 1 and 17 to
  19 on December 11, where the station on 6461.5 kHz now begins each
  transmission "RMP NR 772 RPT" (it read "P", "G" or "GNR"). Some junk
  that December 4 showed at 7880.9 kHz is gone. The price: a decoder
  carried over to a blip of noise now reads all of it (two lines of junk
  on December 11), and two weak stations whose calls came out garbled
  ("LZ4TXKN", "LZ4TX TEST" once) are no longer shown: after a blip of 0.6 s
  their decoders start at a wrong speed and no longer pass.
- **A Morse net is read through its turns.** In a net a main station calls
  and its correspondents answer one by one, each with its own strength
  (the user's net on 5066 kHz: the main station 8 dB under the noise in
  2500 Hz, three answers 10 to 25 dB stronger, all within 1.2 Hz). The
  Morse decoder checks each new transmission (keying after a second or
  more without) from its first 3 s: the station's tone, to the hertz, and
  its speed. Two things were wrong with that:
  - *A check on noise left the decoder deaf.* When the 3 s held no keying
    (a turn found on a noise burst), the loudest noise up to 150 Hz away
    passed for the new station's tone, and the decoder listened there for
    the rest of the emission: a net held through its pauses (the detector
    holds Morse through 15 s) lost all its text after the first answers.
    A tone is now taken only where it stands three times over the median
    of the span: 3 s of noise stay under 2.3 in 999 checks of 1000 (before,
    noise was taken in one check of ten to one of five, by the width
    searched), a weak station stands about 5 times over. In 600 synthetic
    cases (a station, 2 to 9 s of silence, a weaker one on its tone) the
    second was not read at all in 20; now in none.
  - *After a pause the next transmission was not checked at all* (a
    lock's decoder, or one carried over to the station's next emission):
    it went on at the last station's tone. Its first keying is now a turn
    like any other.

  On a synthetic net (`hfc_cw --net 20`: the main station at -9 to -3 dB
  in 2500 Hz, two answers 8 or 18 dB stronger after each of its turns)
  held through its pauses, as the user's was: with every station on one
  tone, 3.2 % of the answers' characters are wrong where 11.3 % were, and
  21.9 % of the main station's after them for 29.8 %; with the answers up
  to 10 Hz off, 5.1 % for 13.4 % and 24.7 % for 32.3 %. The user's
  recording reads as before (its stations share a tone, and no check there
  fell on noise). On the user's other recordings readable Morse words went
  from 6,463 to 6,523 in November, 121 to 120 on December 1 and 255 to 252
  on December 4, and stayed at 19 and 36 on December 11 and 14. A station
  at 4625.5 kHz on December 14 is read that was not shown ("RJD99DE UE
  EAA2 NR 905"); one at 10119 kHz on December 4 no longer is (PA4HJB, 58 Hz
  from the station its decoder was on): it had come within the decoder's
  reach only by such a jump onto noise.
- **Weak Morse is read through its fades.** A weak station on a user's
  recording (5066 kHz, 7 dB under the noise in 2500 Hz) showed nothing at
  all. Three things were in the way, and each is changed:
  - *The carrier is followed, strength and phase.* A sender's oscillator
    runs on between its marks, and the path turns it slowly: what the marks
    around a moment say of it there now decides whether it is a mark. Before,
    a mark in a fade, weaker than the station usually is, was taken for a
    space, and letters fell apart. A sender whose phase jumps at every mark
    is read by its strength, as before.
  - *The speed is the one at which the last seconds fit best as Morse*, of
    22 from 5 to 60 words a minute. Measured from marks cut out one by one,
    it came out too fast in noise, and the station was read as T, M and O.
  - *Morse is believed by its timing, whatever it says.* The decoder now
    weighs how much better the keying fits Morse than random data's or none.
    Text had to hold known words (English, German, radio traffic) or neat
    groups, so Russian, letter groups and weak stations with misread
    characters were never shown. And what is clearly not Morse is kept out,
    also when its letters happen to look right.

  On synthetic letter groups through fading in which the phase wanders too,
  35 % of the characters are wrong where 60 % were (at -6 dB 25 % for 59 %);
  on the older bench 19 % for 29 %. On 31 of the user's recordings with
  Morse, readable words (callsigns, figure groups, traffic) went from 5,472
  to 6,202, up 13 %, on the crowded 80 m band 15 to 20 %; on all 88 of
  November's recordings, with what else is new here, from 5,317 to 6,352
  (up 19.5 %), on December 4's 30 from 210 to 258. A Morse decoder takes
  1.6 % of a processor core instead of 1.2 %.
- **No endless fives.** A data signal's idling (1010...) and noise while a
  decoder's speed ran far too high came out as "5555555H555..." for whole
  minutes (785 characters on the user's November recordings). More than ten
  fives and H in a row are not shown, and count against Morse.
- **Cyrillic Morse.** Sha, Che, Yu and Ya, whose codes no Latin letter has,
  are read and shown; a Russian contact on a user's recording that read
  "SLU*AJ ... *EGO" now reads whole. The other letters are shown as the
  Latin letter with their code. The table exported for Excel is marked
  as UTF-8, so that it shows them.
- **Over-the-horizon radars, DRM broadcasts and wideband modems are one
  emission each, with a name.** A signal wider than 8 kHz was its own noise
  floor, and only its random peaks were found: on a user's evening one
  modem, 21 kHz wide, came out as 850 emissions in half an hour (some read
  as Morse in a list of close frequencies), and the evening's radars as
  some 3,000. They are found by how they repeat themselves, 10 to 100 times
  a second, over their whole width at once, also far below the noise, and
  named *Radar* (with its sweeps a second, up or down, and their width),
  *DRM* or *Wideband data*. Stations on top of them stay their own.
  `hfc_wide` lists them for any recording.

Figures
- **Figures from real recordings: how often the family and mode are named
  right** (`docs/FIGURES.md`, made by `tools/eval/hfc_eval.py figures`).
  On the user's recordings, every emission whose mode is known for sure (a
  decoder whose reading checks itself, Morse with real words, or a label:
  1,292 of 21,412) is scored on what the program says from its
  measurements alone. For 0.7.0: the catalogue names the family right for
  84 % of Morse, 76 % of FSK, 48 % of MFSK and 85 % of PSK, and its
  probabilities are 99 % right at 0.8 or more; the learned family model is
  right on 86 % when it says it is sure, and weak otherwise. 3G ALE, 2G ALE
  and weak serial modems are the weakest.

Classification
- **Two or three keyed tones are Morse.** Morse whose pitch moves, or two
  stations a few tens of Hz apart sending at once, was measured as "2
  tones" and named nothing. It is now Morse: on the user's recordings
  Morse named right 83 % > 89 % (as often right as before when named), and
  November's Morse read 5504 > 5528 good words.
- **3G ALE told from the serial modems by its bursts.** At 2400 Bd PSK
  without a frame, 3G ALE, STANAG 4285 and 4539 scored alike and each lost
  to "none". A mode in the catalogue can now say it is sent in bursts or
  continuously (`envelope`); a bursty emission counts for the first and
  against the second. On the user's recordings 3G ALE named exactly
  0 % > 52 %, nothing else changed.

Detection
- **Serial modems are followed by their frames.** A modem that repeats its
  known symbols every 66.67, 93.33, 106.67, 119.58 or 120 ms is found by
  that, idle or sending, weak or strong, and is one emission. Only some of
  its lines standing out of the noise, it was followed as one emission for
  each, and those of an idle one were read as Morse ("O O O O T"). On the
  user's 28 recordings of 2026-12-11, of 126 modems with STANAG 4285's frame
  124 are one emission (95 before) and 113 are named (88); of 92 with
  MIL-STD-188-110A's, 88 (48) and 45 (35). The 1500 Bd modem with a frame of
  93.33 ms on several maritime frequencies is in the catalogue as not
  identified.
- **A modem's pieces are part of the modem.** A weak modem is seen in
  pieces for its first seconds, until the slow layer sees it whole and
  takes them in; each piece was left behind as an emission of its own.
  An emission that ends as part of another now says so (`merged_into` in
  the log, a column added to the log without changing its version, so
  0.7.0 still opens it): the window drops it from the list and the log's
  search leaves it out, unless something was decoded from it. On the
  user's recordings 35 % of the emissions were such pieces.
- **Automatic recordings played back: the noise is measured right.** They
  hold 10 kHz of their 12, the rest empty. Once a modem's own band was left
  out of the noise measurement, those empty edges were much of what was
  left, and the noise came out far too high: on one recording two STANAG
  4285 modems vanished after 26 s, under it. The empty edges are left out
  (live reception and SDRconnect's recordings have none). A broad signal
  at or under the noise no longer counts for -300 dB in its mean SNR.
- **A 3G ALE burst beside a modem is decoded.** Overlapping a weaker
  modem's edge by a third or more, it was cut off there, and its decoder
  listened 400 Hz off its middle; one shortly after a modem on a nearby
  frequency was taken in by it. Two bursts on the user's recordings were
  lost so; both are read again.
- **A weak modem's decoders start over on its middle.** A modem in a fade
  across part of its band when the finder found it had its decoders set
  where only part of it was (a MIL-STD-188-110A on 4521.5 kHz, 76 s on the
  air, was never named): when its band is seen whole and its middle lies
  130 Hz or more elsewhere, they start over there, afresh. One measured as
  no known modulation (in a fade) is measured again on what follows, up to
  three times. (Not where most of the power is in one line: a Morse beacon
  whose dots repeat every 120 ms is taken for a modem with its key clicks,
  and its session is the beacon's Morse decoder.)

## 0.7.0 (2026-12-08): sixth preview release

Still a preview. Since 0.6.0 the program has been used for over two weeks
on a user's PC (the desktop SDRconnect and an RSPduo), and its recordings
(143 of whole bands, 1,214 made automatically) were played through the
changes. Morse is now decoded live
there, by a new decoder that reads every station of a contest band, holds a
station across its pauses, and reads Morse sent by frequency shift. Voice is
recognised (with its sideband), AM broadcasters are one emission, and what
the operator hears can be transcribed on the PC, offline. Several serial
modems are named by the symbols they always send, and interference from
near the receiver is learnt and labelled. Markers keep their decoder and
the history of their frequency, a record button sits beside the waterfall,
and the log is kept to a size. The program now has a licence, the GNU GPL
version 3. FT8/FT4 and OOK on the air are still to be confirmed there, and
SDRconnect_headless still ends with an access violation of its own.

New
- **AM broadcasting stations are one emission, labelled AM.** A
  broadcaster's two sidebands look like two single-sideband voices, and
  were followed as such (each named Voice, often with its own sideband,
  next to the carrier as a third emission, and pieces coming and going in
  between: on a 41 m recording, three to six emissions per station). The
  detector now finds the carrier with a band of speech or music on both
  sides whose levels rise and fall together (two unrelated stations either
  side of a carrier do not), and follows the carrier and both sidebands as
  one emission, named "AM broadcast" with its carrier's frequency.
  Selecting it listens in AM, as wide as the station. On that recording
  the stations on 7305, 7325 and 7340 kHz became one emission each for the
  whole two minutes. A tone in the programme does not cut a station down
  (only a neighbour lasting 10 s does), and a station first named Voice,
  from one sideband before both were seen, is renamed AM.
- **The decoded text is right under the emissions.** It was at the bottom
  of the window, below the selected emission's details (often the taller
  of the two), so reading it scrolled the waterfall out of view. It is now
  directly under the emissions table, the selected emission beside them
  stays in view while the page scrolls, and the table and the text take a
  share of the window's height (so on a usual screen they start under the
  waterfall).
- **A frequency's history (a register), from the whole log.** "This
  frequency's history" in the selected emission's panel, and "History"
  beside each of your markers (Frequencies): when the station there was on
  the air (day by day, every run of the program) and everything decoded
  there, newest first; within +-50, 150, 500 or 1500 Hz (150 for Morse).
- **A station's text together.** A Morse station that pauses longer than
  the detector holds it comes back as a new emission a few hertz off; the
  selected emission's panel now shows the text of all the emissions within
  50 Hz with the same decoder, in time order, with when and where each began.
- **A marker keeps its Morse decoder.** On a marker with "decode only with"
  CW, the decoder that read its station is kept for as long as the program
  runs (other stations' decoders wait 90 s), whatever the pause, so the
  station's next transmission is read with its tone, speed and levels
  already known; what it holds is published after 90 s. Saving or changing
  any marker or window no longer throws those decoders away (it ended their
  sessions afresh). The speed it learns is kept in the marker (shown in the
  list) and starts the next decoder there, also after a restart.

- **A record button beside the waterfall.** Each receiver's header has
  "● Record (min)" with 1, 2, 5 or 10 minutes (2 by default): the whole
  band of that receiver, as before from Tasks. A recording now stops when
  the receiver's centre frequency changes ("The recording stopped: the
  centre frequency changed"): it is of one centre frequency.
- **A Morse station that pauses stays one emission.** The detector ended
  an emission after 3 s unseen, so an operator listening for 5-15 s came
  back as a new emission, a few hertz off, whose decoder had to find the
  tone and speed again. A keyed narrow emission (at most 200 Hz, keyed on
  and off, seen for 3 s) is now held through pauses of up to 15 s and its
  decoder runs on with its tone and speed. While silent it takes back only
  its own keying (nothing much wider) and is merged with nothing; a held
  station gets no new decoder while silent, and when the Morse decoders
  are all taken, the one paused longest gives its decoder to a new station
  (the decoder is parked and resumes if it comes back). On the
  recordings of 2026-12-04, stations split at a pause: 36 > 19; good
  Morse words (calls, QSO words, groups) 242 > 245.
- **The log is kept to a size, and if you want to an age.** It grew
  without limit over days of running. Settings (Program) now keep it
  to 2000 MB, the oldest deleted first (another run's rows, then the
  oldest of the run going on, which itself is never deleted), and, if you
  want, to so many days (0, the default: no limit by age). A row's age is
  the later of its own time and its run's start, so a recording played
  back keeps its results for as long as a live run's. Checked once a
  minute, and every 2 s while it is over, a few thousand rows at a time so
  that writing waits little; the dialog shows the log's size. The file
  does not shrink: SQLite keeps the space freed for what comes next.
- **STANAG 4285's data mode, found by decoding it.** Once STANAG 4285 is
  recognised, it is now demodulated frame by frame (each frame's channel
  estimated by least squares from its 128 known symbols, and an MMSE
  equaliser made from it) and decoded in every mode it may be sending:
  600, 300, 150 and 75 bps (BPSK), 1200 bps (QPSK) and 2400 bps (8-PSK),
  each with the long and the short interleaver. In the mode that was sent,
  the decoded bits encoded again agree with what was received far more
  often than by chance (the same bits decoded in a shuffled order: a
  Viterbi decoder fits random input to 83 % of its bits, and to 89 % at
  2400 bps, a quarter of whose bits are erasures), and more than in any
  other mode; a second line says it: "STANAG 4285's data mode, found by
  decoding it: 600 bps, long interleave (its code words agree with 100 %
  of the bits received, 15 points more than by chance; the next mode, 1)".
  (Judged against the median mode's agreement instead, 2400 bps was
  named on five transmissions where nothing else was clear.) It takes about
  13 s of the transmission (the long interleaver alone spans 10 s), or
  what there is when it ends (4 s at least: the short interleaver's modes
  only). Nothing of the traffic is shown (most of it is encrypted). The
  waveform as the GPL-3.0 STANAG 4285 decoder of hcab14/signal-analysis
  implements it (read in its fork luwangg/signal-analysis); its frames,
  scrambler, Gray maps, long interleaver and code are borne out by the
  user's recordings: 600 bps with the long interleaver on 28 transmissions (4.6 to 10.3 MHz), 1200 bps with it on 14 (4.64, 6.39, 8.55 and 14.54 MHz), and 600 bps with the short interleaver on 2 (7.51 and 6.76 MHz), up to 100 % of the bits agreeing. Played back: 44 of the 67 STANAG 4285
  transmissions recognised long enough got their mode. The short
  interleaver (an increment of 1 for 12, as assumed: the reference
  implements only the long one) is borne out by two transmissions of the
  recordings at 600 bps (99 and 100 % agreeing); the 75 to 300 bps
  repetition and 2400 bps are checked only on synthetic transmissions.
- **MIL-STD-188-110A's data rate and interleaver, from its preamble.** A
  110A transmission starts with a preamble of 3 (short interleaver, or
  none) or 24 (long) segments of 200 ms, each naming the data rate and the
  interleaver (D1, D2) and counting down to the data. The first 6 s of a
  modem's session are now searched for it (once, by FFT, at every timing
  phase), and where two segments or more follow one another as they must,
  the label says so: "MIL-STD-188-110A recognised by its probes ...; its
  preamble: 600 bps, long interleave (D1 4, D2 6; 10 segments, counted
  down 9 to 0)". At 75 bps 110A sends no probes, and the preamble alone
  finds it. Tables as Willt125's MIT-licensed transcription gives them; its
  count, which departs from the standard's Table XII as printed, is borne
  out by the user's recordings (the counts fall by one a segment). Found
  there on 3 transmissions: 8144.4 kHz (600 bps long), 4504.1 kHz
  (1200 bps long) and 7770.7 kHz (75 bps short), and the program reads
  the same three when the recordings are played back (nothing else on
  November's and 2026-12-01's whole-band recordings: only the start of a
  transmission has a preamble).
- **Interference near the receiver is learnt and labelled, and no longer
  recorded.** The user's recordings, from 1.6 to 14.6 MHz on every date,
  hold steady narrow lines in combs: a 4 kHz source's harmonics, at
  k x 3999.994 Hz (its clock 1.5 ppm slow against the receiver's: 15 Hz
  below k x 4000 Hz at 10 MHz), and lines every 8 kHz at 8000 k + 600 Hz
  and 8000 k + 5200 Hz that drift by up to 10 Hz in an hour; measured as
  carriers, "PSK 35 Bd" or "2 tones", and recorded by the automatic
  recorder as unknown signals (100 of the 547 automatic recordings of
  2026-12-01). Steady narrow lines (on without a break for 8 s, not keyed,
  not decoded) are now kept, and four or more on a comb (a line every 1 to
  16 kHz, within 8 Hz) make it: its lines are labelled "Interference" ("a
  line of a comb every 3999.994 Hz (its harmonics), 130 of its lines seen
  since 2026-11-29: interference near the receiver, most likely") once
  measured, and their decoder sessions end then. A comb seen in one band
  holds near its lines; combs of bands far apart become one comb across HF
  when one spacing within 10 ppm of a whole number of hertz fits them all
  within 12 Hz, and each band's own lines too; lines and combs follow a
  slow drift. The automatic recorder no longer records a narrow emission
  that starts on a line measured there before, on a comb. Kept between
  runs in the data folder (`interference.json`), forgotten after 7 days
  unseen; labelled, never hidden, never a keyed signal or one a decoder
  read, never where a frequency list names a station; "Interference" in
  Settings switches it off. On the user's recordings, each played alone:
  136 labels on 16 of November's whole-band recordings,
  56 on 7 of 2026-12-01's (labelled emissions there 107 > 163); no
  decode lost; processing 31.6 > 23.9 % of real time on those, 55.5 > 52.5 %
  on November's. Replayed in time order over 2026-12-01, all its lines,
  after those of 2026-11-29 (as the program keeps them): of the 170 steady
  lines the automatic recordings were made for, 107 labelled once
  measured; of the 547 recordings, 69 not made at all, none of them of a
  signal a decoder read. (A lower bound: live, the program sees the whole
  span all the time, not just what was recorded.)
- **Naval Morse that did not pass the text check**: five-figure groups in
  one short emission ("D599 25785 30547 03674 32261", a station at
  14556 kHz, 36 s: four or five words, which never reached the six the
  check judges; three groups of five figures now suffice, which random
  keying never makes), and the procedure words of utility Morse ("VVV",
  "QTC", "QSA": "VVV RMX RMXRMX DE UCTA5 UCT S QSA ?" at 10332 kHz). On
  the automatic recordings of 2026-12-01: Morse decodes 116 > 122, none
  lost.
- Fixed: **narrow emissions measured over a band wider than their
  channel.** An emission's 99 % band can grow past the channel its session
  was given while it was narrow; the feature meter then measured beyond
  its audio, where the channel's filter leaves nearly nothing: the noise
  came out nearly zero, the whole band signal, and 59 Hz emissions were
  reported as "multi-carrier, 418 tones 31 Hz apart" (13 on the user's
  recordings of 2026-12-01; 1 now). The meter now measures within the
  channel.
- **Serial-tone modems recognised by the symbols they always send:
  STANAG 4285 and MIL-STD-188-110A** (a decoder family of its own, "Serial
  modem", in Settings). STANAG 4285 sends the same 80-symbol
  synchronisation sequence at the start of every 106.7 ms frame; 110A sends
  known symbols between its data, scrambled by a fixed sequence. They are
  looked for in every emission 1.5 to 3.6 kHz wide (detected at most 4 kHz),
  over the whole emission, far below the SNR at which a rate or a band can
  be measured, and they tell apart modems that share their rate and band.
  The emission is labelled ("STANAG 4285 recognised by its 80-symbol
  synchronisation sequence ... carrier +40 Hz from the emission's centre");
  nothing of the traffic is decoded. On the user's recordings:
  - all 14 labelled STANAG 4285 transmissions recognised, most within 3 s,
    the weakest (1-6 dB, six pieces to the detector) in each piece; 74
    recognitions on the whole-band recordings and 16 on the automatic ones;
  - 110A recognised 14 times, at 7777.8, 7770.2, 8145.0, 4521.5, 4504.5,
    3744.8 and about 6619.5 kHz; in 10 of them the feature meter had
    measured the frame on its own as 66.7 ms, 110A's at 150 to 1200 bps.
    Where it shared an emission with HFDL (6619-6621 kHz, the detector
    making the two one), the emission is now labelled 110A, recognised
    first, and HFDL's decodes are there as before;
  - HFDL, 3G ALE, voice and noise scored 5 to 10, the threshold being 30.

  110A follows the standard as Willt125's MIT-licensed implementation
  transcribes it; STANAG 4529 and 4539 are not recognised this way (their
  sequences could not be checked). Every other decode stayed the same, and
  processing fell (62.5 to 55.5 % of real time over the whole-band
  recordings): a recognised modem's session stops trying other decoders.
- **The catalogue's modes as probabilities.** The modes consistent with an
  emission's measurements were a ranked list; now each likely mode has a
  probability, and so does "none of the catalogue's": a naive Bayes over the
  measured parameters (each counts for a mode when it agrees and against it
  when it does not), the frame and burst periods (strongly), a mode's
  commonness (CW far more than Feld Hell), the amateur bands for amateur
  modes, and the frequency lists. The table shows the likeliest when it is
  likelier than none ("STANAG 4285? 97 %"), the details up to five and the
  rest as "none of the catalogue's". The weights were fitted to the
  emissions decoders read on the user's recordings: there the likeliest
  mode was right for 94 % of STANAG 4285, 88 % of the Morse measured as
  such, 8 of 11 HFDL, 4 of 5 SITOR-B, 3 of 3 DSC, 5 of 7 2G ALE; of the
  emissions named at 80-90 %, 99 % were right; voice, time signals and DRM
  (no parameters in the catalogue) came out "none" most of the time. 3G
  ALE never came first: every 2400 Bd modem shares what is measured of it.
- **ARQ's rhythm is measured**: an ARQ link sends a block and waits for the
  acknowledgement, at a fixed period: SITOR-A every 450 ms, PACTOR every
  1.25 s. Bursts starting at a regular period are measured ("bursts of 210
  ms every 450 ms") and tell SITOR-A from NAVTEX, DSC and CODAN Selcal (all
  100 Bd / 170 Hz FSK), and PACTOR I from other 200 Bd FSK.
- The demo's STANAG 4285 sends the real synchronisation sequence, and is
  recognised.
- **The program has a licence: the GNU General Public License, version 3
  or later** (`LICENSE`; installed as `LICENSE.txt`, and named in
  *Settings*). Until now there was none. All the code it contains from
  others is MIT, BSD or public domain, which the GPL can take; with it, the
  best open decoders and skimmers, which are GPL-3.0, can be used.
- **A measuring stick for changes: `tools/eval/hfc_eval.py`.** It plays a
  set of recordings through the program at full speed and measures what
  came out:
  - emissions, and how many are pieces of one signal;
  - carriers, symbol rates, decodes per decoder, Morse characters, voice
    recognitions;
  - for the transmissions labelled in `recordings/labels`, whether each was
    found, in how many pieces, merged, recognised.

  `compare` shows what changed between two runs and fails when something
  got worse; a run that did not finish is called so. Every change to
  detection or classification is checked this way before it stays (a
  detector change on 2026-11-29 that joined a weak modem cost a sixth of the
  voice recognitions on a busy band, and was undone).
- **How well the measurements hold up on an HF path:
  `tools/hfc_measure_bench`.** Synthetic emissions of 20-odd modes go
  through simulated HF paths and are measured at -3 to 30 dB SNR:
  - the paths are ITU-R F.1487's (two paths, Rayleigh fading; quiet,
    moderate, disturbed, flutter), simulated by `testing/hf_channel`;
  - the emissions include serial modems with frames and bursts, 2G ALE's
    repeated words, interference lines on top of a modem, and one tone of
    an FSK pair.

  It prints, per mode, path and SNR, how often the modulation, symbol rate,
  frame and tone spacing come out right, and whether the catalogue lists
  the mode. These curves (`docs/MEASUREMENTS.md`) are what a change to the
  measurements is checked on, beside the recordings. `hfc_eval` now also
  scores the measurements on the recordings' emissions whose mode is known:
  those a decoder read, or a label names.
- **SDRconnect's receiver is started by the program.** When SDRconnect
  reports its receiver not started ("started" false: its play button not
  pressed), the program starts it (`device_stream_enable`), when it
  connects and when the IQ stops. Until now no IQ came, and the program
  worked only when the receiver had been started in SDRconnect before it
  (a user's report, 2026-11-29). Tested with the fake SDRconnect; not yet
  with a real one. A test also closes the fake SDRconnect while the program
  runs and starts it again: the program waits for it and carries on.
- **Every line of the log has its time** (and the log starts with the
  date), and a crash also leaves its description in a file beside the dump
  (`crashes\crash-<time>.txt`: which program, when, where), which the
  diagnostic report carries as well as the dump. `HFClassifier.exe` itself
  is guarded too: until now only its worker was, so a crash of the
  supervisor ended both with nothing written anywhere.
- **Automatic recording** (Settings → *Automatic recording*, or
  `--auto-record` for one run): the program records by itself what fits
  rules you choose. What: what no decoder reads (not plain carriers, nor
  the FT8, FT4 and WSPR sub-bands), what is called one of the words you
  give (by a decoder, the measurements or the model: "ALE, PSK, CW"), or
  everything; only inside frequency ranges, at least so strong, so long
  on the air, so wide. How: each emission on its own (the 10 kHz around
  it at 12000 samples a second, 96 kB a second, from just before it was
  detected until 3 s after its end, a station coming back meanwhile
  included), or the whole band. Limits: so many an hour, so many
  megabytes (then stop, or delete the oldest automatic recordings), the
  same frequency not again for so many minutes. An emission is recorded
  from its start and judged when it ends: a recording that turns out not
  to fit (too short, too weak, read by a decoder) is deleted. Into the
  recordings folder's `auto`, named by time, what and frequency; a chip at
  the top shows what is being recorded. Playing a long recording back with
  it on puts its signals into small files of their own: from one of the
  user's 2-minute recordings at 8.3 MHz, the 4 signals no decoder read.
- **Recordings of 12 kS/s** (the automatic recordings of one emission, and
  narrow recordings from other programs) are played back; the lowest rate
  was 24 kS/s.
- **The program starts itself again after a crash.** `HFClassifier.exe`
  runs it as a worker process (`hf_classifier.exe`): a crash, which took
  the whole program down and looked as if SDRconnect had dropped the
  connection, now ends only the worker, which is started again within
  seconds (a balloon says so); one that stops answering for 60 s is ended
  and started again. After 5 restarts in 10 minutes it gives up and says
  so. A crash also leaves in the log the exception and where it happened,
  and a crash dump in the data folder's `crashes`; the diagnostic report
  carries the newest.
- **A connection to SDRconnect that hangs is noticed.** When SDRconnect
  sends nothing for 5 s the program pings it, and after 30 s of silence it
  connects afresh; a hung SDRconnect or network used to look connected for
  ever. When the IQ stops while the connection stays up (the device reset
  or reopened), the program asks for it again, then, after 20 s without
  IQ, connects afresh and sets up again (every minute after three tries).
  The log says when the program closed the connection itself, and why.
- `hf_classifier --play ... --exit` ends with where the processing went
  ("decoder CW 39.1 s, decoder PSK 27.6 s, ...").
- **A new Morse (CW) decoder** (`core/src/cw.cpp`) in place of the copy
  of the SDRuno plugin's (`decoders/morse`, which decides key down or up
  at every instant against a threshold and then times the pieces). It
  decides nothing early: each 5 ms of the tone gets the likelihood of key
  down against key up (noise and keyed levels fitted to the seconds
  around it, at up to three levels, so fading and two stations taking
  turns are followed), and a Viterbi search finds the most likely reading
  of the whole stretch, marks and spaces timed as the sender keys them
  (learnt as it reads: hand-sent Morse with long dashes too), through the
  Morse alphabet only. On synthetic Morse (`hfc_cw --bench`: six texts,
  two noise seeds; SNR in 2500 Hz), characters read wrong, old decoder
  against new: 20 WPM at -3 dB 11 % / 0 %, -6 dB 81 % / 3 %, -8 dB 99 % /
  18 %; 12 WPM at -8 dB 99.7 % / 0.8 %; hand-sent 18 WPM at -6 dB 83 % /
  4 %; 40 WPM at -3 dB 24 % / 2 %; fading by 12 dB every 4 s, peaks at
  +3 dB, 45 % / 8 %. The new one is never worse above -3 dB. About 1.5 %
  of a processor core per Morse signal (the old one: 0.3 %).
- **Morse sent by frequency shift** (F1A: one tone for key down, another
  for key up, as at 4538 kHz on the user's recordings: five-figure
  groups) is read from both tones together; the old decoder read neither
  (each tone was a "keyed carrier" of its own, and the key-up one read as
  Morse is nonsense). Found when a second keyed tone 60 to 450 Hz away
  falls as the first rises, element by element; the tone that holds
  through the word spaces is the key-up one. When only the key-up tone is
  detected as an emission, its session reads the text; when both are,
  the key-down one does. Such Morse passes the text check on that
  evidence (five-figure groups with a misread figure pass no word test).
  On the 7 recordings at 4538 kHz: groups read in each ("89666 55517
  49360 93648", "65278 09181 58975 52053"), before: nothing.
- **A Morse station is read across its pauses.** The detector ends an
  emission at a pause, so a station's transmission, or both sides of a
  contact on one frequency, came as several emissions, and each started
  the decoder afresh (its speed, levels, and the text check's evidence);
  a contest exchange never got far enough to be shown. Now the decoder
  waits up to 90 s for the next emission within 25 Hz and goes on as if
  there had been no pause (a pause of up to 4 s is filled with silence,
  so a word is not cut); what it still holds is shown when its station
  does not come back.
- **Morse on a full contest band: a decoder for every station (the Morse
  band service).** A contest band has more stations on the air at once
  than the program has decoding sessions: on the user's 40 m recordings of
  2026-11-29, a quarter of the strong stations' pieces never got one. Now,
  when the sessions are full, an emission Morse may be gets a session with
  a Morse decoder only (no other decoders, no measuring) beyond the limit,
  up to as many again; a session decoding Morse no longer takes one of the
  limit's places; and one that has read no Morse for 20 s makes room for a
  waiting one. On the two contest recordings (the program's figures before
  and after):
  - emissions labelled 149 > 595 and 163 > 545;
  - Morse decodes 453 > 1361 and 449 > 1269, Morse characters
    5411 > 13107 and 5760 > 12237;
  - emissions longer than 10 s left unread 324 > 129 and 280 > 135.

  The price is processing: a Morse decoder takes about 1.5 % of a
  processor core, and those recordings took 144 > 212 % and 144 > 205 %
  of one core at full speed (timed alone; the PC's load moves these
  figures by about 10 %). Over all the whole-band recordings, 58 > 61-62 %.
  *At most this many signals at once* (Settings) limits these sessions
  too.
- **Every piece of a Morse station is labelled.** The decoder carried
  across a station's pauses often passes its text check only in a later
  piece; the pieces it had read before stayed "unknown". Now each gets the
  text read in it (by when the decoder read it: it reads behind the audio)
  as its own identification. The next piece is also found by the last
  piece's frequency, not only the decoder's tone (while the two are within
  100 Hz: a decoder that went over to another station goes on with that
  one), and a session that adds a Morse decoder later takes the waiting
  one too. Of two decoders waiting as near, the one that passed or found
  Morse sent by frequency shift goes on: both tones of such a station are
  emissions with a decoder each, and when the other one went on, the
  station's text could stay unread (a user's 4538 kHz recordings).
- **Strong Morse stations whose key clicks widened their measured band get
  a Morse decoder.** The 99 % band is summed over an emission's life, and a
  moment of clicks at its start left it at 1078 Hz around a station
  detected 127 Hz wide (LZ5R on the user's recording): its sessions got
  PSK500, fax, SSTV and voice decoders, never a Morse one. An emission
  detected at most 150 Hz wide with a 99 % band up to 1600 Hz now gets one
  too (wider limits put Morse decoders on 147 narrow emissions of a busy
  voice band, which read nothing).
- **Contest exchanges pass the text check.** "5NN15", "599014", "5NN2T"
  (the report with the serial or zone run on, in figures or the letters
  sent for them) count as signal reports, and a contest's many E, I, S, H,
  T and 5 ("CQ II1X TEST" is 60 % of them) are allowed when the words are
  plausible. Not "ENN", which noise keyed as Morse makes easily. And a call
  in three to five words passes: "CQ", "TEST" or "DE" with one callsign
  sent twice, every word known. "CQ F4AIF F4AIF TEST", read clean, was too
  short to be judged and never shown; read worse, with junk words around
  it, it had passed.
- **Five-figure groups read with a misread figure** ("53874 22636 26122
  7432WA") pass as Morse on a keyed tone when three groups or more are
  clean (random keying makes none). Found when a station's groups and its
  procedure words ("R 853 K", 5066 kHz) came in one stretch of text, which
  then failed the check.
- Fixed: **random letters read as Morse on T-600's tones**. Beside a 4:3
  code detector (a measured FSK signal), the Morse decoder needs real
  words to pass: T-600's alternating tones look to it like Morse sent by
  frequency shift. On the user's recordings of a T-600 signal at
  4538 kHz (2-FSK, 200 Hz, 50 Bd), "OA3!LTKKA E0NXKFOUA KT5VRETRSDQHHG"
  and the like are gone (569 characters of them down to 133 on another).
  Still read as Morse: the strong T-600 signal at 6504 kHz, where no 4:3
  code is found; and some keyed carriers' random letters, as before.
- **PSK decoders are stopped on a keyed tone** (an emission measured as
  OOK): they cannot read one, and on a contest band they took as much
  processing as the Morse decoders.
- **Words run together are split** ("CQCQDEOS5Z" → "CQ CQ DE OS5Z",
  "RA3AGFTEST" → "RA3AGF TEST"): where a space between characters was
  long for that sender and the pieces read as traffic (Q codes and
  abbreviations, callsigns, figures and contest serials).
- **A strong station's key clicks are not taken for a station**: a tone
  keyed in step with one at least 6 dB stronger 60 to 450 Hz away is not
  read (on the user's 80 m recording, the clicks of a 51 dB contest
  station 85 Hz away were printed as "INFIE IE I E E I HS").
- Tool `hfc_cw`: the old and new Morse decoders on a WAV, and the
  synthetic benchmark (`--bench`).
- **Voice transcription cleans the audio first** (`core/src/voice_clean.cpp`,
  on by default, Settings → *Clean up the audio*): steady tones (pilot
  tones, heterodynes) are cut by 40 dB and the steady hiss lowered by
  up to 12 dB before whisper hears it. A steady tone also hid the speech
  from the transcriber's speech detector, and nothing at all was
  transcribed (the user's recording at 6618 kHz has a pilot tone 42 dB
  over the voice). With "auto" as the language, the language three
  stretches agree on is used from then on (short noisy stretches were
  taken for other languages, their words made up in them); whisper
  searches more widely (beam search) whenever nothing is waiting. On
  speech made with Windows' text-to-speech (radio phrases, 54 s each) put
  through an SSB passband with noise, words wrong before and after:
  pilot tone 100 % / 11 %, heterodyne 100 % / 25 %, noise at 0 dB 83 % /
  31 % (another voice 92 % / 42 %), fading by 12 dB 76 % / 35 %, mistuned
  by 120 Hz 21 % / 15 %, no noise 15 % / 5 %, noise at 10 dB 7 % / 5 %;
  worse at 5 dB (11 % / 19 %, whisper left out the first sentence; the
  other voice 13 % / 18 %). Averaged over the ten: 52 % / 21 %. Evening
  out fading was tried and left out: it made whisper's speech filter drop
  whole sentences.
- **Voice (SSB) is recognised**, labelled "Voice (USB)", "Voice (LSB)"
  or "Voice (SSB, sideband not clear)": speech by its voiced pitch, its
  pauses and a spectrum that keeps moving (data modems keep theirs, FSK
  holds its tones, MFSK hops further), named after two 6 s windows; the
  sideband from the sharp edge the suppressed carrier leaves
  (`core/src/voice.cpp`). On the user's recordings (7 voice emissions,
  heard as such; about 45 data signals): 45 of 49 voice windows, none of
  347 data windows (the thresholds were set on these same recordings).
  It can be switched off with the other decoder families ("Voice"). SSB
  voice often comes out of the detector as several narrow emissions (a
  formant region each), each labelled. AM and FM voice are not
  recognised yet.
- **Voice transcription of what you hear**, with whisper.cpp built into
  the program (no internet needed). Tune SDRconnect until the voice is
  clear and click "Transcribe what I hear" above the receiver's
  waterfall: SDRconnect's audio (what its demodulator plays) is cut at
  the pauses and written down until you click "Stop transcribing". The
  lines go to the log as "Transcript", at the receiver's frequency, with
  the language and mode ("[ru, LSB] ..."). Nothing is transcribed
  without that click, one receiver at a time; the text stays on this PC.
  Settings: the language spoken (or recognised by itself), the processor
  cores (by default the fast cores less one) and a speech filter (Silero
  VAD) that skips noise, so less is made up. Text whisper makes up on
  noise ("Продолжение следует...", "[music]", the same line again) is
  dropped. The installer's new component "Voice transcription" (ticked
  by default, 264 MB) holds the model, Whisper small quantised to 8 bits;
  ggml's code for each processor generation is included and the best is
  chosen at run time, so it runs without AVX2 too. Speed on an i5-7500
  (3 cores): about real time; when it falls behind, the oldest waiting
  speech is skipped and the time is shown.

Fixed
- **Decoded text no longer disappears from the window.** On a busy band the
  window dropped the oldest ended emissions with their text after 2000; a
  browser that connected again (a tab Edge put to sleep, the PC woken)
  got back only the latest 300 emissions and 200 decodes. Now emissions
  nothing was read from go first and text is kept far longer, and a browser
  that connects again to the same run keeps everything (a restarted program
  sends that run's decoded emissions, up to 3000, and its latest 5000
  decodes). Everything stays in the log (Search the log, the history).
- **Voice: listening and transcription with the right sideband.** Selecting
  a voice emission left the listening mode at whatever was used last (LSB
  on a USB signal made its speech unreadable, and transcription with it).
  It now takes the sideband the program measured (Voice (USB) or (LSB)), and
  where it could not tell, what is usual there: LSB on the amateur 160, 80
  and 40 m bands, AM in the broadcast bands, USB elsewhere.
- **Morse: the other station in a QSO is read too.** A contest station's
  answer at another speed was lost: the decoder kept the first station's
  speed until the difference had lasted several seconds (an answer is
  over by then), and a filter narrowed for a slow station smeared a fast
  one's dots. Keying after a second's silence is now checked as it comes
  in: decisions wait until 3 s of it are known, its tone is found again,
  and its speed is measured through a wide filter of its own (the decision
  filter is not opened); a speed 1.45 times faster or slower, measured
  cleanly, is taken at once. A new benchmark of QSO turns
  (`hfc_cw --qso`: 30/15, 15/30, 36/18, 18/36 and 25/25 WPM, the answer
  15 Hz off): characters wrong 34 % > 12 % (none from 0 dB up, against
  33-65 % before); the single-station benchmark unchanged (29.1 %).
  On the user's contest recordings, callsign and QSO words +2.7 %
  (80 m 3511.5 kHz +13 %, 40 m 7023.9 kHz +7 %, two others -1 and -6 %).
  An earlier try (2026-12-02), which opened the decision filter at every
  turn and took a speed from a second of signs, had cost 3.8 % there.
- **STANAG 4529 and STANAG 4539 recognised by their known symbols.** Like
  STANAG 4285 and MIL-STD-188-110A, by what they send the same way every
  frame, folded at the frame's period: STANAG 4529 sends STANAG 4285's
  80-symbol synchronisation sequence at 1200 Bd every 256 symbols
  (213.3 ms); STANAG 4539 a 31-symbol mini-probe, the 16-symbol Frank
  sequence sent cyclically, after every 256 data symbols (119.6 ms at
  2400 Bd). Both were read from the Signal Identification Wiki's samples
  (downloaded for this, kept outside the repository): 4285's sequence
  matched 99.7 to 99.8 % of the folded symbols of two 4529 samples, and
  two 4539 samples of different stations (8000 and 9600 bps) showed the same
  probe. Recognised: 3 of the 5 4529 samples and 2 of the 5 4539 samples
  (the clearest of the others are 2.2 and 2.4 s long, under the two checks
  a second apart; one 4529 sample does not fold at 1200 Bd at all). A match
  now also needs the folded symbols to fit the pattern itself (a modem
  with known symbols of its own every 287 symbols, but another sequence,
  was taken for STANAG 4539), and the serial-modem recogniser runs on
  emissions from 1000 Hz wide (was 1500 Hz: 4529 is 1240 Hz wide).
- **An old EiBi schedule is pointed out.** EiBi publishes a schedule per
  season (A from the last Sunday of March, B from the last Sunday of
  October); the built-in one is B26. When the newest one loaded is of an
  earlier season than now, the Frequencies button shows "(!)" and the
  dialog says which season it is and which it is now, with the download
  below. The download now asks for the season by its exact start, not by
  the month (in the last days of October it asked for the season ending).
- **A burst over a station is decoded, and the station too.** A short wide
  burst (a 3G ALE call) over a station already on the air (a Morse
  station) widened the station's emission for a moment: the station's
  decoder was stopped before its text passed, and the burst's decoders
  started on the merged emission too late. A segment at least 400 Hz wide
  and 2.5 times the 99 % band of an emission on the air for a second is now
  an emission of its own, kept apart while seen for less than 2 s; after
  it, the station's keying is the station's again, and a station heard for
  a while is not taken over by a wide emission's session. A wide signal
  that lasts is merged into the earliest emission under it after 2 s, as
  before. Not for weak bursts (a few dB above the floor), which are found
  as weak wide regions like a weak modem's pieces.
- The record button beside the waterfall hid only in the program's state:
  it stayed on the screen while recording, and in the demo, where there
  is nothing to record (any element hidden that way is now hidden whatever
  its own layout).
- On a phone-sized window: the buttons at the top wrap instead of running
  off the right edge, and every dialog fits (Settings' fields were up to
  45 px wider than the dialog: a fieldset is as wide as its widest content
  unless told otherwise, and a select as wide as its longest option; the
  two-column rows are one column below 520 px).
- The decoded text of the selected emission no longer jumps while you
  read it: when it is redrawn, it keeps where you scrolled to (and
  follows new text only when you were at the end).
- Transcripts (speech recognised, not tied to one emission) are listed
  under the Transcript chip in the table, with their full text, instead
  of only in the recently decoded list.
- With "everything" on, the automatic recorder no longer records the
  lines of the interference model (66 of the 1214 recordings of
  2026-12-04 were "Interference"); a match word naming "Interference"
  still records them.
- **What an emission is measured to be holds up on real HF paths.** The
  measurements behind "PSK, 1800 Bd, frame 25 ms" were tuned on signals in
  white noise. Through fading, in bursts and beside interference they went
  wrong:
  - modems sent in bursts (HFDL, 3G ALE) had no modulation, or "OOK": the
    gaps between bursts counted as keying;
  - fading made 2G ALE "multi-carrier" or "PSK" (MFSK needed a steady
    envelope), PSK31 look like Morse, and a carrier nothing;
  - a steady line inside HFDL's band hid its 25 ms frame (read as 50, 75 or
    150 ms), and the lines' beats read as 900 Bd;
  - a band the detector gave too narrow cut off a modem's rate (1000 or
    450 Bd for HFDL's 1800);
  - one tone of a weak FSK signal, split off by the detector, read as
    "PSK 100 Bd" (consistent with PACTOR II).

  Now:
  - the envelope is also judged within 200 ms, where fading hardly changes
    it, and keying is gaps per second of the time the signal is there;
  - MFSK is one tone at a time (the strongest tone holds 73 to 100 % of
    their power; in a multi-carrier modem 7 to 24 %);
  - a wide signal whose rate fills its band is PSK also in bursts;
  - strong narrow lines on a modem are taken out before it is measured;
  - a frame needs to stand 3 times above the lags around it, not 4, and
    to repeat at most of its multiples;
  - the occupied band is measured as ITU-R SM.443 does (99 % and -26 dB
    bands, "estimated" when the peak is under 30 dB above the noise), and a
    wide emission is measured over it when the detector's band is
    narrower;
  - beside a narrow emission, the other tone of an FSK pair is looked for:
    one keyed the other way.

  On the simulated paths, over all of them and -3 to 30 dB, the share
  measured right went up for:
  - HFDL: 83 to 99 %, its frame 60 to 79 % (listed in the catalogue 76 to
    99 %);
  - 3G ALE: 21 to 77 %;
  - 2G ALE: 11 to 72 % (listed 10 to 71 %);
  - PSK31: 57 to 76 %;
  - a carrier: 27 to 63 %.

  None went down. The catalogue now has HFDL's frame (25 ms: 30 data and
  15 known symbols) and 2G ALE's (392 ms words), so those are listed when
  their rate is not measured.

  On the user's 89 whole-band recordings, among the emissions a decoder
  read:
  - HFDL measured as PSK on 8 of 12 (3 before), its frame right on 8 (3;
    4 were read at a multiple before, none now), listed on 8 (2);
  - 3G ALE as PSK and listed on 8 of 8 (2).

  Decodes are the same, apart from:
  - six more readings of T-600's 4:3 code (and one on the automatic
    recordings): its tones, which the Morse decoder read as random
    letters, now measure as FSK, and the code's detector runs on them;
  - two QPSK63 decodes and two Morse ones that were random letters;
  - three SITOR-B decodes that repeated, from the second tone of a split
    signal, what the first tone's session read.

  Processing is 2 % slower (55.9 % of real time against 54.9 %). See
  `core/README.md`.
- **Weak serial modems are one emission, not a dozen pieces.** A modem a
  few dB above the noise, fading, with the notches of multipath moving
  across it, came out as many short emissions. On the user's recordings
  the STANAG 4285 transmissions (2.5 kHz, 2400 Bd, 106.67 ms frame; the one
  at 5161.9 kHz, recorded as "tur600", is one of them) made 17 pieces each
  on average. The detector now also keeps a slow layer: its frames averaged
  over 1 s. A wide region of it becomes one emission when, for 2.5 s in a
  row:
  - its power hardly changes from one 128 ms frame to the next (median
    change at most 1 dB; speech changes by about 4 dB and pauses, a fading
    modem by 0.4 to 0.6 dB);
  - its edges are sharp (a hump of noise has none);
  - no line stands 10 dB above it (a carrier, a Morse station, FSK tones:
    the frames have those right).

  Now 6 pieces on average, and 9 of the 14 labelled transmissions are one
  emission (the 5161.9 kHz one: 14 pieces, now 1). Still in pieces: the very
  weak (1 to 6 dB), and pieces from the first ~5 s, before a region is
  accepted.

  Checked on all 89 whole-band and 222 automatic recordings: every decode is
  the same (voice 137, FT8 158, HFDL 64, SITOR-B 139, ALE 40, ...). The only
  difference is Morse "read" from 50 Bd FSK signals (T-600), which is
  garbage either way. There are 8 % fewer emissions, and processing fell from
  66 % to 55 % of real time, with fewer pieces to decode. The slow layer
  itself costs about 2 % of one core at 2 MS/s. See `core/README.md`.
- **Interference lines are called carriers.** On the user's recordings of
  2026-11-29 many "unrecognised" emissions are steady lines on exact
  multiples of a kHz, in combs every 3, 4 or 5 kHz (2502, 2511, 2520 kHz;
  3752, 3760, 3768 kHz; 4180, 4190, 4200 kHz): interference from something
  near the receiver. Those whose level varied by 10 to 17 % and that
  measured up to 130 Hz with their skirts were not "carrier" (the limits
  were 15 % and 60 Hz; now 25 % and 150 Hz), and those with mains hum read
  as "PSK 50 Bd" (a 50 Bd modem cannot fit in 40 Hz; now a line whose only
  rate is 50, 60, 100 or 120 Hz in a band too narrow for it is a carrier).
  On those recordings 30 emissions are now carriers, none before; no decode
  changed, here or on 7 older recordings. The table also shows the
  catalogue mode a measured signal fits best ("≈ PSK, 2400 Bd · STANAG
  4285?"), a fit, not a decode.
- **Automatic recording counts a decode by its frequency**: a Morse station
  is read across its pauses, and its text can come after the emission it
  was read on has ended, so recordings of stations that were read were kept
  as "unknown".
- **Typing a mode or a width in the selected emission's panel was undone**:
  the panel was built afresh every time its emission was updated (about
  once a second), which took away what was being typed and the focus. Its
  controls are now made once for each selection and only the information
  beside them is drawn again; the search box of *Frequencies* keeps what
  is typed in the same way.
- **Morse decoding takes about 16 % less processor time**, with exactly the
  same text (on 7 of the user's recordings: the same 6607 characters). The
  fit of the noise and keyed levels, most of its time, computes the same
  with fewer exponentials and logarithms. On the synthetic benchmark
  (`hfc_cw --bench`) 48.7 s became 40.7 s; on the user's 250 kS/s
  recording at 8424 kHz, 34.9 s of processing for 2 minutes became 28.0 s.
- **The program crashed within a second of starting** (and again after
  every restart, even of the PC) when a frequency window or marker chose
  HFDL, FAX, SSTV, TIME or DRM for a signal on the air. Those decoders
  listen to a second audio view of the signal (its middle at 1800 Hz),
  which only ALE sessions had; the chosen one read past the end and the
  program went down, so that it looked as if SDRconnect dropped the
  connection. Such a session now has the view, and the chosen decoder
  decodes (on a user's recording at 6.6 MHz with an HFDL window: 20 HFDL
  messages instead of a crash). In 0.6.0 as well. A test now tries every
  decoder that can be chosen. The diagnostic report now includes the
  windows and markers (`decode_windows.json`, `my_markers.json`).
- **FT8 and FT4 decoded nothing when the PC's clock was a few seconds
  off**, which is why the user's PC had no FT8/FT4 decodes live. Slots
  follow this PC's clock; without internet it is never synchronised, and
  the IQ arrives late besides: in the user's recording of 2026-11-16 every
  FT8 signal began 3.4 to 6.4 s after the slot start by the clock, and
  ft8_lib looks only from 1.6 s before to 3.1 s after. Each slot is now
  decoded with margins before and after it (FT8 5.12 s and 4.5 s, FT4 2 s
  each side), so FT8 signals are found from 6.7 s early to 7.8 s late and
  FT4 from 2.5 s early to 4.7 s late; that recording gives 50 FT8 decodes
  instead of none, and one from 2026-11-17 (2 s late) the same 22 as
  before. Results come 4.5 s (FT4: 2 s) later than before.
- **3G ALE: every real burst was reported as "BW1 burst, data not
  decoded (too weak or damaged)"**, even at 25 dB. They are STANAG 4538
  traffic: bursts with BW1's preamble whose Walsh-coded data ends after
  25 symbols (BW5, fast link set-up), 24 or 16, where a BW1 has 36; the
  decoder read the noise after them as the rest of a BW1. They are now
  named by what they are ("3G BW5 burst (STANAG 4538 fast link set-up)
  ... not decoded"); their coding is not public, so their content is not
  read. In the user's recordings: 13 BW5, 5 of 24 and 4 of 16 symbols, out
  of 22.
- `--settings FILE` discarded the options written before it on the command
  line (`--http 0 --settings f.json` used port 8073); it is now read first,
  wherever it stands.
- Building on Windows in a folder whose path has non-ASCII letters (such as
  "Документи") failed in the resource compiler; the icon is now referred to
  without its path.

Tested: on synthetic signals and HF-path simulations, on the user's
recordings (November, 1 and 4 December; `tools/eval`, every change compared
with the one before), against the stand-in SDRconnect, in Chromium (both
languages, phone width, every dialog), and as test installers on the
user's PC with a real SDRconnect and RSPduo.

## 0.6.0 (2026-11-17): fifth preview release

Still a preview. With 0.5.1 on a user's PC (the desktop SDRconnect and an
RSPduo, receiving without loss) there were still no CW, OOK or FT8/FT4
decodes live; the cause is being looked for in the user's recordings and
is not fixed in this version. This version lets you tell the program what
to decode where, and what to leave alone. SDRconnect_headless still ends
with an access violation of its own after opening the radio.

Your own decoding rules
- New: **frequency windows.** Drag across the waterfall to mark one, then
  choose what happens to the signals whose centre is in it: one decoder
  only (with RTTY's rate and shift), used without the usual guesses from
  the bandwidth and without the check that its text reads like radio
  traffic; or **no processing** at all (no decoding, no classification,
  and no FT8/FT4/WSPR or HFDL channel inside it). Where windows overlap,
  the narrowest decides. Shown over the waterfall (click a window's label
  to change or delete it) and listed in Settings → Processing. Kept in
  `decode_windows.json` in the databases folder, so it travels with the
  lists to a PC without internet.
- New: **a marker's decoder.** "Decode only with" in a marker's dialog:
  signals within 1.5 kHz of the marker get only that decoder. When the
  selected signal has been decoded (green), the decoder that read it is
  filled in.

Fixed
- Saving a marker (or a window) on Windows while the file was open in
  another program was reported as done though nothing was written; it is
  now reported as failed.

Tested: on synthetic signals, against the stand-in SDRconnect, in Chromium
(drawing, changing and listing windows, a marker's decoder filled in for
every decoded mode of the demo), and by CI on Windows (build, installer,
silent install). Not yet with a real receiver.

## 0.5.1 (2026-11-17): fourth preview release

Still a preview. 0.5.0 ran with a real SDRconnect (the desktop program,
API 1.0.3) and an RSPduo on one user's PC, receiving without loss (99.7 %
of the IQ, no gaps, nothing dropped), and decoded nothing: a recording
made with it showed why (below). SDRconnect_headless found the radio and
then ended with an access violation of its own; that is not solved.

Decoding
- Fixed: **real Morse traffic that was not amateur radio was never shown.**
  A user's recording (23 WPM, 10 to 15 dB over the noise) was
  read by the Morse decoder ("E RPTK E E E E E TEJ R 853K", confidence
  0.7 to 1), then refused by the check that keeps other modes' signals
  from being labelled CW: it wanted callsigns, "CQ" or known words, and
  took the many single E's for noise keyed as Morse. When an emission is
  measured as a keyed tone (OOK) and its key-down times have the timing
  of Morse (dots, dashes about three times longer, next to nothing at two
  units or at five and more, measured apart from the decoder), confident
  Morse now passes without known words, provided its words are short as
  people's are. That recording now decodes. A test plays such Morse next
  to a carrier in deep fading and to random on-off keying at 8, 12 and
  20 Bd: the Morse decodes, the others give nothing (also checked with 16
  random sequences).

SDRconnect headless
- After headless reports the radio, the program waits 3 s before setting
  it up: on a user's PC headless stopped answering right after reporting
  the radio and then ended with an access violation (0xC0000005); whether
  a question at that moment caused it is not known.

Window server and files (made with GitHub Copilot, reviewed)
- At most 64 connections to the window's server at once (more are
  refused), and 5 s for a request's whole header, not for each read.
- Fixed: stopping could hang on a browser that no longer read.
- Exactly one Host header; WebSocket version 13 only; text messages from
  browsers must be UTF-8 (not those from SDRconnect: a name in a Windows
  code page must not cost the receiver its connection); "%00" stays text in
  addresses.
- Pictures and reports are served only as plain names of regular files
  up to 64 MB; ZIP files are written only within their 4 GiB limit and read
  only with names that stay in their folder.
- Fixed: two diagnostic reports made in the same second had the same name,
  and the second replaced the first.

## 0.5.0 (2026-11-16): third preview release

Still a preview. A test build of 0.4.0 with the diagnostic report below
connected to a real SDRconnect (the desktop program, API 1.0.3) and an
RSPduo on one user's PC: 97.9 % of the IQ arrived at 2.048 MS/s, without
gaps. That report also showed what this version fixes: the processing
falling behind on a busy band, and SDRconnect_headless answering
"Refreshing..." and nothing else. 0.5.0 itself has not yet run with a
real receiver; the headless fix is tested only against a stand-in that
imitates what that report showed. Everything else is tested on synthetic
signals and against the stand-in SDRconnect (`testing/`), and by CI on
Windows (the installed program, its diagnostic report, its log).

Processing
- Fixed: **0.4.0 fell behind on a busy band and dropped the signal**, so
  that it decoded far less than 0.3.0 did (a user's report: 0.3.0
  decoded FT8/FT4 and CW at once, 0.4.0 not even one CW signal; its
  diagnostic report showed 431 million samples dropped at 2.048 MS/s). Its new decoders (HFDL channels decoded all the time, radiofax,
  SSTV, time signals, DRM tried on many emissions) made it about 40 %
  slower, on one processor core. The decoding sessions now run in
  parallel on a pool of threads (the processors less one, at most 16 per
  receiver); their results are handed on in the same order as before, so
  nothing else changes. On a synthetic busy band (make_busy_scene,
  2.048 MS/s): 30 s took 37 s before, 17 s now on 4 processors (0.3.0:
  26.6 s); the same decodes.
- Uses large processors better: up to 16 decoding threads per receiver
  (was 8); on Windows the program asks not to be put into "efficiency
  mode" (EcoQoS), which Windows 11 gives programs without a visible window
  and which keeps them on the efficiency cores of hybrid processors (Intel
  12th generation and later); the diagnostic report says whether Windows
  took it. Not tried on such a processor here.
- Less work for the same result: the HFDL and time-signal decoders mixed
  with a sine and a cosine per sample (now a rotating phasor); the feature
  measurement made new FFT plans every time (now shared); the detector
  tried every segment against every tracked emission (now only those that
  can overlap it). Same emissions and decodes on the synthetic busy band;
  its 30 s took 22.5 s before these, 20.1 s after, on the 4-processor
  development machine. Of that, 8.9 s run on one core (the spectrum and
  the detector), the rest on all of them.
- The window warns when the processing falls behind and signal is
  dropped (it said nothing before).
- When every session is taken, the undecided one tried longest (at least
  20 s) makes room for a waiting emission; before, the first emissions on
  a busy band kept the sessions for the give-up time (120 s) and later ones
  were never tried. On the synthetic band this neither helped nor hurt; a
  busy band still has more emissions than sessions (on it, broadcasters'
  sidebands take many), which costs decodes in both versions.
- New tool `make_busy_scene`: a synthetic busy band to measure that with.

Window
- The Resources window is gone; what it showed is where it is used. The
  top bar shows the load ("Load N % · M decoding": how much of real time
  the processing is busy; green, orange from 80 %, red while signal is
  dropped, replacing the separate warning), and a click on it opens the
  time per activity. What happens to each signal shows in the emissions
  table and in its details, with a button to stop processing it and a
  filter "Being processed". The settings are in Settings → Processing,
  in effect as soon as saved. (The Resources window's number fields had
  also lost what was typed into them every 2 s.)

SDRconnect headless
- SDRconnect_headless, just started, answered "Refreshing..." for the
  active radio and nothing else (a user's diagnostic report); the program
  went on as if connected, with "Refreshing..." as the radio's name, and
  nothing came. It now waits while headless looks for radios (up to 30 s,
  saying "SDRconnect is looking for receivers"), opens the radio itself
  if none is open (from valid_devices, not the IQ file player, an RSPduo's
  single-tuner entry first), logs each step, and says when it gets no
  radio. Not yet tried with the real SDRconnect_headless: that report is
  the only evidence of how it behaves. The fake SDRconnect imitates it
  (`--refreshing S`, `--no-device`).

Diagnostics
- Fixed: HFClassifier.exe's log was empty for anyone reading it while the
  program ran (a user's report had it empty; CI on Windows found the
  same), so reports lacked the current run's messages. Its messages now
  go through a pipe the program reads itself, written to the file at once
  and kept in memory (the last 2 MB) for the report.
- The version of SDRconnect's files also gives their product version
  text, since the file version reads 1.0.0.0.
- New: **diagnostic report**. One click makes one ZIP file with
  everything needed to see why the program does not work on a PC: the
  program's, Windows' and SDRconnect's versions, processor and memory, the
  settings, the connection state and processing load, where SDRconnect is
  installed, whether it runs and whether its port answers, the
  measurements `sdrc_probe` makes (on the program's own connection while
  it runs), and the logs. From Settings, the window's warning when the
  connection fails, the icon's menu, the Start menu ("HF Classifier
  diagnostic report", which works even when the window does not open), or
  `hf_classifier --report`. No recordings or log of signals; README.txt in
  it says what it contains. The window offers it for download.
- `sdrc_probe`'s measuring is now in the core library, shared with the
  report; its report file keeps the measurements under `"probe"`.
- Fixed: starting HFClassifier.exe a second time (the shortcut clicked
  again, which only opens the running one's window) emptied the running
  one's `hf_classifier.log`. The log of the run before is now kept as
  `hf_classifier.previous.log`.

Tested against the stand-in SDRconnect on Linux, and by CI on Windows (the
installed program makes a report with the stand-in answering, and the
running program is asked for one); not with a real SDRconnect.

## 0.4.0 (2026-11-15): second preview release

Still a preview. **It has not yet run against a real SDRconnect or
RSPduo**: everything below is tested on synthetic signals, on the Signal
Identification Wiki's audio samples made into IQ, and against a stand-in
for SDRconnect (`testing/`). 0.3.0 did not work with SDRconnect_headless
for one user and the cause is not known yet; this version logs what
happens (below), so a report with `hf_classifier.log` and
`sdrconnect_headless.log` from the data folder shows where it stops.

Decoding
- New: **HFDL** is decoded (ARINC 635, the aircraft data link): ground
  station squitters, uplinks and downlinks at 300 to 1800 bit/s, with the
  kind of each LPDU and the aircraft address on log-ons. Only PDUs whose
  frame check is right are reported. Channels a frequency list names are
  decoded all the time (EiBi names 124). 19 of the 21 bursts in the
  Signal Identification Wiki's five recordings decode.
- New: **radiofax** (weather fax): recognised by its lines repeating, at
  60, 90, 120 or 240 lines a minute; the picture is saved as a PNG and
  shown with the emission, straightened (the line length is measured from
  the picture) and aligned when the phasing lines were received. The four
  recordings of the Signal Identification Wiki longer than 25 s give
  their pictures.
- New: **SSTV**: Martin M1/M2, Scottie S1/S2/DX, Robot 36/72 and PD 50 to
  290, named from the picture's header or, inside a picture, from the
  timing of its sync pulses; the colour picture is saved as a PNG and
  shown with the emission. 9 of the Signal Identification Wiki's 14
  recordings give their pictures (the others are modes not decoded, one
  without its header, one with the sidebands swapped).
- A session whose emission grows beyond its channel (an SSTV header tone
  becoming a picture) starts over on the whole of it.
- New: **time signal stations** are recognised by their second pulses
  (13 of the Signal Identification Wiki's 20 recordings of ten stations),
  and the **DCF77** and **MSF** time codes decoded: a minute is reported
  only when all its parities and fixed bits are right (both of the wiki's
  recordings decode).
- New: **WSPR** in its sub-bands, per 2-minute slot like FT8: callsign,
  locator and power, reported only when every field is valid and the
  message agrees with the tones received (WSPR has no checksum). Both of
  the Signal Identification Wiki's recordings decode; synthetic slots
  down to about -25 dB.
- New: **DRM** broadcasting is recognised by its OFDM guard interval and
  its robustness mode named (not decoded); narrower OFDM with DRM's timing
  is labelled "DRM-type OFDM" (WinDRM, EasyPal; others may share it). 3 of
  the Signal Identification Wiki's 4 DRM recordings, and its three
  WinDRM-type ones.

Frequency markers and databases
- Markers above the waterfall from frequency databases, as on KiwiSDR
  sites: click one and SDRconnect is set to it (demodulator, filter,
  frequency). A *Frequencies* window: the databases loaded, each on or
  off, only what is on the air now, a search over all of them, reading the
  databases again without a restart.
- EiBi's schedule is built in (winter 2026/27, 8971 entries, with hours
  on the air).
- New: **download** button in *Frequencies*: your PC fetches KiwiSDR's
  community label list (the military and utility markers of KiwiSDR
  sites) with its categories, and EiBi's current schedule, into the
  databases folder; nothing is shipped. Only the newest EiBi schedule in
  the folder is read.
- New: **my markers**: save a signal or a point with a label, a note and
  the mode; gold markers, listed in *Frequencies*, editable and deletable.
- New: **marker categories**: KiwiSDR labels carry their category
  (Milcom, Aero, HFDL, Marine, Time, ...), named and coloured by
  KiwiSDR's own category file once downloaded; tick categories on or off
  in *Frequencies*.
- New: a marker's details list **every station on that frequency** (within
  500 Hz) from all lists, on-air ones first, with their hours.
- Fixed: a KiwiSDR list with one VHF entry was read as Hz and lost its HF
  entries; the unit is now judged from the typical value.
- *Recording tasks*: which recordings would help the program learn, the
  frequencies the loaded databases list for each system, and recording
  from the window (SigMF) with a count per task.

Resources
- New: **Resources** window: processor time by activity and by signal
  every 2 s, a Stop button per signal, and controls that apply at once
  (and are saved): signals at once, leave a signal no decoder reads after
  N s, minimum SNR, measure signals no decoder fits or not, decoder
  families on and off.
- Changed: a signal no decoder fits is measured once and then left (it
  used to keep its channel and audio for as long as it lasted); when the
  sessions are full, a decodable signal takes the place of one that is
  only measured; undecided signals are left after 120 s by default.
- Fixed: a session whose emission's width wavered restarted over and over
  when decoders it would have had were switched off.

SDRconnect
- SDRconnect headless: its own output goes to `sdrconnect_headless.log`
  and its exit code to `hf_classifier.log`, with what SDRconnect reports
  on connecting. Connected but no IQ for 5 s with no radio open: the first
  radio is selected; still nothing: the window says so ("connected, but
  no signal arrives") instead of "connected".

Installer
- Fixed: the Bulgarian texts of the installer came out as garbage on an
  English Windows. The script is UTF-8 and had no byte order mark, so
  makensis read it in the system's ANSI code page (cp1252). It has the
  mark now, the build passes `-INPUTCHARSET UTF8`, and CI checks the mark.

## 0.3.0 (2026-11-14): first preview release

A preview, to try the program and see where it stands. **It has not yet
run against a real SDRconnect or RSPduo**: everything below is tested on
synthetic signals, on the Signal Identification Wiki's audio samples made
into IQ, and against a stand-in for SDRconnect (`testing/`).

**Try it without a receiver**: *HF Classifier demo* in the Start menu
(`hf_classifier --demo`) plays a synthetic band in a loop, with every
decoded mode and signals built like military systems, into its own log.

Decoding
- NAVTEX / SITOR-B, RTTY (45.45 to 100 Bd, 85 to 1000 Hz, at the measured
  rate and shift), CW, PSK31 to PSK500 in BPSK and QPSK, ALE 2G, 3G and 4G,
  FT8 and FT4.
- New: GMDSS digital selective calling (MF/HF DSC), reported only when a
  call's error-check character is right.
- 3G and 4G ALE bursts are now found when they are isolated (a session's
  decoders also hear the 0.75 s before it started); protected bursts are
  reported as "received intact, data encrypted".

Recognition by structure (nothing of the traffic is read or shown)
- New: Akula bursts, by their published sync and end groups.
- New: 7-bit constant-weight ("4:3") codes, as used by CIS-36-50 / CIS-50-50
  (T-600), SITOR and several ARQ systems.

Classification of what is not decoded
- Every emission is measured: modulation family, tones and shift, symbol
  rate, envelope, and (new) the period at which it repeats, which tells
  STANAG 4285, 4529 and 4539, MIL-STD-188-110 and CIS BPSK 1200 apart.
- The measured parameters are compared with a catalogue of 63 modes, with
  where each number comes from; the UI lists the modes an emission is
  *consistent with*, never an identification.
- New: a trained model gives its opinion of the family (FSK, MFSK, PSK,
  multi-carrier, OOK, sweep/pulse, analogue) with a confidence, or "not
  sure"; shown apart from the measurements.
- New: frequency lists (your own, a KiwiSDR's `dx.json`, OpenWebRX
  bookmarks, CSV) in the data folder's `frequencies` folder: an emission
  on a listed frequency shows the listing, and the decoder it names is
  tried.
- Better: FSK rate and shift on real recordings (the catalogue's right
  mode for RTTY on 14 of 19 wiki samples, from 9); weak wideband modems are
  one emission instead of fragments.

Program
- Windows installer (English and Bulgarian), the program in the
  notification area, settings dialog, automatic connection to SDRconnect
  and starting it without a window, web UI in Bulgarian and English, log
  in SQLite with search and CSV/JSON export, click-to-listen in SDRconnect.

On the wiki's samples (README, *sigidwiki_bench*): 55 of 82 samples of the
decoded or recognised modes; 5 labels on 992 samples of other systems,
four of them right and one undecided. For 115 of 223 samples of catalogued
modes a right mode is among those listed (59 on 2026-11-07).

## 0.2.0 (2026-10-21)

Emission detection, the decoder host with the decoders of the SDRuno
plugins, FT8/FT4, the program with its web UI and log. Not released.

## 0.1.0 (2026-10-19)

The SDRconnect connection: WebSocket client, IQ clock, recorder, probe.
Not released.
