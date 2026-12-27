// The decoders' sentences in Bulgarian (SAID in app/ui/index.html), by the
// page's own code under Node.js: that every sentence in the decoders' sources
// is there, and that whole ones come out right, with what a station sent left
// as it is. Run by ctest where Node.js is found:
//   node tests/test_said.mjs [--list]      (--list: all the pairs, to read)
import fs from "node:fs";

let failed = 0;
const check = (ok, what) => { if (!ok) { failed++; console.log("FAIL " + what); } };
const read = (p) => fs.readFileSync(new URL("../" + p, import.meta.url), "utf8").replace(/\r\n/g, "\n");

const page = read("app/ui/index.html");
const from = page.indexOf("// ------------------------------------------- the decoders' sentences"), to = page.indexOf("// (End of the decoders' sentences.)");
check(from > 0 && to > from, "the page has the decoders' sentences");
const of = (lang) => new Function("lang", page.slice(from, to) + "\nreturn { SAID, said, saidIn, saidHolds, saidInLog, kindName };")(lang);
const bg = of("bg"), en = of("en");
if (process.argv.includes("--list")) { for (const [a, b] of bg.SAID) console.log(`${a}\t${b}`); process.exit(0); }

// The pairs: none twice, the same numbers on both sides.
const seen = new Set();
for (const [a, b] of bg.SAID) {
  check(!seen.has(a), "twice: " + a);
  seen.add(a);
  const n = (a.match(/\{n\}/g) || []).length;
  check((b.match(/\{\d\}/g) || []).sort().join() === Array.from({ length: n }, (_, i) => `{${i + 1}}`).join(), "its numbers: " + a);
}

// Every text of two words or more in the sources that word sentences: what is
// left of it between its numbers and names must be in SAID.
const SOURCES = ["core/src/dsc.cpp", "core/src/hfdl.cpp", "core/src/timesig.cpp", "core/src/akula.cpp", "core/src/constant_weight.cpp", "core/src/serial_modem.cpp",
  "core/src/stanag4285.cpp", "core/src/interference.cpp", "core/src/wide_signal.cpp", "core/src/decoder_host.cpp",
  "decoders/navtex/src/ale2g.cpp", "decoders/navtex/src/ale_pdu.cpp", "decoders/navtex/src/ale_psk.cpp"];
// (No sentence of a signal: names of kinds, places, and messages to the console.)
const NOT_SAID = new Set(["Wideband data", "Serial modem", "San Francisco, California", "Molokai, Hawaii", "Reykjavik, Iceland", "Riverhead, New York", "Auckland, New Zealand", "Hat Yai, Thailand",
  "Shannon, Ireland", "Johannesburg, South Africa", "Barrow, Alaska", "Muan, South Korea", "Albrook, Panama", "Santa Cruz, Bolivia", "Krasnoyarsk, Russia", "Al Muharraq, Bahrain",
  "Agana, Guam", "Canarias, Spain", "4:3 code %lf/%lf", "4:3 code %.4g/%.0f", "4:3 code %g/%.0f", "Time signal", "locks, waiting", "channels of signals", "measuring signals no decoder fits",
  "measuring signals"]);
// (Those whose %s is a word or a number the phrase needs.)
const FILLED = { "squitter of %s": ["ground station 7", "§"], "%s recognised by %s": ["STANAG", "§"], "sweeps %s through": ["up"], "that sweep %s through": ["down"], "a comb every %s (": ["4000 Hz", "§"], "%s  priority %s": ["§", "§", "high"] };
// Parts of one phrase that the source puts together.
const PIECES = new Set(["in about", "SSB, sideband not clear", "{n}G burst with BW{n}'s preamble but",
  "Walsh symbols of data (a BW{n} has {n}): a STANAG {n} waveform whose coding is not public, not decoded",
  "burst with Akula's sync and end groups", "six-bit words between them", "of the groups wrong",
  "Hz: the amateur WinDRM and EasyPal (digital pictures and files) use it, other systems may too; content not decoded"]);
// A sentence with every phrase that is known taken out, and what may stay.
const LEFT = /\b(?:Hz|kHz|MHz|Bd|bps|bit\/s|ms|UTC|USB|LSB|AM|SSB|FSK|BPSK|QPSK|PSK|OFDM|DRM|DCF77|MSF|CEST|CET|BST|IOC|SSTV|STANAG|MIL-STD-188-110A|MIL-STD-188-141A|Akula|LPDU|ID|SITOR|CMD|LQA|SINAD|BER|MP|dB|SNR|EC|Tx|Rx|AMD|DLS|kbps|CRC|DBM|DTM|PDU|ALE|WALE|TIS|TWAS|THRU|DATA|REP|FROM|TO)\b/g;
let texts = 0;
for (const file of SOURCES) {
  // (Texts one after the other are one; comments are none.)
  const code = read(file).split("\n").map((l) => l.replace(/^((?:[^"\/]|"(?:[^"\\]|\\.)*"|\/(?!\/))*)\/\/.*$/, "$1")).join("\n").replace(/^#include.*$/gm, "").replace(/(?<=[^\\'])"\s*\n\s*"/g, "");
  for (const m of code.matchAll(/(?<!')"((?:[^"\\\n]|\\.)*)"/g)) {
    const raw = m[1].replace(/\\"/g, '"');
    const line = code.slice(code.lastIndexOf("\n", m.index) + 1, m.index);
    if (/printf\(stderr|std::printf|getenv|jsonField|\.key\(|kDebug/.test(line)) continue;
    const words = (Object.entries(FILLED).find(([k]) => raw.includes(k)) || [])[1]?.slice() || [];
    const plain = raw.replace(/%%/g, "%").replace(/%[-+0-9.]*l*[a-zA-Z]/g, (f) => (f === "%s" ? words.shift() ?? "§" : "1"));
    if (!/[a-z]{3,}[ ,]+(?:[a-z]+|1)|(?:1|[a-z]+) [a-z]{3,}/.test(plain) || NOT_SAID.has(raw)) continue;
    texts++;
    const bare = plain.replace(/\d+(?:\.\d+)?/g, "{n}").trim().replace(/^[;:,()\s]+|[;:,()\s]+$/g, "");
    // (What follows such words in every sentence.)
    const before = file.endsWith("ale2g.cpp") && /^[A-Z]/.test(raw) && !raw.startsWith("CMD") ? "CMD " : raw.startsWith("its ") ? "recognised by " : "";
    const rest = bg.saidIn(before + plain).replace(/"[^"]*"?/g, "").replace(LEFT, "").replace(/\b(?:LE|TM|LSU|TOD|Fill)_\w+|\[picture\]|\(squitter\)/g, "").match(/[A-Za-z]*[a-z]{3,}/g);
    if (rest && PIECES.has(bare)) continue;
    check(!rest, `${file}: "${raw}" has no Bulgarian${rest ? ` (${rest.join(" ")})` : ""}`);
  }
}
check(texts > 90, `the sources' texts are found (${texts})`);

// Whole sentences, as the decoders give them.
const says = [
  ["STANAG 4285", "STANAG 4285 recognised by its 80-symbol synchronisation sequence, every 106.7 ms (2400 Bd): score 1712 (1610 times the median alignment's), carrier +7 Hz from the emission's centre; the traffic is not decoded",
    "STANAG 4285 е разпознат по синхронизиращата си поредица от 80 символа, повтаряна на 106,7 ms (2400 Bd): оценка 1712 (1610 пъти над обичайната при случайно съвпадение), носещата е на +7 Hz от центъра на излъчването; обменът не се декодира"],
  ["STANAG 4285", "STANAG 4285's data mode, found by decoding it: 1200 bps, long interleave (its code words agree with 95 % of the bits received, 11 points more than by chance; the next mode, 2); the traffic is not shown",
    "Режимът на данните на STANAG 4285, намерен чрез декодиране: 1200 bps, дълго преплитане (кодовите му думи съвпадат с 95 % от приетите битове, с 11 пункта повече от случайното; следващият режим – с 2); обменът не се показва"],
  ["MIL-STD-188-110A", "MIL-STD-188-110A recognised by its probes: 16 known symbols after every 32 data symbols (2400 Bd; 2400 or 4800 bps): score 330 (312 times the median alignment's), carrier -6 Hz from the emission's centre; its preamble: 2400 bps, short interleave, or none (D1 6, D2 4; 3 segments, counted down 2 to 0); the traffic is not decoded",
    "MIL-STD-188-110A е разпознат по пробните си поредици: 16 известни символа след всеки 32 символа с данни (2400 Bd; 2400 или 4800 bps): оценка 330 (312 пъти над обичайната при случайно съвпадение), носещата е на -6 Hz от центъра на излъчването; преамбюлата му: 2400 bps, късо преплитане или без преплитане (D1 6, D2 4; 3 сегмента, отброени от 2 до 0); обменът не се декодира"],
  ["F1B", "F1B 45.45 Bd, shift 170 Hz: a telegraph, its two tones keyed in turn; sending, content not read", "F1B 45,45 Bd, отместване 170 Hz: телетип, двата му тона се редуват; предава, съдържанието не е прочетено"],
  ["Akula", "burst with Akula's sync and end groups, 155 six-bit words between them (1 bit of the groups wrong); content encrypted, not shown",
    "пакет с групите на Akula за синхронизация и за край, с 155 шестбитови думи между тях (1 сгрешен бит в групите); съдържанието е шифровано и не се показва"],
  ["DSC", "selective call to 230145000, safety from 002191000, test, no information; acknowledgement", "избирателно повикване до 230145000, безопасност от 002191000, проба, без информация; потвърждение"],
  ["DSC", "distress alert from 230145000: man overboard, position 52 30 N 003 15 E at 1234 UTC", "сигнал за бедствие от 230145000: човек зад борда, координати 52 30 N 003 15 E в 1234 UTC"],
  ["DSC", "all ships call, urgency from 002191000, J3E telephony, no information, receive 2182.0 kHz, transmit 2182.0 kHz", "повикване до всички кораби, спешност от 002191000, телефония J3E, без информация, приемане 2182,0 kHz, предаване 2182,0 kHz"],
  ["HFDL", "aircraft ID 98 to ground station 7 (Shannon, Ireland): log-on request, aircraft address 4CA1F3 (1200 bit/s)", "самолет с ID 98 до наземна станция 7 (Shannon, Ireland): заявка за вписване, адрес на самолета 4CA1F3 (1200 bit/s)"],
  ["HFDL", "squitter of ground station 7 (Shannon, Ireland), UTC synchronised, frame 903 slot 10 (300 bit/s)", "служебно съобщение (squitter) на наземна станция 7 (Shannon, Ireland), синхронизирана по UTC, рамка 903, слот 10 (300 bit/s)"],
  ["Radar", "over-the-horizon radar: pulses that sweep down through 5 kHz in 3.5 ms, 100 a second", "задхоризонтен радар: импулси със свип надолу през 5 kHz за 3,5 ms, 100 в секунда"],
  ["Voice", "Voice (LSB): dial 3682.20 kHz, where its harmonics meet (R3E: a reduced carrier on the dial); listen in LSB", "Говор (LSB): везна 3682,20 kHz, където се събират хармониците му (R3E: намалена носеща на везната); слушайте на LSB"],
  ["Interference", "a line of a comb every 3999.994 Hz (its harmonics), 32 of its lines seen since 2026-12-01: interference near the receiver, most likely",
    "линия от поредица през 3999,994 Hz (хармоници), 32 нейни линии, видени от 2026-12-01: най-вероятно смущение близо до приемника"],
  ["SSTV", "[picture sstv_2026-12-26T19-08-24_14101.1kHz.png] Robot 36, 320 x 240", "[picture sstv_2026-12-26T19-08-24_14101.1kHz.png] Robot 36, 320 x 240"],
  ["FAX", "[picture fax_a_8.4kHz.png] 800 lines at 120 a minute, IOC 576", "[picture fax_a_8.4kHz.png] 800 реда, 120 в минута, IOC 576"],
  ["TIME", "DCF77 time code: 2026-12-26 (Saturday) 12:34 CET", "Код за време на DCF77: 2026-12-26 (събота) 12:34 CET"],
  ["ALE 2G", "TWAS XYZ  (sounding)", "TWAS XYZ  (сондиране)"],
  ["ALE 4G", 'Text message "test data from here" (incomplete)', 'Текстово съобщение "test data from here" (непълно)'],
  ["ALE 3G", "LE_Call  to member 5  from 3/5  analog voice circuit", "LE_Call  до участник 5  от 3/5  аналогова гласова връзка"],
];
for (const [decoder, text, want] of says) {
  const got = bg.said(text, decoder);
  check(got === want, `${decoder}\n  got  ${got}\n  want ${want}`);
  check(en.said(text, decoder) === text, "in English as it is: " + text.slice(0, 60));
}
// Several of an emission's together, and what stations sent.
const two = "CQ CQ DE DL1ABC " + says[3][1] + " 599 73";
check(bg.said(two) === "CQ CQ DE DL1ABC " + says[3][2] + " 599 73", "a sentence among a station's text: " + bg.said(two));
check(bg.said(says[5][1] + " \u00d73\n" + says[6][1], "DSC") === says[5][2] + " \u00d73\n" + says[6][2], "lines of the radio log");
for (const [d, s] of [["PSK31", "all ships call, a test from the control"], ["Transcript", "[en, USB] Voice (USB) is a test"], ["CW", "position update"], ["", "hello test data from the link"]])
  check(bg.said(s, d) === s, "left as it was sent: " + s);
// Looking for words in either language.
check(bg.saidHolds(says[6][1], "зад борда", "DSC") && bg.saidHolds(says[6][1], "Overboard", "DSC") && !bg.saidHolds(says[6][1], "пожар", "DSC"), "found as shown and as kept");
check(bg.saidInLog("Борда").split("\n").includes("man overboard") && bg.saidInLog("overboard") === "" && en.saidInLog("борда") === "" && bg.saidInLog("бо") === "", "the log's words for Bulgarian ones");
check(bg.kindName("Voice") === "Говор" && bg.kindName("Voice USB") === "Говор USB" && bg.kindName("4:3 code 50/250") === "Код 4:3 50/250" && bg.kindName("CW") === "CW" && en.kindName("Voice") === "Voice", "the kinds' names");

console.log(failed ? `${failed} failed` : `the decoders' sentences in Bulgarian: ok (${bg.SAID.length} phrases, ${texts} texts of the sources)`);
process.exit(failed ? 1 : 0);
