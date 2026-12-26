"""hfc_eval.py: measures what hf_classifier makes of a set of recordings, and
whether a change made it better or worse.

  python tools/eval/hfc_eval.py run --bin BUILD\\Release --out OUT [--set NAME | --match GLOB ...] [-j 2]
      plays each recording at full speed into OUT\\<recording>.db (and .log)
  python tools/eval/hfc_eval.py report OUT [--detail]
      the measures per recording and in all (see README.md)
  python tools/eval/hfc_eval.py compare BEFORE AFTER
      what changed between two runs; exits 1 when something got worse
  python tools/eval/hfc_eval.py figures RUN [RUN ...] [--md FILE]
      how often the family and mode are named right, from the measurements
      alone, on emissions whose mode is known (a self-checking decode, or a
      label)

Recordings are taken from the repository's recordings folder (or --recordings),
labels from its labels subfolder (or --labels): recordings\\labels\\<name>.json,
see README.md. Neither is ever in the repository. Standard library only.
"""
import argparse
import concurrent.futures
import datetime
import difflib
import fnmatch
import glob
import json
import os
import pathlib
import re
import shutil
import sqlite3
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
DEFAULT_RECORDINGS = os.path.join(REPO, 'recordings')

WIDE_HZ = 1500.0         # an emission at least this wide is "wide" (a modem, voice)
CHAIN_GAP_S = 10.0       # pieces closer than this in time, on the same band, are one chain
MIN_PIECE_S = 0.5        # shorter emissions are not counted as pieces of a labelled one


# ---------------------------------------------------------------- recordings

def recording_names(rec_dir, patterns):
    names = []
    for pat in patterns:
        hits = sorted(glob.glob(os.path.join(rec_dir, pat + '.sigmf-meta')))
        for h in hits:
            rel = os.path.relpath(h, rec_dir)[:-len('.sigmf-meta')].replace('\\', '/')
            if rel not in names:
                names.append(rel)
    return names


def load_sets():
    with open(os.path.join(HERE, 'sets.json'), encoding='utf-8') as f:
        return json.load(f)['sets']


def recording_start(rec_dir, name):
    """UTC (s) of the recording's first sample, from its SigMF capture."""
    with open(os.path.join(rec_dir, name + '.sigmf-meta'), encoding='utf-8') as f:
        meta = json.load(f)
    dt = meta['captures'][0].get('core:datetime')
    if not dt:
        return None
    dt = dt.replace('Z', '+00:00')
    return datetime.datetime.fromisoformat(dt).timestamp()


def safe(name):
    return name.replace('/', '__')


# ---------------------------------------------------------------- run

def git_state():
    try:
        rev = subprocess.run(['git', '-C', REPO, 'rev-parse', '--short', 'HEAD'], capture_output=True, text=True).stdout.strip()
        dirty = subprocess.run(['git', '-C', REPO, 'status', '--porcelain', '--untracked-files=no'], capture_output=True, text=True).stdout.strip()
        return rev + (' (with changes)' if dirty else '')
    except OSError:
        return ''


def run_one(exe, rec_dir, name, out, settings):
    base = os.path.join(out, safe(name))
    for ext in ('.db', '.db-wal', '.db-shm', '.log'):
        if os.path.exists(base + ext):
            os.remove(base + ext)
    scratch = os.path.join(out, '_recordings')
    os.makedirs(scratch, exist_ok=True)
    cmd = [exe, '--play', os.path.join(rec_dir, name + '.sigmf-meta'), '--speed', '0', '--exit',
           '--recordings', scratch, '--db', base + '.db', '--settings', settings,
           '--http', '0', '--no-open', '--no-headless']
    t0 = time.time()
    with open(base + '.log', 'w', encoding='utf-8', errors='replace') as log:
        try:
            p = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=3600)
            code = p.returncode
        except subprocess.TimeoutExpired:
            code = 'timeout'
    with open(base + '.log', 'a', encoding='utf-8') as log:
        log.write('\nhfc_eval: exit code %s\n' % code)
    return name, code, time.time() - t0


def cmd_run(a):
    rec_dir = a.recordings
    sets = load_sets()
    patterns = list(a.match or [])
    for s in a.set or []:
        if s not in sets:
            sys.exit('no set "%s"; sets: %s' % (s, ', '.join(sorted(sets))))
        patterns += sets[s]['recordings']
    if not patterns:
        sys.exit('give --set or --match')
    names = recording_names(rec_dir, patterns)
    if not names:
        sys.exit('no recordings match in ' + rec_dir)
    exe = a.bin
    if os.path.isdir(exe):
        exe = os.path.join(exe, 'hf_classifier.exe' if os.name == 'nt' else 'hf_classifier')
    if not os.path.exists(exe):
        sys.exit('no program at ' + exe)
    os.makedirs(a.out, exist_ok=True)
    settings = os.path.join(a.out, 'settings.json')
    shutil.copyfile(a.settings or os.path.join(HERE, 'settings.json'), settings)
    info = dict(bin=os.path.abspath(exe), built=time.ctime(os.path.getmtime(exe)), git=git_state(),
                started=time.ctime(), recordings=names, sets=a.set or [], match=a.match or [])
    with open(os.path.join(a.out, 'run.json'), 'w', encoding='utf-8') as f:
        json.dump(info, f, indent=2)
    print('%d recordings, %d at a time, into %s' % (len(names), a.jobs, a.out))
    t0 = time.time()
    failed = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
        futs = [pool.submit(run_one, exe, rec_dir, n, a.out, settings) for n in names]
        for fu in concurrent.futures.as_completed(futs):
            name, code, secs = fu.result()
            print('  %-60s %6.1f s%s' % (name, secs, '' if code == 0 else '  FAILED (%s)' % code), flush=True)
            if code != 0:
                failed.append(name)
    print('done in %.0f s%s' % (time.time() - t0, '; failed: ' + ', '.join(failed) if failed else ''))
    return 1 if failed else 0


# ---------------------------------------------------------------- measures

def load_db(path):
    c = sqlite3.connect(pathlib.Path(os.path.abspath(path)).as_uri() + '?mode=ro', uri=True)  # (never creates one)
    cols = {r[1] for r in c.execute('pragma table_info(emissions)')}
    merged = 'merged_into' if 'merged_into' in cols else '0'  # (schema 4 on)
    em = [dict(zip(('id', 'start', 'end', 'lo', 'hi', 'centre', 'peak', 'mean', 'duty', 'label', 'features', 'merged'), r))
          for r in c.execute('select emission_id, start_utc, end_utc, lo_hz, hi_hz, centre_hz, peak_snr_db, '
                             'mean_snr_db, duty, label, features, %s from emissions' % merged)]
    dec = [dict(zip(('emission', 'utc', 'decoder', 'freq', 'text', 'first'), r))
           for r in c.execute('select emission_id, utc, decoder, freq_hz, text, first from decodes order by utc')]
    c.close()
    for e in em:
        try:
            e['f'] = json.loads(e['features']) if e['features'] else {}
        except ValueError:
            e['f'] = {}
    return em, dec


def overlap(a0, a1, b0, b1):
    return max(0.0, min(a1, b1) - max(a0, b0))


def chains(ems):
    """Groups emissions into chains: same band (overlapping by half the
    narrower one), each starting within CHAIN_GAP_S of the chain's end."""
    out = []
    for e in sorted(ems, key=lambda x: x['start']):
        bw = max(1.0, e['hi'] - e['lo'])
        for ch in out:
            if e['start'] - ch['end'] > CHAIN_GAP_S:
                continue
            cbw = max(1.0, ch['hi'] - ch['lo'])
            if overlap(e['lo'], e['hi'], ch['lo'], ch['hi']) >= 0.5 * min(bw, cbw):
                ch['n'] += 1
                ch['end'] = max(ch['end'], e['end'])
                ch['lo'] = min(ch['lo'], e['lo'])
                ch['hi'] = max(ch['hi'], e['hi'])
                break
        else:
            out.append(dict(start=e['start'], end=e['end'], lo=e['lo'], hi=e['hi'], n=1))
    return out


def processing(log_path):
    """Seconds of processing and of IQ, from the log's summary line, and
    whether the run finished (the playback's last line is there: a run cut
    short, by a crash or for want of memory, leaves a database that looks
    like a poor result)."""
    if not os.path.exists(log_path):
        return None, None, False
    with open(log_path, encoding='utf-8', errors='replace') as f:
        text = f.read()
    finished = 'playback done' in text
    m = re.findall(r'([0-9.]+) s of processing for ([0-9.]+) s of IQ', text)
    if not m:
        return None, None, finished
    return sum(float(x[0]) for x in m), sum(float(x[1]) for x in m), finished


def labels_for(labels_dir, name):
    p = os.path.join(labels_dir, safe(name) + '.json')
    if not os.path.exists(p):
        return None
    with open(p, encoding='utf-8') as f:
        return json.load(f).get('items', [])


def expected(e, decs_by_em, exp):
    """Whether emission e is what the label expects: a decoder, a word in its
    label, or a modulation and symbol rate."""
    if not exp:
        return None
    words = [w.lower() for w in exp.get('label', [])]
    decoders = [d.lower() for d in exp.get('decoder', [])]
    if words and any(w in (e['label'] or '').lower() for w in words):
        return True
    if decoders and any(d['decoder'].lower() in decoders for d in decs_by_em.get(e['id'], [])):
        return True
    mod = exp.get('modulation')
    if mod and e['f'].get('modulation') == mod:
        baud = exp.get('baud')
        if not baud:
            return True
        r = e['f'].get('symbol_rate') or 0
        if r and abs(r - baud) <= 0.03 * baud:
            return True
    return False


# What a decoder's reading says about the emission it read: the modulation
# and parameters the feature meter should have measured on it, and the
# catalogue's name for it. (FT8, FT4, voice, time signals and DRM are left
# out: their emissions are not measured, or have no such parameters.)
DECODER_TRUTH = {
    'HFDL': dict(modulation='PSK', baud=1800, frame_ms=25.0, mode='HFDL'),
    'ALE 3G': dict(modulation='PSK', baud=2400, mode='ALE 3G / 4G (WALE)'),
    'ALE 2G': dict(modulation='MFSK', baud=125, spacing=250, mode='ALE 2G'),
    'SITOR-B': dict(modulation='FSK', baud=100, spacing=170, mode='NAVTEX / SITOR-B'),
    'DSC': dict(modulation='FSK', baud=100, spacing=170, mode='DSC-HF'),
    '4:3 code': dict(modulation='FSK'),
    'PSK31': dict(modulation='PSK', baud=31.25, mode='PSK31'),
    'PSK63': dict(modulation='PSK', baud=62.5, mode='PSK63'),
    'QPSK31': dict(modulation='PSK', baud=31.25, mode='QPSK31'),
    'QPSK63': dict(modulation='PSK', baud=62.5, mode='QPSK63'),
    'CW': dict(modulation='OOK', mode='CW'),
    # Recognised by their known symbols (core/include/hfc/serial_modem.hpp).
    'STANAG 4285': dict(modulation='PSK', baud=2400, frame_ms=106.67, mode='STANAG 4285'),
    'MIL-STD-188-110A': dict(modulation='PSK', baud=2400, mode='MIL-STD-188-110 serial / STANAG 4415'),
}


def near(v, want, tol):
    return bool(v) and want and abs(v - want) <= tol * want


def score_measurements(em, by_em, items, t0):
    """The feature meter's measurements on emissions whose mode is known: a
    decoder read them (DECODER_TRUTH), or they cover at least half the band
    of a label that says what to expect. Per kind: n, and how many had the
    right modulation, rate (3 %), a wrong rate, the right frame (2 %), the
    right tone spacing (6 %), the mode among the consistent ones, and (from
    phase 4's probabilities) the mode first and likelier than none."""
    out = {}

    def add(kind, truth, f):
        if not f or 'modulation' not in f:
            return
        k = out.setdefault(kind, dict(n=0, mod=0, rate=0, wrong=0, frame=0, frame_other=0, spacing=0, listed=0, first=0,
                                      n_rate=0, n_frame=0, n_spacing=0, n_listed=0, n_first=0))
        k['n'] += 1
        k['mod'] += f.get('modulation') == truth['modulation']
        r = f.get('symbol_rate') or 0
        if truth.get('baud'):
            k['n_rate'] += 1
            k['rate'] += near(r, truth['baud'], 0.03)
            k['wrong'] += bool(r) and not near(r, truth['baud'], 0.03)
        if truth.get('frame_ms'):
            k['n_frame'] += 1
            fr = f.get('frame_ms') or 0
            k['frame'] += near(fr, truth['frame_ms'], 0.02)
            k['frame_other'] += bool(fr) and not near(fr, truth['frame_ms'], 0.02)
        if truth.get('spacing'):
            k['n_spacing'] += 1
            k['spacing'] += near(f.get('spacing_hz') or 0, truth['spacing'], 0.06)
        if truth.get('mode'):
            k['n_listed'] += 1
            k['listed'] += any(c.get('mode') == truth['mode'] for c in f.get('consistent', []))
            cons = f.get('consistent', [])
            if cons and 'p' in cons[0]:
                k['n_first'] += 1
                k['first'] += cons[0].get('mode') == truth['mode'] and cons[0]['p'] > (f.get('none_p') or 0)

    for e in em:
        for d in by_em.get(e['id'], []):
            if d['decoder'] in DECODER_TRUTH:
                add(d['decoder'], DECODER_TRUTH[d['decoder']], e['f'])
                break
    for it in items or []:
        exp = it.get('expect') or {}
        if not exp.get('modulation'):
            continue
        truth = dict(modulation=exp['modulation'], baud=exp.get('baud'), frame_ms=exp.get('frame_ms'),
                     spacing=exp.get('spacing_hz'), mode=exp.get('mode'))
        lo, hi = float(it['lo_hz']), float(it['hi_hz'])
        s, e_ = float(it['start_s']), float(it['end_s'])
        for e in em:
            if overlap(e['start'] - t0, e['end'] - t0, s, e_) <= 0 or by_em.get(e['id']):
                continue
            if overlap(e['lo'], e['hi'], lo, hi) >= 0.5 * (hi - lo):
                add('label ' + it.get('class', '?'), truth, e['f'])
    return out


def measure(out_dir, name, rec_dir, labels_dir):
    db = os.path.join(out_dir, safe(name) + '.db')
    em, dec = load_db(db)
    m = {}
    m['emissions'] = len(em)
    m['long'] = sum(1 for e in em if e['end'] - e['start'] >= 5 and e['peak'] >= 10)
    m['long_unread'] = sum(1 for e in em if e['end'] - e['start'] >= 5 and e['peak'] >= 10 and not e['label'])
    m['labelled'] = sum(1 for e in em if e['label'])
    m['carrier'] = sum(1 for e in em if e['f'].get('modulation') == 'carrier')
    m['with_rate'] = sum(1 for e in em if (e['f'].get('symbol_rate') or 0) > 0)
    wide = [e for e in em if e['hi'] - e['lo'] >= WIDE_HZ]
    m['wide'] = len(wide)
    m['wide_chains'] = len(chains(wide))
    m['chains'] = len(chains(em))
    mods = {}
    for e in em:
        k = e['f'].get('modulation') or ('-' if e['f'] else 'not measured')
        mods[k] = mods.get(k, 0) + 1
    m['modulation'] = mods
    decoders = {}
    for d in dec:
        decoders[d['decoder']] = decoders.get(d['decoder'], 0) + 1
    m['decodes'] = decoders
    m['cw_chars'] = sum(len(d['text'] or '') for d in dec if d['decoder'] == 'CW')
    m['voice'] = decoders.get('Voice', 0)
    m['processing_s'], m['iq_s'], m['finished'] = processing(os.path.join(out_dir, safe(name) + '.log'))
    items = labels_for(labels_dir, name)
    by_em = {}
    for d in dec:
        by_em.setdefault(d['emission'], []).append(d)
    t0 = (recording_start(rec_dir, name) or 0) if items is not None else 0
    if items is not None:
        m['labels'] = score_labels(items, em, by_em, t0)
    m['meas'] = score_measurements(em, by_em, items, t0)
    return m, em, dec


def score_labels(items, em, by_em, t0):
    """Per label: found (its time covered at least half by emissions on its
    band), pieces (emissions on it), merged (one of them also covers another
    label), band error of the longest one, right (an emission on it is what
    the label expects)."""
    owners = {}
    res = []
    for i, it in enumerate(items):
        lo, hi = float(it['lo_hz']), float(it['hi_hz'])
        s, e_ = float(it['start_s']), float(it['end_s'])
        on = []
        for e in em:
            es, ee = e['start'] - t0, e['end'] - t0
            if ee - es < MIN_PIECE_S and not by_em.get(e['id']):
                continue
            if overlap(es, ee, s, e_) <= 0:
                continue
            bw = max(1.0, e['hi'] - e['lo'])
            if overlap(e['lo'], e['hi'], lo, hi) >= 0.5 * min(bw, hi - lo):
                on.append(e)
                owners.setdefault(e['id'], set()).add(i)
        spans = sorted((max(s, e['start'] - t0), min(e_, e['end'] - t0)) for e in on)
        covered, cur = 0.0, None
        for a, b in spans:
            if cur and a <= cur[1]:
                cur[1] = max(cur[1], b)
            else:
                if cur:
                    covered += cur[1] - cur[0]
                cur = [a, b]
        if cur:
            covered += cur[1] - cur[0]
        main = max(on, key=lambda e: e['end'] - e['start']) if on else None
        res.append(dict(cls=it.get('class', '?'), name=it.get('note', ''), lo=lo, hi=hi,
                        coverage=covered / max(0.1, e_ - s), pieces=len(on),
                        found=covered >= 0.5 * (e_ - s),
                        band_err=(main['lo'] - lo, main['hi'] - hi) if main else None,
                        right=(any(expected(e, by_em, it.get('expect')) for e in on) if it.get('expect') else None),
                        ids=[e['id'] for e in on]))
    for r in res:
        r['merged'] = any(len(owners.get(i, ())) > 1 for i in r['ids'])
    return res


def label_summary(per_rec):
    cls = {}
    for name, m in per_rec.items():
        for r in m.get('labels', []):
            c = cls.setdefault(r['cls'], dict(n=0, found=0, pieces=0, merged=0, right=0, judged=0))
            c['n'] += 1
            c['found'] += r['found']
            c['pieces'] += r['pieces']
            c['merged'] += r['merged']
            if r['right'] is not None:
                c['judged'] += 1
                c['right'] += r['right']
    return cls


def measure_dir(out_dir, rec_dir, labels_dir):
    per = {}
    with open(os.path.join(out_dir, 'run.json'), encoding='utf-8') as f:
        names = json.load(f)['recordings']
    for n in names:
        if os.path.exists(os.path.join(out_dir, safe(n) + '.db')):
            per[n] = measure(out_dir, n, rec_dir, labels_dir)
    return per


def totals(per):
    t = dict(emissions=0, long=0, long_unread=0, labelled=0, carrier=0, with_rate=0, wide=0, wide_chains=0,
             chains=0, cw_chars=0, voice=0, processing_s=0.0, iq_s=0.0)
    dec = {}
    for m, _, _ in per.values():
        for k in t:
            t[k] += m.get(k) or 0
        for k, v in m['decodes'].items():
            dec[k] = dec.get(k, 0) + v
    t['decodes'] = dec
    return t


MEAS_RIGHT = (('mod', 'n'), ('rate', 'n_rate'), ('frame', 'n_frame'), ('spacing', 'n_spacing'), ('listed', 'n_listed'),
              ('first', 'n_first'))
MEAS_WRONG = (('wrong', 'n_rate'), ('frame_other', 'n_frame'))


def meas_totals(per):
    t = {}
    for m in per.values():
        for kind, k in m.get('meas', {}).items():
            s = t.setdefault(kind, {})
            for key, v in k.items():
                s[key] = s.get(key, 0) + v
    return t


def meas_line(k):
    parts = []
    for key, n in MEAS_RIGHT + MEAS_WRONG:
        if k.get(n):
            parts.append('%s %d/%d' % (key.replace('_', ' '), k[key], k[n]))
    return ', '.join(parts)


def cmd_report(a):
    per = measure_dir(a.out, a.recordings, a.labels)
    for name, (m, em, dec) in per.items():
        pct = ' %.0f %% CPU' % (100 * m['processing_s'] / m['iq_s']) if m['iq_s'] else ''
        if not m['finished']:
            pct += ' -- THE RUN DID NOT FINISH (see its .log)'
        print('== %s: %d emissions (%d chains), %d long (%d unread), %d decoded, %d carriers, %d with a rate, '
              '%d wide in %d chains;%s' % (name, m['emissions'], m['chains'], m['long'], m['long_unread'], m['labelled'],
                                         m['carrier'], m['with_rate'], m['wide'], m['wide_chains'], pct))
        if m['decodes']:
            print('   decodes: ' + ', '.join('%s %d' % kv for kv in sorted(m['decodes'].items()))
                  + ('; CW %d characters' % m['cw_chars'] if m['cw_chars'] else ''))
        for r in m.get('labels', []):
            print('   label %-12s %-34s %s, %3.0f %% covered, %2d pieces%s%s%s' % (
                r['cls'], r['name'][:34], 'found' if r['found'] else 'MISSED', 100 * r['coverage'], r['pieces'],
                ', MERGED' if r['merged'] else '',
                '' if r['band_err'] is None else ', band %+.0f/%+.0f Hz' % r['band_err'],
                '' if r['right'] is None else (', right' if r['right'] else ', WRONG')))
        if a.detail:
            for e in sorted(em, key=lambda e: -(e['peak'] * min(e['end'] - e['start'], 60)))[:15]:
                f = e['f']
                print('     %10.3f kHz %5.1f s bw %5.0f snr %4.1f %-14s %-8s %s%s' % (
                    e['centre'] / 1000, e['end'] - e['start'], e['hi'] - e['lo'], e['peak'], (e['label'] or '-')[:14],
                    f.get('modulation', ''), '%g Bd' % f['symbol_rate'] if f.get('symbol_rate') else '',
                    ' frame %g ms' % f['frame_ms'] if f.get('frame_ms') else ''))
    t = totals(per)
    print('ALL: %(emissions)d emissions (%(chains)d chains), %(long)d long (%(long_unread)d unread), '
          '%(labelled)d decoded, %(carrier)d carriers, %(with_rate)d with a rate, %(wide)d wide in %(wide_chains)d chains' % t)
    print('     decodes: ' + ', '.join('%s %d' % kv for kv in sorted(t['decodes'].items())) + '; CW %d characters' % t['cw_chars'])
    if t['iq_s']:
        print('     processing %.0f s for %.0f s of IQ (%.0f %%)' % (t['processing_s'], t['iq_s'], 100 * t['processing_s'] / t['iq_s']))
    cls = label_summary({n: v[0] for n, v in per.items()})
    for c, v in sorted(cls.items()):
        print('     labels %-12s %3d: found %3d, pieces per label %.2f, merged %d%s' % (
            c, v['n'], v['found'], v['pieces'] / max(1, v['n']), v['merged'],
            ', right %d of %d' % (v['right'], v['judged']) if v['judged'] else ''))
    mt = meas_totals({n: v[0] for n, v in per.items()})
    if mt:
        print('     measurements on emissions of a known mode (right / judged):')
        for kind, k in sorted(mt.items()):
            print('       %-20s %s' % (kind, meas_line(k)))
    return 0


# ---------------------------------------------------------------- compare

def cw_alike(db_a, db_b):
    def by_freq(dec):
        out = {}
        for d in dec:
            if d['decoder'] == 'CW':
                k = round(d['freq'] / 20)
                out[k] = out.get(k, '') + (d['text'] or '') + ' '
        return out
    a, b = by_freq(db_a), by_freq(db_b)
    num = den = 0.0
    for k in set(a) | set(b):
        ta, tb = a.get(k, ''), b.get(k, '')
        w = max(len(ta), len(tb))
        num += difflib.SequenceMatcher(None, ta, tb, autojunk=False).ratio() * w
        den += w
    return num / den if den else 1.0


def cmd_compare(a):
    before = measure_dir(a.before, a.recordings, a.labels)
    after = measure_dir(a.after, a.recordings, a.labels)
    worse, better = [], []
    keys = ['emissions', 'chains', 'long', 'long_unread', 'labelled', 'carrier', 'with_rate', 'wide', 'wide_chains']
    for name in before:
        if name not in after:
            continue
        mb, _, db_ = before[name]
        ma, _, da = after[name]
        if not ma['finished']:
            worse.append('%s: the run did not finish (see its .log): run it again' % name)
        if not mb['finished']:
            print('== %s: the run before did not finish: its figures are not comparable' % name)
        lines = []
        for k in keys:
            if mb[k] != ma[k]:
                lines.append('%s %d > %d' % (k, mb[k], ma[k]))
        for d in sorted(set(mb['decodes']) | set(ma['decodes'])):
            x, y = mb['decodes'].get(d, 0), ma['decodes'].get(d, 0)
            if x != y:
                lines.append('%s decodes %d > %d' % (d, x, y))
                (worse if y < x else better).append('%s: %s decodes %d > %d' % (name, d, x, y))
        if mb['cw_chars'] != ma['cw_chars']:
            alike = cw_alike(db_, da)
            lines.append('CW characters %d > %d (text %.1f %% alike)' % (mb['cw_chars'], ma['cw_chars'], 100 * alike))
            if ma['cw_chars'] < 0.98 * mb['cw_chars']:
                worse.append('%s: CW characters %d > %d' % (name, mb['cw_chars'], ma['cw_chars']))
            elif ma['cw_chars'] > 1.02 * mb['cw_chars']:
                better.append('%s: CW characters %d > %d' % (name, mb['cw_chars'], ma['cw_chars']))
        lb, la = mb.get('labels'), ma.get('labels')
        if lb and la and len(lb) == len(la):
            for rb, ra in zip(lb, la):
                tag = '%s label %s %s' % (name, rb['cls'], rb['name'])
                if rb['found'] != ra['found']:
                    (worse if rb['found'] else better).append(tag + (': no longer found' if rb['found'] else ': now found'))
                if rb['pieces'] != ra['pieces']:
                    lines.append('label %s %s pieces %d > %d' % (rb['cls'], rb['name'][:30], rb['pieces'], ra['pieces']))
                    if ra['found'] and ra['pieces'] > rb['pieces']:
                        worse.append(tag + ': pieces %d > %d' % (rb['pieces'], ra['pieces']))
                    elif ra['found'] and ra['pieces'] < rb['pieces']:
                        better.append(tag + ': pieces %d > %d' % (rb['pieces'], ra['pieces']))
                if rb['merged'] != ra['merged']:
                    (worse if ra['merged'] else better).append(tag + (': now merged with another' if ra['merged'] else ': no longer merged'))
                if rb['right'] is not None and ra['right'] is not None and rb['right'] != ra['right']:
                    (worse if rb['right'] else better).append(tag + (': no longer right' if rb['right'] else ': now right'))
        if lines:
            print('== %s\n   %s' % (name, '\n   '.join(lines)))
    tb, ta = totals(before), totals(after)
    print('ALL before: %s' % ', '.join('%s %s' % (k, tb[k]) for k in keys + ['cw_chars', 'voice']))
    print('ALL after:  %s' % ', '.join('%s %s' % (k, ta[k]) for k in keys + ['cw_chars', 'voice']))
    print('decodes before: %s' % ', '.join('%s %d' % kv for kv in sorted(tb['decodes'].items())))
    print('decodes after:  %s' % ', '.join('%s %d' % kv for kv in sorted(ta['decodes'].items())))
    if tb['iq_s'] and ta['iq_s']:
        pb, pa = tb['processing_s'] / tb['iq_s'], ta['processing_s'] / ta['iq_s']
        print('processing: %.1f %% > %.1f %% of real time' % (100 * pb, 100 * pa))
        if pa > 1.2 * pb + 0.01:
            worse.append('processing %.1f %% > %.1f %% of real time' % (100 * pb, 100 * pa))
    # The measurements on emissions of a known mode: fewer right, or more
    # wrong, is worse (the emissions themselves may differ between runs:
    # read the counts with their totals).
    mb_, ma_ = meas_totals({n: v[0] for n, v in before.items() if n in after}), meas_totals({n: v[0] for n, v in after.items()})
    if mb_ or ma_:
        print('measurements on emissions of a known mode (right / judged):')
        for kind in sorted(set(mb_) | set(ma_)):
            kb, ka = mb_.get(kind, {}), ma_.get(kind, {})
            print('  %-20s before: %s\n  %-20s after:  %s' % (kind, meas_line(kb), '', meas_line(ka)))
            for key, n in MEAS_RIGHT:
                x, y = kb.get(key, 0), ka.get(key, 0)
                if y < x:
                    worse.append('%s: %s right %d/%d > %d/%d' % (kind, key, x, kb.get(n, 0), y, ka.get(n, 0)))
                elif y > x:
                    better.append('%s: %s right %d/%d > %d/%d' % (kind, key, x, kb.get(n, 0), y, ka.get(n, 0)))
            for key, n in MEAS_WRONG:
                x, y = kb.get(key, 0), ka.get(key, 0)
                if y > x:
                    worse.append('%s: %s %d/%d > %d/%d' % (kind, key.replace('_', ' '), x, kb.get(n, 0), y, ka.get(n, 0)))
                elif y < x:
                    better.append('%s: %s %d/%d > %d/%d' % (kind, key.replace('_', ' '), x, kb.get(n, 0), y, ka.get(n, 0)))
    if better:
        print('BETTER:\n  ' + '\n  '.join(better))
    if worse:
        print('WORSE:\n  ' + '\n  '.join(worse))
        return 1
    print('nothing got worse')
    return 0


# ---------------------------------------------------------------- figures
#
# How often the program names an emission's family (and mode) right, from
# what it measures alone, on emissions whose mode is known for sure: a
# decoder whose reading checks itself read them, or a label says what they
# are. The decoders' own success is not what is scored: the meter (its
# modulation), the learned family model and the catalogue's likeliest mode
# are, none of which looks at a decoder's result.

FAMILIES = ['OOK', 'FSK', 'MFSK', 'PSK', 'multi-carrier', 'analogue']
PREDICTED = FAMILIES + ['carrier', 'sweep/pulse', 'none']

# Decoder -> (family, the catalogue's modes that are right, how its reading
# is checked). 'code': a CRC or an error-correcting code, or the known
# symbols of the waveform found by correlation; 'text': the text must read
# like the service's traffic; 'words': Morse, counted only with real words.
FIGURE_TRUTH = {
    'FT8': ('MFSK', ['FT8'], 'code'),
    'FT4': ('MFSK', ['FT4'], 'code'),
    'WSPR': ('MFSK', ['WSPR'], 'code'),
    'ALE 2G': ('MFSK', ['ALE 2G'], 'code'),
    'HFDL': ('PSK', ['HFDL'], 'code'),
    'ALE 3G': ('PSK', ['ALE 3G / 4G (WALE)'], 'code'),
    'STANAG 4285': ('PSK', ['STANAG 4285'], 'code'),
    'STANAG 4529': ('PSK', ['STANAG 4529'], 'code'),
    'STANAG 4539': ('PSK', ['STANAG 4539 / MIL-STD-188-110 App C'], 'code'),
    'MIL-STD-188-110A': ('PSK', ['MIL-STD-188-110 serial / STANAG 4415'], 'code'),
    'DSC': ('FSK', ['DSC-HF'], 'code'),
    'SITOR-B': ('FSK', ['NAVTEX / SITOR-B'], 'text'),
    'RTTY 50/450': ('FSK', ['RTTY 50/450', 'RTTY (other rates and shifts)'], 'text'),
    'RTTY 45.45/170': ('FSK', ['RTTY 45.45/170', 'RTTY (other rates and shifts)'], 'text'),
    '4:3 code': ('FSK', [], 'text'),
    'PSK31': ('PSK', ['PSK31'], 'text'),
    'PSK63': ('PSK', ['PSK63'], 'text'),
    'CW': ('OOK', ['CW'], 'words'),
}
# Catalogue modes without one measured modulation.
MODE_FAMILY_EXTRA = {
    'Contestia': 'MFSK', 'Radiofax (WEFAX)': 'analogue', 'Time signal': 'OOK', 'SSTV': 'analogue',
    'ARDOP': 'PSK', 'VARA HF': 'multi-carrier', 'DRM': 'multi-carrier', 'SSB voice': 'analogue',
    'AM broadcast': 'analogue', 'Akula': 'FSK',
}
CW_CALL = re.compile(r'^[A-Z0-9]{0,2}[0-9][A-Z]{1,4}$')
CW_VOCAB = {'CQ', 'TEST', 'DE', '5NN', 'TU', 'QRZ', 'AGN', '599', 'TNX', 'UR', 'BK', '73', 'SK', 'QSO', 'RST', 'VVV', 'QTC',
            'QSA'}
CW_GROUP = re.compile(r'^[0-9]{5}$')
SNR_BINS = [(-99, 3, '< 3 dB'), (3, 10, '3-10 dB'), (10, 999, '>= 10 dB')]
P_BINS = [(0, 0.2), (0.2, 0.4), (0.4, 0.6), (0.6, 0.8), (0.8, 1.01)]


def mode_families():
    with open(os.path.join(REPO, 'catalogue', 'modes.json'), encoding='utf-8') as f:
        modes = json.load(f)['modes']
    out = dict(MODE_FAMILY_EXTRA)
    for m in modes:
        mods = {r.get('modulation') for r in m.get('match', [])}
        if len(mods) == 1 and m['name'] not in out:
            out[m['name']] = mods.pop()
    return out


def cw_words(texts):
    n = 0
    for t in texts:
        for w in re.split(r'[ |]+', t or ''):
            n += bool(CW_CALL.match(w) or w in CW_VOCAB or CW_GROUP.match(w))
    return n


def truth_of(e, decs, items, t0):
    """(family, right modes, source) for emission e, or None."""
    by = {}
    for d in decs:
        by.setdefault(d['decoder'], []).append(d['text'])
    best = None
    for name, texts in by.items():
        t = FIGURE_TRUTH.get(name)
        if not t or (t[2] == 'words' and cw_words(texts) < 2):
            continue
        if best is None or len(texts) > len(by[best]):
            best = name
    if best:
        fam, modes, how = FIGURE_TRUTH[best]
        return fam, modes, how, best
    if decs or t0 is None:
        return None
    for it in items or []:
        exp = it.get('expect') or {}
        if exp.get('modulation') not in FAMILIES:
            continue
        lo, hi = float(it['lo_hz']), float(it['hi_hz'])
        if overlap(e['start'] - t0, e['end'] - t0, float(it['start_s']), float(it['end_s'])) <= 0:
            continue
        if overlap(e['lo'], e['hi'], lo, hi) >= 0.5 * (e['hi'] - e['lo']):
            return exp['modulation'], [exp['mode']] if exp.get('mode') else [], 'label', 'label: ' + (exp.get('mode') or exp['modulation'])
    return None


def predictions(f, fam_of):
    """What the program says without the decoders: the meter's modulation,
    the learned model's family (and whether it is sure), the catalogue's
    likeliest mode (if likelier than none), its probability and family."""
    meter = f.get('modulation') or 'none'
    pr = f.get('predicted') or {}
    model = pr.get('family') or 'none'
    cons = sorted(f.get('consistent', []), key=lambda c: -(c.get('p') or 0))
    none_p = f.get('none_p') or 0
    top = cons[0] if cons and (cons[0].get('p') or 0) > none_p else None
    # The family: its modes' probabilities summed, against none (PSK at
    # 2400 Bd without a frame fits three modes alike; each alone is less
    # likely than none, the family is not).
    fam_p = {}
    for c in cons:
        fam = fam_of.get(c.get('mode'))
        if fam:
            fam_p[fam] = fam_p.get(fam, 0) + (c.get('p') or 0)
    best = max(fam_p.items(), key=lambda kv: kv[1]) if fam_p else ('none', 0)
    return dict(meter=meter, model=model, model_sure=bool(pr.get('sure')), mode=top['mode'] if top else None,
                p=top.get('p') if top else none_p, cat=best[0] if best[1] > none_p else 'none',
                listed=[c.get('mode') for c in cons])


def collect_figures(run_dirs, rec_dir, labels_dir):
    fam_of = mode_families()
    rows, every = [], []
    for d in run_dirs:
        group = os.path.basename(os.path.normpath(d))
        group = group.split('_', 1)[1] if '_' in group else group  # (a run's prefix: p17_nov -> nov)
        for db in sorted(glob.glob(os.path.join(d, '*.db'))):
            name = os.path.basename(db)[:-3]
            em, dec = load_db(db)
            items = labels_for(labels_dir, name)
            t0 = None
            if items:
                try:
                    t0 = recording_start(rec_dir, name)
                except (OSError, ValueError, KeyError):
                    t0 = None
            by_em = {}
            for x in dec:
                by_em.setdefault(x['emission'], []).append(x)
            for e in em:
                if not e['f'] or 'modulation' not in e['f']:
                    continue
                if e['merged'] and not by_em.get(e['id']):
                    continue  # a piece of another emission, which says what it is
                p = predictions(e['f'], fam_of)
                every.append(dict(group=group, pred=p))
                t = truth_of(e, by_em.get(e['id'], []), items, t0)
                if t:
                    rows.append(dict(group=group, rec=name, fam=t[0], modes=t[1], how=t[2], source=t[3],
                                     snr=e['mean'] or 0, pred=p))
    return rows, every


def pct(a, b):
    return '-' if not b else '%.0f %%' % (100.0 * a / b)


def confusion(rows, key):
    m = {t: {p: 0 for p in PREDICTED} for t in FAMILIES}
    for r in rows:
        v = r['pred'][key]
        m[r['fam']][v if v in PREDICTED else 'none'] += 1
    return m


def figures_md(rows, every, title):
    out = ['# ' + title, '']
    groups = sorted({r['group'] for r in rows} | {e['group'] for e in every})
    out += ['Emissions measured: %d; with a known mode: %d (%s).' % (len(every), len(rows), pct(len(rows), len(every))), '']
    out += ['## Where the truth comes from', '', '| Source | Family | How it is checked | ' + ' | '.join(groups) + ' | All |',
            '|---|---|---|' + '---|' * (len(groups) + 1)]
    srcs = sorted({(r['source'], r['fam'], r['how']) for r in rows}, key=lambda x: (FAMILIES.index(x[1]), x[0]))
    for s, fam, how in srcs:
        n = [sum(1 for r in rows if r['source'] == s and r['group'] == g) for g in groups]
        out.append('| %s | %s | %s | %s | %d |' % (s, fam, how, ' | '.join(str(x) for x in n), sum(n)))
    out.append('')
    names = {'meter': "The meter's modulation", 'model': 'The learned family model', 'cat': "The catalogue's likeliest family (its modes' probabilities summed)"}
    for key in ('meter', 'model', 'cat'):
        m = confusion(rows, key)
        cols = [p for p in PREDICTED if any(m[t][p] for t in FAMILIES)]
        out += ['## ' + names[key], '', 'Rows: the truth; columns: what was said.', '',
                '| Truth | n | ' + ' | '.join(cols) + ' | Recall |', '|---|---|' + '---|' * (len(cols) + 1)]
        rec = []
        for t in FAMILIES:
            n = sum(m[t].values())
            if not n:
                continue
            rec.append(m[t][t] / n)
            out.append('| %s | %d | %s | %s |' % (t, n, ' | '.join(str(m[t][p]) for p in cols), pct(m[t][t], n)))
        prec = []
        for p in FAMILIES:
            col = sum(m[t][p] for t in FAMILIES)
            if col:
                prec.append('%s %s (%d)' % (p, pct(m[p][p], col), col))
        out += ['', 'Macro recall (families with a truth): %s. Precision, among these emissions: %s.' %
                ('%.0f %%' % (100 * sum(rec) / len(rec)) if rec else '-', '; '.join(prec) or '-'), '']
        out += ['Recall by mean SNR:', '', '| Truth | ' + ' | '.join(b[2] for b in SNR_BINS) + ' |', '|---|' + '---|' * len(SNR_BINS)]
        for t in FAMILIES:
            cells = []
            for lo, hi, _ in SNR_BINS:
                rs = [r for r in rows if r['fam'] == t and lo <= r['snr'] < hi]
                cells.append('%s (%d)' % (pct(sum(1 for r in rs if r['pred'][key] == t), len(rs)), len(rs)) if rs else '-')
            if any(c != '-' for c in cells):
                out.append('| %s | %s |' % (t, ' | '.join(cells)))
        out.append('')
        if key == 'model':
            sure = [r for r in rows if r['pred']['model_sure']]
            out += ['When the model says it is sure: %d emissions, right on %s.' %
                    (len(sure), pct(sum(1 for r in sure if r['pred']['model'] == r['fam']), len(sure))), '']
    with_modes = [r for r in rows if r['modes']]
    out += ['## The exact mode', '', '| Truth | n | Likeliest is right | Among the consistent | Likeliest is another mode | None likelier |',
            '|---|---|---|---|---|---|']
    for s in sorted({r['source'] for r in with_modes}):
        rs = [r for r in with_modes if r['source'] == s]
        right = sum(1 for r in rs if r['pred']['mode'] in r['modes'])
        listed = sum(1 for r in rs if any(x in r['modes'] for x in r['pred']['listed']))
        other = sum(1 for r in rs if r['pred']['mode'] and r['pred']['mode'] not in r['modes'])
        out.append('| %s | %d | %s | %s | %s | %s |' % (s, len(rs), pct(right, len(rs)), pct(listed, len(rs)), pct(other, len(rs)),
                                                        pct(len(rs) - right - other, len(rs))))
    out += ['', "How far the likeliest mode's probability can be trusted (emissions where a mode was likelier than none):", '',
            '| Probability | n | Right |', '|---|---|---|']
    for lo, hi in P_BINS:
        rs = [r for r in with_modes if r['pred']['mode'] and lo <= r['pred']['p'] < hi]
        out.append('| %.1f-%.1f | %d | %s |' % (lo, min(hi, 1.0), len(rs), pct(sum(1 for r in rs if r['pred']['mode'] in r['modes']), len(rs))))
    out += ['', '## What is said about every emission', '', '| Said | ' + ' | '.join(groups) + ' |', '|---|' + '---|' * len(groups)]
    for p in PREDICTED:
        cells = []
        for g in groups:
            es = [e for e in every if e['group'] == g]
            cells.append(pct(sum(1 for e in es if e['pred']['meter'] == p), len(es)))
        out.append('| meter: %s | %s |' % (p, ' | '.join(cells)))
    cells = []
    for g in groups:
        es = [e for e in every if e['group'] == g]
        cells.append(pct(sum(1 for e in es if e['pred']['mode']), len(es)))
    out.append('| a mode likelier than none | %s |' % ' | '.join(cells))
    return '\n'.join(out) + '\n'


def cmd_figures(a):
    rows, every = collect_figures(a.runs, a.recordings, a.labels)
    text = figures_md(rows, every, a.title)
    if a.md:
        with open(a.md, 'w', encoding='utf-8', newline='\n') as f:
            f.write(text)
        print('written to', a.md)
    else:
        sys.stdout.write(text)
    return 0


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--recordings', default=DEFAULT_RECORDINGS)
    p.add_argument('--labels', default=None, help='default: RECORDINGS/labels')
    sub = p.add_subparsers(dest='cmd', required=True)
    r = sub.add_parser('run')
    r.add_argument('--bin', default=os.environ.get('HFC_BIN', r'C:\src\hf-build\Release'))
    r.add_argument('--out', required=True)
    r.add_argument('--set', action='append')
    r.add_argument('--match', action='append', help='recording names, glob, without .sigmf-meta')
    r.add_argument('--settings', help='default: tools/eval/settings.json')
    r.add_argument('-j', '--jobs', type=int, default=2)
    s = sub.add_parser('report')
    s.add_argument('out')
    s.add_argument('--detail', action='store_true')
    c = sub.add_parser('compare')
    c.add_argument('before')
    c.add_argument('after')
    g = sub.add_parser('figures')
    g.add_argument('runs', nargs='+', help='run folders (each one group in the tables)')
    g.add_argument('--md', help='write the tables (Markdown) to this file')
    g.add_argument('--title', default='How often the family and mode are named right')
    a = p.parse_args()
    if a.labels is None:
        a.labels = os.path.join(a.recordings, 'labels')
    return {'run': cmd_run, 'report': cmd_report, 'compare': cmd_compare, 'figures': cmd_figures}[a.cmd](a)


if __name__ == '__main__':
    sys.exit(main())
