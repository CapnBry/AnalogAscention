# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""Time to picture: what a pilot sees after each kind of event, on the owner's recordings (rxbench event).

  python3 -I tools/acqbench.py [options]           (make acqbench: the same with the defaults)
  python3 -I tools/acqbench.py --check             (make acqtest: the regression limits below, exit 1 if over)

Events (build/rxbench event; tools/rxbench.c): cold start on the signal; a retune with the signal staying (channel
change to a live channel); the carrier gone for D ms then back (a fade, a hand over the antenna: the camera's timing
runs on through it); noise for N ms then the signal (VTX switched on / into range); away to an empty channel for D ms
and back (retune both ways). Per event, medians over the recordings and seeds, ms from the moment the signal is
there: lock (tracker state TRACK), field (first field handed out under lock), ok (first field whose picture is right:
luma PSNR against a clean warm decode within 4 dB of the run's steady value, or 28 dB), solid (the receiver's picture flag), vlock (vertical lock),
col (colour burst locked; NTSC/PAL with colour), and false (ms locked while there was only noise, summed).

Options
  --cn LIST       C/N of the signal (dB; 999 = as recorded), default 999,12,8
  --seeds N       seeds per case (default 2)
  --recs LIST     recordings (rxbench.py's names), default the four wide ones
  --events LIST   e.g. cold,retune:300,drop:300:20,drop:300:100,drop:300:300,drop:300:1500,appear:500,chan:300:150
  --env VAR=VAL   receiver environment for every run (repeatable)
  -j N            parallel runs
  --csv FILE      every run's line
  --check         the regression limits (strong signal; see LIMITS)
"""
import concurrent.futures, os, statistics, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import rxbench  # noqa: E402  (the recordings' names and paths)

SESS = os.environ.get('AA_SESSIONS') or os.path.join(os.path.dirname(ROOT), 'sessions')   # (AA_SESSIONS: elsewhere, e.g. from a worktree)
BIN = os.environ.get('RXBENCH_BIN') or os.path.join(ROOT, 'build', 'rxbench')
EVENTS = ['cold', 'retune:300', 'drop:300:20', 'drop:300:100', 'drop:300:300', 'drop:300:1500', 'appear:500', 'chan:300:150']
KEYS = ['t_lock', 't_field', 't_ok', 't_solid', 't_vlock', 't_col']
# regression limits, strong signal (cn 999), median over the four recordings x 2 seeds, ms to the first right field
LIMITS = {'cold': 80, 'retune:300': 80, 'drop:300:100': 40, 'drop:300:1500': 50, 'appear:500': 80, 'chan:300:150': 60}


def run(rec, ev, cn, seed, env):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('ARDSP_', 'RX_', 'RXB_'))}
    e.update(env)
    path = rec if os.path.exists(rec) else os.path.join(SESS, rxbench.RECS[rec][0])
    renv = rxbench.REC_ENV.get(rec, {})
    e.update({k: v for k, v in renv.items() if k not in env})
    p = subprocess.run([BIN, 'event', path, str(cn), str(seed)] + ev.split(':'), env=e, capture_output=True, text=True)
    if p.returncode: raise RuntimeError('%s %s: %s' % (rec, ev, p.stderr.strip()[-300:]))
    line = p.stdout.strip().splitlines()[-1]
    return rec, ev, cn, seed, {k: v for k, v in (t.split('=', 1) for t in line.split())}, line


def med(xs):
    xs = [x for x in xs]
    if not xs: return '-'
    miss = sum(1 for x in xs if x < 0)
    if miss * 2 > len(xs): return 'never'
    v = statistics.median([x if x >= 0 else 1e9 for x in xs])
    return '%.0f' % v


def main(argv):
    o = {'cn': [999, 12, 8], 'seeds': 2, 'recs': list(rxbench.DEFAULT_RECS), 'events': EVENTS, 'env': {}, 'j': os.cpu_count() or 4, 'csv': None, 'check': False}
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == '--cn': o['cn'] = [float(x) for x in argv[i + 1].split(',')]; i += 1
        elif a == '--seeds': o['seeds'] = int(argv[i + 1]); i += 1
        elif a == '--recs': o['recs'] = argv[i + 1].split(','); i += 1
        elif a == '--events': o['events'] = argv[i + 1].split(','); i += 1
        elif a == '--env': k, v = argv[i + 1].split('=', 1); o['env'][k] = v; i += 1
        elif a == '-j': o['j'] = int(argv[i + 1]); i += 1
        elif a == '--csv': o['csv'] = argv[i + 1]; i += 1
        elif a == '--check': o['check'] = True; o['cn'] = [999]; o['events'] = list(LIMITS)
        else: print(__doc__); return 2
        i += 1
    if not os.path.exists(BIN): print('build/rxbench missing: make build/rxbench'); return 2
    jobs = [(r, ev, cn, s, o['env']) for r in o['recs'] for ev in o['events'] for cn in o['cn'] for s in range(1, o['seeds'] + 1)]
    res = []
    with concurrent.futures.ThreadPoolExecutor(o['j']) as ex:
        for r in ex.map(lambda j: run(*j), jobs): res.append(r)
    if o['csv']:
        with open(o['csv'], 'w') as f:
            for r in res: f.write(r[5] + ' rec=%s\n' % r[0])
    print('%-16s %5s  %6s %6s %6s %6s %6s %6s %7s' % ('event', 'C/N', 'lock', 'field', 'ok', 'solid', 'vlock', 'col', 'false'))
    bad = 0
    for ev in o['events']:
        for cn in o['cn']:
            rs = [r[4] for r in res if r[1] == ev and r[2] == cn]
            row = [med([float(x.get(k, -1)) for x in rs]) for k in KEYS]
            fm = statistics.mean([float(x['false_ms']) for x in rs])
            print('%-16s %5s  %6s %6s %6s %6s %6s %6s %7.0f' % (ev, 'clean' if cn >= 900 else '%g' % cn, *row, fm))
            if o['check'] and ev in LIMITS:
                ok = row[2] not in ('never', '-') and float(row[2]) <= LIMITS[ev]
                if not ok: bad += 1; print('  OVER the limit: %s ms to the first right field (limit %d)' % (row[2], LIMITS[ev]))
    if o['check']: print('acqtest: %s' % ('FAIL' if bad else 'pass')); return 1 if bad else 0
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
