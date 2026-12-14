#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""Summary of AnalogAscention reception logs (the .csv written next to a recording, or with Reception log: ALWAYS).
usage: python3 -I tools/rxlog_stats.py LOG.csv [LOG2.csv ...] [--seconds]
Per log, and per stretch with the same options (the log notes every change of options): duration, lock, C/N, line
sync, losses, both antennas' levels and fades, how often the diversity choice was late, the weak-signal assist and the
fade hold. --seconds also prints one line per second (time from the start of the log = time into the recording)."""
import sys, math, csv

def pct(v, q):
    if not v: return float('nan')
    s = sorted(v); return s[min(len(s) - 1, int(q * (len(s) - 1) + 0.5))]

def db(x): return 20 * math.log10(x) if x > 0 else float('nan')

def summary(rows, label):
    if not rows: return
    n = len(rows); t0, t1 = rows[0]['t_s'], rows[-1]['t_s']; dur = max(t1 - t0, 1e-9)
    f = lambda k: [r[k] for r in rows]
    locked = sum(f('locked')) / n * 100
    cn = [r['cn_db'] for r in rows if r['locked']]
    print('  %s: %.1f s, %d fields' % (label, dur, n))
    print('    locked %.1f %% of fields; lock losses %d; C/N while locked: median %.1f dB, 10 %% below %.1f dB, min %.1f dB'
          % (locked, rows[-1]['hlost_total'] - rows[0]['hlost_total'], pct(cn, 0.5), pct(cn, 0.1), min(cn) if cn else float('nan')))
    for thr in (16, 11, 9):
        print('    time with C/N below %2d dB: %5.1f %%' % (thr, 100.0 * sum(1 for r in rows if r['cn_db'] < thr) / n))
    hs = f('hsync_pct')
    print('    line sync: mean %.1f %%, worst field %.1f %%; lines coasted %d' % (sum(hs) / n, min(hs), sum(f('coasted'))))
    print('    stream frames %d, lost %d, dropped (receiver behind) %d; display: %d fields dropped, %d refreshes repeated'
          % (sum(f('frames')), sum(f('frames_lost')), sum(f('blocks_dropped')), sum(f('display_dropped')), sum(f('display_repeated'))))
    pa = [r['probe_a'] for r in rows if r['probe_a'] > 0]; pb = [r['probe_b'] for r in rows if r['probe_b'] > 0]
    if pa and pb:
        da = [db(x) for x in pa]; dbb = [db(x) for x in pb]
        m = min(len(da), len(dbb)); xa, xb = sum(da[:m]) / m, sum(dbb[:m]) / m
        num = sum((a - xa) * (b - xb) for a, b in zip(da[:m], dbb[:m])); den = math.sqrt(sum((a - xa) ** 2 for a in da[:m]) * sum((b - xb) ** 2 for b in dbb[:m]))
        print('    antennas: B used %.1f %% of the time, %.1f switches a second; probe levels A %.1f dB, B %.1f dB (median, B - A %+.1f dB);'
              ' correlation of their levels field by field %.2f'
              % (sum(f('chain_b_pct')) / n, sum(f('switches')) / dur, pct(da, 0.5), pct(dbb, 0.5), pct(dbb, 0.5) - pct(da, 0.5), num / den if den > 0 else float('nan')))
        print('    fades (probe 10 dB below the running level): A %.2f %%, B %.2f %%, both at once %.2f %% of the probes'
              % (sum(f('fade_a_pct')) / n, sum(f('fade_b_pct')) / n, sum(f('fade_both_pct')) / n))
        late = [r['late_pct'] for r in rows if r['late_pct'] >= 0]
        if late:
            print('    the per-frame choice was over 3 dB worse than the other antenna one frame later in %.1f %% of the frames'
                  ' (what per-line switching would fix)' % (sum(late) / len(late)))
    if 'sync_tip_mhz' in rows[0]:
        tips = [r['sync_tip_mhz'] for r in rows if r['locked']]
        notch = [r for r in rows if abs(r['sync_tip_mhz']) < 0.35 and r['cn_db'] > 0]
        print('    sync tip from the LO (locked): median %+.2f MHz, 10 %% below %+.2f, 90 %% below %+.2f; on the notch (within 0.35 MHz)'
              ' %.1f %% of fields; AFC %+d .. %+d kHz'
              % (pct(tips, 0.5), pct(tips, 0.1), pct(tips, 0.9), 100.0 * len(notch) / n, min(f('afc_khz')), max(f('afc_khz'))))
    w = sum(f('weak_assist'))
    print('    weak-signal assist acting %.1f %% of the time; fade hold held %d stream frames (%.0f ms)' % (100.0 * w / n, sum(f('held_frames')), sum(f('held_frames')) * 0.38))
    if 'sync_miss_run' in rows[0]:                       # (the fast decoder's columns, logs from 0.1.0-beta9 on)
        runs = [r for r in rows if r['locked'] and r['sync_miss_run'] >= 0]
        if runs:
            ln = [r['sync_miss_run'] for r in runs]
            long_ = [r for r in runs if r['sync_miss_run'] >= 18]
            print('    fast decoder: the fade hold kept %d picture rows; longest run of lines without a sync pulse in a field: median %d, 90 %% below %d,'
                  ' max %d; fields with a run of 18 or more lines %.1f %% (25 or more: %.1f %%)'
                  % (sum(f('held_rows')), pct(ln, 0.5), pct(ln, 0.9), max(ln), 100.0 * len(long_) / len(runs),
                     100.0 * sum(1 for r in runs if r['sync_miss_run'] >= 25) / len(runs)))
            if long_:
                at = [r['sync_miss_line'] for r in long_ if r['sync_miss_line'] >= 0]
                if at:
                    bands = {}
                    for a in at: bands[int(a) // 10] = bands.get(int(a) // 10, 0) + 1
                    top = sorted(bands.items(), key=lambda kv: -kv[1])[:3]
                    print('      where those runs began (field line): median %d; most often %s'
                          % (pct(at, 0.5), ', '.join('%d - %d (%d fields)' % (10 * b, 10 * b + 9, k) for b, k in top)))

def read(fn):
    segs = []; opts = 'options: (none noted)'; rows = []; head = []
    with open(fn, newline='') as fh:
        lines = fh.read().splitlines()
    hdr = None
    for ln in lines:
        if ln.startswith('#'):
            if ln.startswith('# options:'):
                if rows: segs.append((opts, rows)); rows = []
                opts = ln[2:]
            else: head.append(ln[2:])
            continue
        if hdr is None: hdr = ln.split(','); continue
        v = ln.split(',')
        if len(v) != len(hdr): continue
        r = {}
        for k, x in zip(hdr, v):
            if k == 'std': r[k] = x
            else:
                try: r[k] = float(x)
                except ValueError: r[k] = 0.0
        rows.append(r)
    if rows: segs.append((opts, rows))
    return head, segs

def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if not args: sys.exit(__doc__)
    per_s = '--seconds' in sys.argv
    for fn in args:
        head, segs = read(fn)
        print(fn)
        for h in head: print('  ' + h)
        allrows = [r for _, rs in segs for r in rs]
        if len(segs) > 1: summary(allrows, 'whole log')
        for o, rs in segs: summary(rs, o)
        if per_s and allrows:
            print('  per second: t, locked %, C/N, sync %, B %, switches, fade A/B/both %, late %, held')
            t = allrows[0]['t_s']; cur = []
            for r in allrows + [None]:
                if r is None or r['t_s'] >= t + 1.0:
                    if cur:
                        k = len(cur); g = lambda key: sum(x[key] for x in cur) / k
                        print('  %7.1f %5.0f %5.1f %5.1f %5.1f %4d %5.1f %5.1f %5.1f %5.1f %4d' % (t, 100 * g('locked'), g('cn_db'), g('hsync_pct'), g('chain_b_pct'), sum(x['switches'] for x in cur),
                              g('fade_a_pct'), g('fade_b_pct'), g('fade_both_pct'), max(g('late_pct'), -1), sum(x['held_frames'] for x in cur)))
                    if r is None: break
                    t += 1.0 * max(1, int(r['t_s'] - t)); cur = []
                cur.append(r)

if __name__ == '__main__':
    main()
