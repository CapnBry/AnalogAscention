# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""No lock on snow: raw recordings of the box with no transmitter on (real snow, VTX off) through build/rxfile; the
share of the stream the demodulator holds a lock (the status line's LOCK) must stay under a limit, per kind.

  python3 -I engine/tests/snowlock.py [--corpus DIR] [--max PCT] [--env VAR=VALUE ...] [-j N] [-v]
  make snowtest

The corpus is too large for the repository (each recording ~94 MB): it is looked for in AA_SNOW_CORPUS, else
/mnt/h/AscentAnalog-scratch/snowlock/corpus (H:\\AscentAnalog-scratch\\snowlock\\corpus); without it the test says so
and passes (skipped). Recording names give the kind, from the box's recording hook (sessions/2026-12-04/snowlock):
  cpuw_*.bin   CPU path, wide filter (AAR3)
  cpun_*.bin   CPU path, narrow filter ALWAYS (AAR3; replayed with the narrow profile, ARDSP_NARROW=1)
  cpua_*.bin   CPU path, narrow filter AUTO (on snow AUTO goes narrow within 0.3 s: replayed as narrow)
  dman_*.bin, dms_*3*.bin   DMA path, narrow code (AADR)
  dmaw_*.bin, dms_*4*.bin   DMA path, wide code (AADR)
Per kind: locked share of the stream time and of the status seconds (LOCK printed once a second); the test fails if
the locked share of any kind is over --max (default 2 %).
"""
import concurrent.futures, glob, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BIN = os.environ.get('RXFILE_BIN') or os.path.join(ROOT, 'build', 'rxfile')
CORPUS = os.environ.get('AA_SNOW_CORPUS') or '/mnt/h/AscentAnalog-scratch/snowlock/corpus'
KINDS = [  # (kind, file pattern, replay environment)
    ('CPU wide', r'^cpuw_', {}),
    ('CPU narrow ALWAYS', r'^cpun_', {'ARDSP_NARROW': '1'}),
    ('CPU narrow AUTO', r'^cpua_', {'ARDSP_NARROW': '1'}),
    ('DMA-N', r'^(dman_|dms_.*3)', {}),
    ('DMA-W', r'^(dmaw_|dms_.*4)', {}),
]
SUM = re.compile(r'^locksum: ([\d.]+) s of stream, locked ([\d.]+) s .*status seconds (\d+), LOCK in (\d+)')


def kind_of(name):
    for k, pat, env in KINDS:
        if re.search(pat, name): return k, env
    return None, None


def run(path, env):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('ARDSP_', 'RX_'))}
    e['ARDSP_BOOTCHK'] = '0'                                  # (as the receiver: rxfile has it on by default)
    e.update(env); e['RX_LOCKLOG'] = '1'
    p = subprocess.run([BIN, path, os.devnull, '0'], env=e, capture_output=True, text=True)
    for ln in p.stdout.splitlines():
        m = SUM.match(ln)
        if m: return float(m.group(1)), float(m.group(2)), int(m.group(3)), int(m.group(4))
    raise RuntimeError('rxfile %s: no lock summary (exit %d) %s' % (path, p.returncode, p.stderr[-300:]))


def main(argv):
    corpus, limit, extra, jobs, verbose = CORPUS, 2.0, {}, os.cpu_count() or 4, False
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == '--corpus': corpus = argv[i + 1]; i += 1
        elif a == '--max': limit = float(argv[i + 1]); i += 1
        elif a == '--env': k, _, v = argv[i + 1].partition('='); extra[k] = v; i += 1
        elif a == '-j': jobs = int(argv[i + 1]); i += 1
        elif a == '-v': verbose = True
        elif a in ('-h', '--help'): print(__doc__); return 0
        else: print('snowlock: unknown option %s' % a, file=sys.stderr); return 2
        i += 1
    files = sorted(glob.glob(os.path.join(corpus, '*.bin')))
    if not files:
        print('snowlock: SKIPPED, no snow corpus in %s (set AA_SNOW_CORPUS)' % corpus)
        return 0
    if not os.path.exists(BIN): print('snowlock: build it first (make tools)', file=sys.stderr); return 1
    jobsl = []
    for f in files:
        k, env = kind_of(os.path.basename(f))
        if k: jobsl.append((k, f, dict(env, **extra)))
    with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
        res = list(ex.map(lambda j: run(j[1], j[2]), jobsl))
    tot = {}
    for (k, f, _), r in zip(jobsl, res):
        if verbose: print('  %-18s %-16s %6.1f s, locked %5.1f %%, LOCK %d of %d s' % (k, os.path.basename(f), r[0], 100 * r[1] / r[0] if r[0] else 0, r[3], r[2]))
        t = tot.setdefault(k, [0.0, 0.0, 0, 0, 0])
        t[0] += r[0]; t[1] += r[1]; t[2] += r[2]; t[3] += r[3]; t[4] += 1
    print('snowlock: %s%s' % (corpus, (' ' + ','.join('%s=%s' % kv for kv in extra.items())) if extra else ''))
    print('  %-18s %5s %8s %9s %13s' % ('kind', 'files', 'stream', 'locked', 'LOCK seconds'))
    bad = []
    for k, _, _ in KINDS:
        if k not in tot: continue
        t = tot[k]; pct = 100 * t[1] / t[0] if t[0] else 0
        print('  %-18s %5d %7.1fs %8.1f%% %6d of %-4d %s' % (k, t[4], t[0], pct, t[3], t[2], 'FAIL' if pct > limit else 'ok'))
        if pct > limit: bad.append(k)
    if bad: print('snowlock: FAILED (over %.1f %% locked on snow): %s' % (limit, ', '.join(bad))); return 1
    print('snowlock: passed (at most %.1f %% locked on snow)' % limit)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
