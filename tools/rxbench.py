# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""The weak-signal benchmark: clean raw recordings (NTSC and PAL, the owner's camera and OSD) through the demodulator
with complex white Gaussian noise added to the radio's I/Q samples, C/N step by step, scored against the clean decode.

  python3 -I tools/rxbench.py [options]            (make rxbench: the same with the defaults)

Per C/N step, averaged over the recordings and noise seeds (build/rxbench: tools/rxbench.c, one run):
  kept     % of the clean decode's picture lines that come out at the same place (within 0.24 us) on the same field line
  sync     % of the clean decode's measured sync edges also measured there (the edge found, and in the right place)
  fields   % of the clean decode's locked fields that are locked ("picture" flag: locked, sync edges, levels)
  loss/s   lock losses per second of noisy stream; relock: mean / longest time back to a locked picture (ms; ">" when a
           run ended still unlocked, its time counted to the end)
  PSNR     luma PSNR against the clean decode (dB)
  OSD err  % of OSD glyphs (the camera's on-screen text, found in the clean decode) with over a quarter of their ink wrong
  acq      time to the first lock from cold with the noise on all along (ms, median; "-" when under half the runs lock)
  est      the receiver's own C/N estimate (dB); weak: % of frames with the weak-signal assist acting
The noise starts 100 ms after the clean decode first locks (a receiver that was locked when the signal went weak), as a
step; the scores count from there. acq is a second run per seed with the noise from the start.

Options
  --cn LIST         C/N steps in dB (default 20,16,14,12,10,9,8,7,6,5,4,3,2,1,0)
  --seeds N         noise seeds per recording and step (default 3)
  --recs LIST       recordings: names below or paths of raw recordings (default the four of the wide filter; ntsc-n1,
                    ntsc-n2: the narrow filter's, decoded with its profile)
  --dev X           FM deviation scale (1 = as recorded; 0.63: the owner's 1.9 MHz / 40 IRE VTX made BetaFPV-like, 1.19)
  --variant SPEC    NAME or NAME:VAR=VALUE[,VAR=VALUE...] (receiver environment, e.g. weak:RX_WEAK=1); repeatable, each
                    gets its table, and from the second on a difference table against the first. Default: base (none).
  --no-cold         skip the acquisition runs
  --self-ref        score each variant against its own clean decode (default: the defaults' clean decode)
  --by-std          also print the tables per standard
  -j N              parallel runs (default: CPUs)
  --sessions DIR    where the recordings are (default ../sessions next to the repository)
  --csv FILE        every run's line, for plots
RX_WEAK=1 in a variant switches the weak-signal assist on as the menu does (AUTO). The reference (clean) decode always
uses the defaults, so a variant that changes the clean picture is scored against today's.
"""
import concurrent.futures, os, statistics, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.environ.get('RXBENCH_BIN') or os.path.join(ROOT, 'build', 'rxbench')   # (RXBENCH_BIN: another build of it)
WORK = os.environ.get('RXBENCH_WORK') or os.path.join(ROOT, 'build', 'rxbench.d')   # references, scaled recordings
# name: (path under sessions, standard, what it is). All the owner's camera with its Betaflight OSD, VTX 1.9 MHz / 40 IRE,
# C/N 27 - 30 dB as recorded; one per read path (46 cycles a read: hold A / FRAME; 48.5: PER LINE) and standard.
RECS = {
    'ntsc-a':  ('2026-11-25/ls12.bin', 'NTSC', 'hold A, 46-cycle reads'),
    'ntsc-pl': ('2026-12-02/hw/out/P2/rp.bin', 'NTSC', 'PER LINE diversity'),
    'pal-f':   ('2026-12-02/chainb-hw/out/X1/rf.bin', 'PAL', 'FRAME diversity'),
    'pal-pl':  ('2026-12-02/chainb-hw/out/X1/rp.bin', 'PAL', 'PER LINE diversity'),
}
DEFAULT_RECS = list(RECS)
# Narrow receive filter (BB+0x9f8[10:8] = 3, LO 1 MHz below the channel; box 2026-12-03, strong signal, PER LINE): not in
# the default set. Each run, and its reference, gets the narrow profile (ARDSP_NARROW=1) unless the variant says
# otherwise (ARDSP_NARROW=0: the narrow prototype's picture, the wide profile on narrow samples).
RECS.update({
    'ntsc-n1': ('2026-12-03/narrow/rec/s_narrow_1.bin', 'NTSC', 'narrow filter, PER LINE'),
    'ntsc-n2': ('2026-12-03/narrow/rec/s_narrow_2.bin', 'NTSC', 'narrow filter, PER LINE'),
})
REC_ENV = {'ntsc-n1': {'ARDSP_NARROW': '1'}, 'ntsc-n2': {'ARDSP_NARROW': '1'}}
CN_DEFAULT = [20, 16, 14, 12, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1, 0]


def clean_env(extra=None):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('ARDSP_', 'RX_', 'RXB_'))}
    if extra: e.update(extra)
    return e


def parse(line):
    return {k: (v if k == 'mode' else float(v)) for k, v in (t.split('=', 1) for t in line.split() if '=' in t)}


def run(args, env):
    p = subprocess.run([BIN] + args, env=env, capture_output=True, text=True)
    if p.returncode: raise RuntimeError('rxbench %s: %s' % (' '.join(args), p.stderr.strip()[-400:]))
    return p.stdout.strip().splitlines()[-1]


def main(argv):
    o = {'cn': CN_DEFAULT, 'seeds': 3, 'recs': list(DEFAULT_RECS), 'dev': 1.0, 'variants': [], 'cold': True, 'bystd': False,
         'selfref': False, 'jobs': os.cpu_count() or 4, 'sessions': os.path.join(os.path.dirname(ROOT), 'sessions'), 'csv': None}
    i = 0
    while i < len(argv):
        a = argv[i]; v = argv[i + 1] if i + 1 < len(argv) else None
        if a == '--cn': o['cn'] = [float(x) for x in v.split(',')]; i += 1
        elif a == '--seeds': o['seeds'] = int(v); i += 1
        elif a == '--recs': o['recs'] = v.split(','); i += 1
        elif a == '--dev': o['dev'] = float(v); i += 1
        elif a == '--variant': o['variants'].append(v); i += 1
        elif a == '--no-cold': o['cold'] = False
        elif a == '--self-ref': o['selfref'] = True
        elif a == '--by-std': o['bystd'] = True
        elif a == '-j': o['jobs'] = int(v); i += 1
        elif a == '--sessions': o['sessions'] = v; i += 1
        elif a == '--csv': o['csv'] = v; i += 1
        elif a in ('-h', '--help'): print(__doc__); return 0
        else: print('rxbench: unknown option %s' % a, file=sys.stderr); return 2
        i += 1
    if not os.path.exists(BIN): print('rxbench: build it first (make rxbench)', file=sys.stderr); return 1
    variants = []
    for spec in o['variants'] or ['base']:
        name, _, envs = spec.partition(':')
        variants.append((name, dict(kv.split('=', 1) for kv in envs.split(',') if kv)))
    os.makedirs(WORK, exist_ok=True)
    recs = []
    for r in o['recs']:
        path, std, what = RECS[r] if r in RECS else (r, '?', r)
        path = path if os.path.isabs(path) or r not in RECS else os.path.join(o['sessions'], path)
        if not os.path.exists(path): print('rxbench: %s: %s not found' % (r, path), file=sys.stderr); return 1
        recs.append((r, path, std))
    # the deviation-scaled recordings (cached: they depend on the recording and the scale only)
    if o['dev'] != 1.0:
        def mkdev(rec):
            name, path, std = rec
            out = os.path.join(WORK, '%s_dev%.3f.bin' % (name, o['dev']))
            st = os.stat(path)
            if not (os.path.exists(out) and os.stat(out).st_mtime >= max(st.st_mtime, os.stat(BIN).st_mtime)):
                subprocess.run([BIN, 'dev', path, out, str(o['dev'])], env=clean_env(), check=True, capture_output=True)
            return (name, out, std)
        with concurrent.futures.ThreadPoolExecutor(o['jobs']) as ex: recs = list(ex.map(mkdev, recs))
    # references: the clean decode with the defaults, made by this build
    # (--self-ref: each variant's own clean decode, so that a variant that changes the picture is scored on its noise)
    def mkref(key):
        vi, rec = key
        ref = os.path.join(WORK, rec[0] + ('_dev%.3f' % o['dev'] if o['dev'] != 1.0 else '') + ('_v%d' % vi if vi >= 0 else '') + '.ref')
        env = dict(REC_ENV.get(rec[0], {}), **(variants[vi][1] if vi >= 0 else {}))
        run(['ref', rec[1], ref], clean_env(env)); return ref
    keys = [(vi if o['selfref'] else -1, r) for vi in (range(len(variants)) if o['selfref'] else [-1]) for r in recs]
    with concurrent.futures.ThreadPoolExecutor(o['jobs']) as ex: refs = dict(zip([(k[0], k[1][0]) for k in keys], ex.map(mkref, keys)))
    jobs = []
    for vi, (vn, venv) in enumerate(variants):
        for name, path, std in recs:
            for cn in o['cn']:
                for s in range(1, o['seeds'] + 1):
                    for mode in (['run', 'cold'] if o['cold'] else ['run']):
                        jobs.append((vi, name, std, cn, s, mode, [mode, path, refs[(vi if o['selfref'] else -1, name)], '%g' % cn, str(s)], clean_env(dict(REC_ENV.get(name, {}), **venv))))
    res = []
    with concurrent.futures.ThreadPoolExecutor(o['jobs']) as ex:
        for j, line in zip(jobs, ex.map(lambda j: run(j[6], j[7]), jobs)):
            res.append((j[0], j[1], j[2], j[3], j[4], j[5], parse(line)))
    if o['csv']:
        with open(o['csv'], 'w') as f:
            for vi, name, std, cn, s, mode, d in res:
                f.write('%s,%s,%s,%g,%d,%s,%s\n' % (variants[vi][0], name, std, cn, s, mode, ' '.join('%s=%s' % kv for kv in d.items())))
    print('weak-signal benchmark: %s; deviation x%.2f; %d seeds; noise: complex AWGN per I/Q read (C/N in the 19.7 MHz channel)'
          % (', '.join('%s (%s)' % (r[0], r[2]) for r in recs), o['dev'], o['seeds']))
    summ = {}
    for vi, (vn, venv) in enumerate(variants):
        groups = [('all', None)] + ([('NTSC', 'NTSC'), ('PAL', 'PAL')] if o['bystd'] else [])
        for gname, gstd in groups:
            rows = table(res, vi, gstd, o['cn'])
            if gname == 'all': summ[vi] = rows
            title = '%s%s' % (vn, (' ' + ','.join('%s=%s' % kv for kv in venv.items())) if venv else '')
            print_table(title + ('' if gname == 'all' else ' [%s]' % gname), rows, o['cold'])
    if len(variants) > 1:
        print('\ndifference against %s (variant - %s): PSNR dB, kept / fields / OSD err percentage points' % (variants[0][0], variants[0][0]))
        print('  C/N  ' + ''.join('| %-27s' % variants[vi][0] for vi in range(1, len(variants))))
        for k, cn in enumerate(o['cn']):
            b = summ[0][k]; cells = []
            for vi in range(1, len(variants)):
                v = summ[vi][k]
                cells.append('| %+5.2f %+6.1f %+6.1f %+6.1f   ' % (v['psnr'] - b['psnr'], v['kept'] - b['kept'], v['fields'] - b['fields'], v['osd'] - b['osd']))
            print('%5g  %s' % (cn, ''.join(cells)))
    return 0


def table(res, vi, std, cns):
    rows = []
    for cn in cns:
        w = [d for v, n, s, c, sd, m, d in res if v == vi and c == cn and m == 'run' and (std is None or s == std)]
        cold = [d for v, n, s, c, sd, m, d in res if v == vi and c == cn and m == 'cold' and (std is None or s == std)]
        t = sum(d['t'] - d['onset_ms'] / 1000 for d in w)
        relocks = sum(d['relocks'] for d in w)
        ps = [d['psnr'] for d in w if d['cmp'] > 0]
        acq = sorted(d['first_ms'] if d['first_ms'] >= 0 else 1e9 for d in cold)
        g = sum(d['glyphs'] for d in w)
        rows.append({
            'cn': cn, 'kept': 100 * statistics.mean(d['kept'] for d in w), 'sync': 100 * statistics.mean(d['sync'] for d in w),
            'fields': 100 * statistics.mean(d['fields'] for d in w), 'losses': sum(d['losses'] for d in w), 'lossps': sum(d['losses'] for d in w) / t if t else 0,
            'relock': sum(d['relock_ms'] * d['relocks'] for d in w) / relocks if relocks else None,
            'relmax': max([d['relock_max'] for d in w] + [0]), 'cens': sum(d['censored'] for d in w),
            'psnr': statistics.mean(ps) if ps else float('nan'),
            'osd': 100 * sum(d['glyph_bad'] for d in w) / g if g else float('nan'),
            'acq': acq[len(acq) // 2] if acq else None, 'est': statistics.mean(d['cn_est'] for d in w), 'weak': statistics.mean(d['weak'] for d in w),
        })
    return rows


def print_table(title, rows, cold):
    print('\n%s' % title)
    print('  C/N | kept  sync  fields | loss/s  relock ms        | PSNR-Y  OSD err |%s  est  weak' % ('   acq' if cold else ''))
    for r in rows:
        rl = '-' if r['relock'] is None and not r['cens'] else ('%5.0f' % r['relock'] if r['relock'] is not None else '    -')
        mx = ('>' if r['cens'] else ' ') + '%.0f' % r['relmax'] if (r['relock'] is not None or r['cens']) else ''
        acq = '' if not cold else ('     -' if r['acq'] is None or r['acq'] >= 1e9 else '%6.0f' % r['acq'])
        print('%5g | %5.1f %5.1f %5.1f  | %5.2f  %5s / %-7s | %5.1f   %5.1f   |%s %5.1f %4.0f%%'
              % (r['cn'], r['kept'], r['sync'], r['fields'], r['lossps'], rl, mx, r['psnr'], r['osd'], acq, r['est'], r['weak']))
    held = [r['cn'] for r in rows if r['losses'] == 0 and r['fields'] >= 99]
    lost = [r['cn'] for r in rows if r['fields'] < 50]
    bad = [r['cn'] for r in rows if r['osd'] >= 50 or r['psnr'] < 12]
    lo_held = None
    for r in sorted(rows, key=lambda r: -r['cn']):
        if r['losses'] == 0 and r['fields'] >= 99: lo_held = r['cn']
        else: break
    print('  lock held (no loss, fields >= 99 %%) down to: %s dB;  lock lost (fields < 50 %%) at: %s dB;  picture unusable '
          '(OSD err >= 50 %% or PSNR < 12 dB) at: %s dB'
          % ('%g' % lo_held if lo_held is not None else 'none', '%g' % max(lost) if lost else '< %g' % min(r['cn'] for r in rows),
             '%g' % max(bad) if bad else '< %g' % min(r['cn'] for r in rows)))


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
