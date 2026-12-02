#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""Antenna-probe statistics of a raw stream recording (the rec hook, or stream.aar3 of a diagnostic capture; 0.1.0-beta4 and later, unless AA_REC_PROBE=0) (record word 7 = chain A's probe sum in
the low 16 bits, chain B's in the high 16 bits; 4 reads of each chain, |I| + |Q|, one probe per USB frame of 6 lines).
python -I probe_stats.py REC.bin
Prints: the two chains' levels (dB, relative to their median), how deep and how often each fades, how alike the two
are (correlation of the dB series), the chain in use (header), and what the one-frame-late decision costs: the share of
frames whose chain is more than 3 / 6 dB below the other's at the frame's own probe (a stand-in for 'had the switch
been made in time'), and the same for an ideal choice at that probe. A fast-fading channel (moving quad, multipath)
shows a large 'late' share: the case for per-line selection (research/reception/REPORT.txt, diversity tier b)."""
import sys, struct, math
if len(sys.argv) < 2: sys.exit(__doc__)
recs = []
with open(sys.argv[1], 'rb') as f:
    while True:
        h = f.read(32)
        if len(h) < 32: break
        w = struct.unpack('<8I', h)
        if w[0] != 0x33524141 or w[2] > 253: break
        f.seek(32 * w[2], 1)
        recs.append((w[1], (w[6] >> 16) & 1, w[7] & 0xffff, w[7] >> 16, w[3]))
pr = [(s, ch, a, b) for s, ch, a, b, _ in recs if a or b]
if len(pr) < 100: sys.exit('no probe words (a recording of 0.1.0-beta4 or later, stream mode 27 with antenna diversity)')
def db(x): return 20 * math.log10(max(x, 1))
A = [db(a) for _, _, a, _ in pr]; B = [db(b) for _, _, _, b in pr]
def med(v): s = sorted(v); return s[len(s) // 2]
ma, mb = med(A), med(B)
n = len(pr)
print('frames %d with probes %d; chain B in use %.1f %%' % (len(recs), n, 100.0 * sum(r[1] for r in recs) / len(recs)))
print('median probe: A %.1f dB, B %.1f dB (B - A %+.1f dB)' % (ma, mb, mb - ma))
for name, v, m in (('A', A, ma), ('B', B, mb)):
    for d in (6, 10, 15):
        print('  chain %s below its median by %2d dB: %5.2f %% of frames' % (name, d, 100.0 * sum(x < m - d for x in v) / n))
xa = sum(A) / n; xb = sum(B) / n
c = sum((a - xa) * (b - xb) for a, b in zip(A, B)) / math.sqrt(sum((a - xa) ** 2 for a in A) * sum((b - xb) ** 2 for b in B) + 1e-9)
print('correlation of the two chains\' dB levels: %.2f (0 = independent fading, the best case for diversity)' % c)
# the probe of frame i is taken in frame i-1 (it decides frame i); the header's chain of frame i is the decision.
# Lateness: compare the chosen chain's level at the NEXT probe (one frame later, i.e. during the frame) with the other's.
late3 = late6 = best3 = 0; m = 0
for i in range(n - 1):
    ch = pr[i][1]
    a1, b1 = A[i + 1] - ma, B[i + 1] - mb
    got, other = (b1, a1) if ch else (a1, b1)
    late3 += other - got > 3; late6 += other - got > 6; m += 1
print('frames whose chain was >3 dB / >6 dB worse than the other one frame later: %.1f %% / %.1f %%' % (100.0 * late3 / m, 100.0 * late6 / m))
# fade rate: crossings of median-10 dB per second (6 lines a frame, 15734 lines/s)
fps = 15734.0 / 6
for name, v, mm in (('A', A, ma), ('B', B, mb)):
    cr = sum(1 for i in range(1, n) if v[i - 1] >= mm - 10 > v[i])
    print('chain %s: fades below median-10 dB: %.1f per second (frames of %.0f us)' % (name, cr / (n / fps), 1e6 / fps))
