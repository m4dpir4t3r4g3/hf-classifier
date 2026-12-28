// What the window's page keeps while it is left open for days, and its close
// view when the program does not answer, by the page's own code under
// Node.js. Run by ctest where Node.js is found:
//   node tests/test_page.mjs
import fs from "node:fs";

let failed = 0;
const check = (ok, what) => { if (!ok) { failed++; console.log("FAIL " + what); } };
const page = fs.readFileSync(new URL("../app/ui/index.html", import.meta.url), "utf8").replace(/\r\n/g, "\n");
// A function (or a line) of the page, by how it begins.
const cut = (start, end) => {
  const a = page.indexOf(start), z = page.indexOf(end, a);
  check(a > 0 && z > a, "the page has: " + start);
  return page.slice(a, z + end.length);
};
const fn = (name) => cut(`\nfunction ${name}(`, "\n}\n");

// ---- A signal's text: the latest part of a very long one.
{
  const moreText = new Function(cut("const TEXT_MOST", ";\n") + fn("moreText") + "return moreText;")();
  check(moreText("", "CQ") === "CQ" && moreText("CQ", "DE") === "CQ DE", "short texts are joined");
  let text = "", most = 0;
  for (let i = 0; i < 20000; i++) { text = moreText(text, "line " + i); most = Math.max(most, text.length); }
  check(most <= 80000, "a text stays under 80000 characters: " + most);
  check(text.length > 50000 && text.endsWith("line 19998 line 19999") && /^… (line )?\d+ line /.test(text), "it ends with the latest, cut between words: " + text.slice(0, 30));
  check(moreText("", "x".repeat(100000)).length === 60002, "one long word is cut too");
}

// ---- The translations kept: by how much they hold.
{
  const a = page.indexOf("// ------------------------------------------- the decoders' sentences"), z = page.indexOf("// (End of the decoders' sentences.)");
  const p = new Function("lang", page.slice(a, z) + "\nreturn { said, saidKept, size: () => saidKeptSize };")("bg");
  const long = "squitter of ground station 7 ".repeat(5000);
  for (let i = 0; i < 100; i++) p.said(long + i);
  const real = [...p.saidKept].reduce((s, [k, v]) => s + k.length + v.length, 0);
  check(real <= 8e6 && real === p.size() && p.saidKept.size > 5, `long texts: ${p.saidKept.size} kept, ${real} characters`);
  for (let i = 0; i < 6000; i++) p.said("squitter " + i);
  check(p.saidKept.size <= 4000, "short texts: " + p.saidKept.size);
  check(p.said("squitter 5999") === p.saidKept.get("squitter 5999"), "the latest is kept");
}

// ---- The log that cannot be written: said by the load chip and its panel.
{
  const make = new Function("state", "els", "const $ = (id) => els[id] || (els[id] = {}), t = (k, ...a) => k + (a.length ? `(${a})` : ''), esc = (s) => s.replace(/</g, '&lt;'), fmtInt = String, fmtNum = String, actName = String, closeLoadPanel = () => {};\n" +
    cut("const logError = ", ";  //") + "\n" + cut("const lagging = ", ";\n") + fn("renderLoad") + fn("renderLoadPanel") + "return () => { renderLoad(); renderLoadPanel(); };");
  const u = (log_error) => ({ rx: 0, busy: 5, cpu: 5, items: [], counts: { decoding: 0, trying: 0, measuring: 0 }, left: { given_up: 0, ignored: 0, measured: 0 }, log_error });
  const state = { usage: { 0: u("") }, lag: {} }, els = { loadPanel: { hidden: true } };
  const draw = make(state, els);
  draw();
  check(els.loadChip.className.endsWith(" ok") && !els.loadPanel.innerHTML.includes("logError"), "a log that is written is not mentioned");
  state.usage[1] = u("disk is <full>");
  draw();
  check(els.loadChip.className.endsWith(" bad") && els.loadChip.title === "logErrorTitle" && els.loadPanel.innerHTML.includes("logErrorText(disk is &lt;full>)"), "a log that cannot be written is");
}

// ---- A lock's box: its lines, whatever the paragraphs.
class Node_ {
  constructor(text = "") { this.childNodes = []; this.className = ""; this.textContent = text; }
  get firstChild() { return this.childNodes[0] || null; }
  appendChild(n) { this.childNodes.push(n); return n; }
  removeChild(n) { const i = this.childNodes.indexOf(n); if (i < 0) throw new Error("not a child"); this.childNodes.splice(i, 1); }
  querySelector() { return null; }
  set innerHTML(h) { this.html = h; if (h.includes('class="time"')) this.childNodes = [new Node_(), new Node_(" ")]; }
}
{
  const make = new Function("document", "fmtDateTime", "fmtTime", "textHtml", "renderLockHead", "t",
    fn("lockItems") + fn("appendLockText") + "return lockItems;");
  const lockItems = make({ createElement: () => new Node_(), createTextNode: (s) => new Node_(s) },
    (u) => new Date(u * 1000).toISOString(), (u) => String(u), (s) => s, () => {}, (s) => s);
  const box = () => ({ box: new Node_(), seen: new Map(), lines: [], pending: [], loaded: true, para: null, lastUtc: 0, lastDay: "", lock: { decoder: "HFDL" } });
  const spans = (b) => b.box.childNodes.filter((p) => p.className !== "day").reduce((s, p) => s + p.childNodes.filter((n) => n.html).length, 0);
  // One transmission without a pause, days long.
  let b = box();
  for (let i = 0; i < 10000; i++) lockItems(b, [{ utc: 1.8e9 + i * 30, text: "line " + i }], false);
  check(spans(b) === 3000 && b.lines.length === 3000, "without a pause: " + spans(b) + " lines");
  check(b.seen.size <= 6000, "texts remembered: " + b.seen.size);
  check(b.para.childNodes.at(-2).html === "line 9999", "the latest is there");
  // Transmissions with pauses, each a paragraph.
  b = box();
  for (let i = 0; i < 5000; i++) lockItems(b, [{ utc: 1.8e9 + i * 120, text: "call " + i }], false);
  check(spans(b) === 3000 && b.box.childNodes.filter((p) => p.className === "day").length <= 6, "with pauses: " + spans(b) + " lines, " + b.box.childNodes.length + " nodes");
  check(b.box.firstChild.className === "day", "the first day's date stays on top");
  // The same line again within a second is a resend; later it is new.
  b = box();
  lockItems(b, [{ utc: 100, text: "CQ" }, { utc: 100.5, text: "CQ" }, { utc: 103, text: "CQ" }], false);
  check(spans(b) === 2, "a resend is left out: " + spans(b));
}

// ---- The close view: a request that is never answered.
{
  let clock = 1000, calls = [], taken = 0;
  const zoom = { rx: 0, centre: 8e6, span: 4000, last: 0, busy: 0, abort: null, asked: 0 };
  const load = new Function("zoom", "document", "performance", "fetch", "zoomTake", fn("zoomLoad") + "return zoomLoad;")(
    zoom, { querySelector: () => ({}), hidden: false }, { now: () => clock },
    (url, o) => new Promise((yes, no) => { calls.push({ yes, signal: o.signal }); o.signal.addEventListener("abort", () => no(new Error("aborted"))); }), () => taken++);
  const settle = () => new Promise((r) => setTimeout(r, 0));
  const answer = { ok: true, arrayBuffer: () => Promise.resolve(new ArrayBuffer(24)) };
  load(); load();
  check(calls.length === 1, "one request at a time");
  clock += 4000; load();
  check(calls.length === 1, "it is waited for");
  clock += 1500; load(); await settle();
  check(calls.length === 2 && calls[0].signal.aborted && zoom.busy === clock, "given up after 5 s, and asked again");
  calls[0].yes(answer); await settle();
  check(taken === 0, "the late answer is not taken");
  calls[1].yes(answer); await settle();
  check(taken === 1 && zoom.busy === 0, "the new one is");
  load();
  check(calls.length === 3, "and it goes on");
}

console.log(failed ? `${failed} failed` : "page: ok");
process.exit(failed ? 1 : 0);
