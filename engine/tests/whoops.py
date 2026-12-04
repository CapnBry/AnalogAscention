#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
# A tester's whoops (field report on 0.1.0-beta4, 2026-12-04: "long to lock, desyncs when I shake the whoop, the C03
# and the Air camera whoop do not lock at all"): two diagnostic captures of ~1 s each, C/N 25 and 33 dB, replayed with
# the receiver's settings through build/rxfile. Their transmitters have no clamp (the line's level wanders with the
# picture by up to ~0.9 of the sync height) and a pre-shoot before the sync edge (a dip of up to 6 MHz); beta4 took
# that for fades (43 a second, the picture held, the lock lost 3 times a second) and never found the vertical
# interval (the picture rolled), and its line loop fell back to the template ~50 times a second (no picture flag).
# Limits: the lock held, no fade, the vertical interval found, the picture flag within 200 ms of the start and kept.
# The captures (16 MB each) are not in the repository: AA_TESTER_DIR=DIR, by default
# /mnt/h/AscentAnalog-scratch/tester1; without them the test is skipped (and says so).
#   python3 -I engine/tests/whoops.py [-v]
import os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RX = os.path.join(ROOT, 'build', 'rxfile')
DIR = os.environ.get('AA_TESTER_DIR', '/mnt/h/AscentAnalog-scratch/tester1')
# the receiver's settings in the captures (info.txt): sweep receive, boot check at 1.5 MHz, fade hold 1 s, weak-signal
# assist on, the weak-signal decoder's parts as settings version 6 has them
ENV = {'ARDSP_SWEEP': '1', 'ARDSP_BOOTCHK_MHZ': '1.5', 'ARDSP_HOLD': '1000', 'ARDSP_WEAK': '1', 'RX_WEAKDEC': '1,1,1',
       'RX_LOCKLOG': '1', 'RX_FADES': '1', 'ARDSP_DEBUG': '1'}
# capture: hsync % at least, picture flag (locked with sync edges and levels) first on by ms, its share of the stream
CASES = [('AnalogAscention_diag_20261204_020512', 96.0, 150, 80.0),
         ('AnalogAscention_diag_20261204_020656', 89.0, 200, 50.0)]
LINE_MS = 63.556e-3


def run(path):
    e = {k: v for k, v in os.environ.items() if not k.startswith(('ARDSP_', 'RX_'))}
    e.update(ENV)
    p = subprocess.run([RX, path, '/tmp/whoops', '0'], env=e, capture_output=True, text=True)
    if p.returncode: raise RuntimeError(p.stderr[-300:])
    out, err = p.stdout, p.stderr
    m = re.search(r'hsync \d+ = (\d+)%.*broad (\d+).*hlost (\d+)', out)
    r = {'hsync': float(m.group(1)), 'broad': int(m.group(2)), 'hlost': int(m.group(3)),
         'fades': int(re.search(r'fades (\d+)', out).group(1)),
         'fallbacks': err.count('back to the template'), 'afresh': err.count('acquired afresh')}
    # the picture flag: the stream time of the first "solid 1" and the share of the stream it is on
    ev = [(float(t), int(s)) for t, s in re.findall(r'lockev frame \d+ t ([\d.]+) lines: locked \d solid (\d)', out)]
    tot = float(re.search(r'locksum: ([\d.]+) s', out).group(1)) * 1e3 / LINE_MS
    first, on, t_on = None, 0.0, None
    for t, s in ev:
        if s and t_on is None: t_on = t; first = t if first is None else first
        if not s and t_on is not None: on += t - t_on; t_on = None
    if t_on is not None: on += tot - t_on
    r['pic_ms'] = first * LINE_MS if first is not None else -1
    r['pic_share'] = 100.0 * on / tot if tot else 0
    return r


def main():
    verbose = '-v' in sys.argv
    paths = [os.path.join(DIR, c, 'stream.aar3') for c, *_ in CASES]
    if not all(os.path.exists(p) for p in paths):
        print('whoops: the tester captures are not in %s (AA_TESTER_DIR): skipped' % DIR); return 0
    if not os.path.exists(RX):
        print('whoops: build/rxfile missing (make tools)'); return 1
    bad = 0
    for (c, hs, pic_ms, share), p in zip(CASES, paths):
        r = run(p)
        fails = []
        if r['hsync'] < hs: fails.append('hsync %.0f %% < %.0f' % (r['hsync'], hs))
        if r['hlost']: fails.append('lock lost %d times' % r['hlost'])
        if r['fades']: fails.append('%d fades on a strong signal' % r['fades'])
        if r['broad'] < 40: fails.append('vertical interval seen on %d lines' % r['broad'])
        if r['fallbacks'] > 5: fails.append('%d fall-backs to the template' % r['fallbacks'])
        if r['pic_ms'] < 0 or r['pic_ms'] > pic_ms: fails.append('picture flag at %.0f ms (limit %d)' % (r['pic_ms'], pic_ms))
        if r['pic_share'] < share: fails.append('picture flag on %.0f %% of the stream (limit %.0f)' % (r['pic_share'], share))
        print('whoops %s: hsync %.0f %%, hlost %d, fades %d, broad %d, fall-backs %d, picture flag at %.0f ms, on %.0f %%: %s'
              % (c[-6:], r['hsync'], r['hlost'], r['fades'], r['broad'], r['fallbacks'], r['pic_ms'], r['pic_share'],
                 'ok' if not fails else 'FAIL (' + '; '.join(fails) + ')'))
        if verbose: print('   ', r)
        bad += bool(fails)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
