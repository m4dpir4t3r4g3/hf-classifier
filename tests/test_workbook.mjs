// The Excel files of the radio log and the emissions (workbookOf in
// app/ui/index.html), made by the page's own code under Node.js: the archive, its parts' XML, and that
// the cells hold what they should. Run by ctest where Node.js is found:
//   node tests/test_workbook.mjs
import fs from "node:fs";
import zlib from "node:zlib";

let failed = 0;
const check = (ok, what) => { if (!ok) { failed++; console.log("FAIL " + what); } };

const page = fs.readFileSync(new URL("../app/ui/index.html", import.meta.url), "utf8");
const from = page.indexOf("Excel workbook ----"), to = page.indexOf("// A file made here, as a download");
check(from > 0 && to > from, "the page has the workbook's code");
// (Seven pixels a character is near enough here.)
const pen = { measureText: (s) => ({ width: 7 * s.length }) };
const make = () => new Function("document", page.slice(page.indexOf("\n", from), to) + "\nreturn workbookOf;")({ createElement: () => ({ getContext: () => pen }) });

// The archive's files, by its directory; checked against their own headers.
function unzip(b) {
  const end = b.length - 22, files = {};
  check(b.readUInt32LE(end) === 0x06054b50, "the archive's end");
  let at = b.readUInt32LE(end + 16);
  for (let n = b.readUInt16LE(end + 10); n > 0; n--) {  // (each file's record)
    check(b.readUInt32LE(at) === 0x02014b50, "an entry of the directory");
    const method = b.readUInt16LE(at + 10), crc = b.readUInt32LE(at + 16), packed = b.readUInt32LE(at + 20), size = b.readUInt32LE(at + 24);
    const length = b.readUInt16LE(at + 28), head = b.readUInt32LE(at + 42), name = b.toString("utf8", at + 46, at + 46 + length);
    check(b.readUInt32LE(head) === 0x04034b50 && b.subarray(head + 4, head + 30).equals(b.subarray(at + 6, at + 32)), name + ": both headers agree");
    const raw = b.subarray(head + 30 + length, head + 30 + length + packed), data = method === 8 ? zlib.inflateRawSync(raw) : raw;
    let c = -1;
    for (const x of data) { c ^= x; for (let k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1; }
    check(data.length === size && ~c >>> 0 === crc, name + ": its size and CRC");
    files[name] = { method, text: data.toString("utf8") };
    at += 46 + length;
  }
  check(at === end, "the directory's length");
  return files;
}
// Every tag closed, no sign left that XML does not allow.
function wellFormed(name, xml) {
  const open = [];
  let rest = xml.replace(/^<\?xml [^>]*\?>\n/, "");
  check(rest !== xml, name + ": begins as XML");
  rest = rest.replace(/<(\/?)([\w:]+)((?: [\w:]+="[^"<]*")*)(\/?)>/g, (all, close, tag, attributes, empty) => {
    if (close) check(open.pop() === tag, `${name}: </${tag}>`);
    else if (!empty) open.push(tag);
    return "";
  });
  check(!open.length && !/[<>]/.test(rest) && !/&(?!amp;|lt;|gt;|quot;)/.test(xml) && !/[\x00-\x08\x0b-\x1f￾￿]/.test(xml), name + " is well formed");
}

const columns = (l) => l.map(([head, kind, max], i) => ({ head, kind, max, of: (row) => row[i] }));
const cols = columns([["Дата", "date", 90], ["Начален час (UTC)", "time", 90], ["Краен час (UTC)", "time", 90], ["Честота, kHz", "khz", 110], ["Брой", "count", 80], ["Позивна", "code", 130],
  ["Текст", "text", 480], ["Проверено", "mark", 110]]);
const rows = [
  [{ v: 46372 }, { v: 46372.25 }, { v: 46372.5 }, { v: 6494.972 }, { v: 2, look: "mine" }, { v: "007" }, { v: "=1+1 <tag> & \"q\" \u0007\u0000]]> _x0041_ \ud800 \u{1F4FB}" }, { v: "✓", look: "mine" }],
  [{ v: 46373 }, { v: 46373.25 }, { v: 46373.5 }, { v: 12579.01 }, { v: "" }, { v: "" }, { v: "RMXV ".repeat(1200).trim() }, { v: "" }],
  [{ v: 46373 }, { v: 46373.25 }, { v: 46373.5 }, { v: 5066 }, { v: "" }, { v: "" }, { v: "LSB", look: "faint" }, { v: "" }],
];
const what = { sheet: "Радиообмен", table: "RadioLog", title: "Дневник & <log>", about: "about", cut: ", cut", footer: "&Lx&Rстр. &P от &N", dateFormat: "dd\\.mm\\.yyyy", page: 5, cols, rows };
const bytes = async (w) => Buffer.from(await (await make()(w)).arrayBuffer());

const files = unzip(await bytes(what));
const parts = ["[Content_Types].xml", "_rels/.rels", "docProps/core.xml", "xl/workbook.xml", "xl/_rels/workbook.xml.rels", "xl/styles.xml", "xl/worksheets/sheet1.xml",
  "xl/worksheets/_rels/sheet1.xml.rels", "xl/tables/table1.xml"];
check(Object.keys(files).join() === parts.join(), "the parts");
for (const p of parts) { check(files[p].method === 8, p + " is compressed"); wellFormed(p, files[p].text); }

const sheet = files["xl/worksheets/sheet1.xml"].text, table = files["xl/tables/table1.xml"].text, styles = files["xl/styles.xml"].text;
const cell = (ref) => (sheet.match(new RegExp(`<c r="${ref}"[^>]*?(?:/>|>.*?</c>)`, "s")) || [""])[0];
check(/<v>46372\.25<\/v>/.test(cell("B4")) && /<v>6494\.972<\/v>/.test(cell("D4")) && /<v>2<\/v>/.test(cell("E4")), "times and numbers are numbers");
check(/t="inlineStr".*>007</.test(cell("F4")), "a callsign of digits is a text");
check(cell("G4").includes(">=1+1 &lt;tag&gt; &amp; &quot;q&quot; ]]&gt; _x005F_x0041_  \u{1F4FB}<"), "a text of any kind is whole: " + cell("G4"));
check(cell("E5") === cell("E5").replace("inlineStr", "") && cell("E5").endsWith("/>"), "an empty cell is empty");
check(cell("G5").includes("RMXV ".repeat(1200).trim()), "a long text is whole");
check(/<row r="5" ht="51" customHeight="1">/.test(sheet) && /<row r="6" ht="12.75">/.test(sheet), "a long text's row has four lines, a short one's one");
check(/>about, cut</.test(cell("A2")), "a row held at four lines is told");
check(/>about</.test(unzip(await bytes({ ...what, rows: [rows[2]] }))["xl/worksheets/sheet1.xml"].text), "where none is, nothing is");
// The table covers the rows, and its columns have the names in the head.
check(table.includes('ref="A3:H6"') && sheet.includes('<dimension ref="A1:H6"/>'), "the table's range");
const names = [...table.matchAll(/<tableColumn id="\d+" name="([^"]*)"/g)].map((m) => m[1].replace("_x000a_", "\n"));
const heads = [...sheet.match(/<row r="3".*?<\/row>/s)[0].matchAll(/<t xml:space="preserve">(.*?)<\/t>/gs)].map((m) => m[1]);
check(!/ name="[^"]*\n/.test(table), "no line break as such in a column's name (XML takes it for a space)");
check(names.join("|") === heads.join("|") && heads.length === cols.length && heads.join(" ").replace(/\n/g, " ") === cols.map((c) => c.head).join(" "), "the head and the table agree");
// Every style used is there, with the number format of its kind of cell.
const xfs = styles.match(/<cellXfs.*?<\/cellXfs>/s)[0].split("<xf ").slice(1), own = Object.fromEntries([...styles.matchAll(/<numFmt numFmtId="(\d+)" formatCode="([^"]*)"/g)].map((m) => [m[1], m[2]]));
const formatOf = (s, ref) => { const id = xfs[Number(s.match(new RegExp(`<c r="${ref}" s="(\\d+)"`))[1])].match(/numFmtId="(\d+)"/)[1]; return own[id] || id; };
check(Number(styles.match(/<cellXfs count="(\d+)"/)[1]) === xfs.length, "as many styles as it says");
check(["A4", "B4", "D4", "E4", "F4", "G4"].map((r) => formatOf(sheet, r)).join() === "dd\\.mm\\.yyyy,hh:mm,0.000,1,49,0", "the cells' formats: " + ["A4", "B4", "D4", "E4", "F4", "G4"].map((r) => formatOf(sheet, r)));
check(xfs[Number(cell("E4").match(/ s="(\d+)"/)[1])].includes('fontId="4"') && xfs[Number(cell("G6").match(/ s="(\d+)"/)[1])].includes('fontId="5"'), "what the user entered is bold, a remark grey");
const widths = [...sheet.matchAll(/<col [^>]*width="([\d.]+)"/g)].map((m) => Number(m[1]) * 7);
check(widths.length === cols.length && widths.every((w, i) => w >= 7 * cols[i].head.split(" ")[0].length && w <= Math.max(cols[i].max + 26, 200)), "the widths: " + widths);

// Many rows, written in parts, and the cells of the emissions' table.
const many = Array.from({ length: 2600 }, (_, n) => [{ v: 46373 }, { v: 46373 + n / 86400 }, { v: 46373.25 + n / 86400 }, { v: 4000 + n }, { v: 75 / 86400 }, { v: 12345.6 }, { v: -3.25 }, { v: n % 7 ? "" : "CQ " + n }]);
const big = unzip(await bytes({ ...what, table: "Emissions", page: 6, rows: many, cols: columns([["Дата", "date", 90], ["Начален час", "clock", 90], ["Краен час", "clock", 90], ["Честота, kHz", "khz", 110],
  ["Продължителност", "span", 90], ["Ширина, Hz", "whole", 80], ["Сигнал/шум, dB", "tenth", 80], ["Текст", "text", 480]]) }));
const wide = big["xl/worksheets/sheet1.xml"].text;
wellFormed("the sheet of many rows", wide);
check([...wide.matchAll(/<row r="(\d+)"/g)].every((m, i) => Number(m[1]) === i + 1) && wide.split("<row ").length === 2604, "every row once, in order");
check(wide.includes(">CQ 2597<") && big["xl/tables/table1.xml"].text.includes('name="Emissions" displayName="Emissions" ref="A3:H2603"'), "to the last");
check(["B9", "E9", "F9", "G9"].map((r) => formatOf(wide, r)).join() === "hh:mm:ss,[h]:mm:ss.0,3,0.0", "formats of times, durations, widths and dB");
const long = (await bytes({ ...what, rows: [[...rows[0].slice(0, 6), { v: "Ж".repeat(40000) }, { v: "" }]] }));
check(unzip(long)["xl/worksheets/sheet1.xml"].text.includes(">" + "Ж".repeat(32000) + " …<"), "a text longer than a cell holds is cut, and says so");

// A browser that cannot compress: the same, as it is.
const keep = globalThis.CompressionStream;
delete globalThis.CompressionStream;
const plain = unzip(await bytes(what));
globalThis.CompressionStream = keep;
check(parts.every((p) => plain[p].method === 0 && (p === "docProps/core.xml" || plain[p].text === files[p].text)), "without compression it is the same");

console.log(failed ? `${failed} failed checks` : "the radio log's Excel file: ok");
process.exit(failed ? 1 : 0);
