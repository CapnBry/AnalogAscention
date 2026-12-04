"""k53cmp.py TRUTH.k OUT.k REC.bin: dtl4's native steps (tl4test OUT.k, a byte per read) against the synthetic stream's
truth (rxbench RXB_TRUTH). Prints: k wrong (reads), the count against the truth (reads whose native index is off, slip
events = the running difference changing, by where: at a unit change after an A unit / after a B unit / inside a unit),
from the second frame on."""
import sys, struct, numpy as np
t = np.fromfile(sys.argv[1], np.uint8).astype(np.int64); o = np.fromfile(sys.argv[2], np.uint8).astype(np.int64)
d = open(sys.argv[3], 'rb').read(); p = 0; starts = []; isb = []; r = 0
while p + 16 <= len(d):
    ln = struct.unpack_from('<I', d, p + 4)[0]; f = d[p + 16:p + 16 + ln]; p += 16 + ln
    k = struct.unpack_from('<I', f, 8)[0]; lvl = f[27]; mode = f[24]
    if lvl >= 4 and mode == 53:
        c = f[25]; u0 = 1008 if c & 1 else 2016
        starts += [r, r + u0]; isb += [c & 1, c >> 1 & 1]
    else:
        starts.append(r); isb.append(0)
    r += k
n = min(len(t), len(o)); t = t[:n]; o = o[:n]
s0 = 4032
dif = np.cumsum(o) - np.cumsum(t); dif -= dif[s0]
kw = (o[s0:] != t[s0:]).mean()
off = (dif[s0:] != 0).mean()
ev = np.flatnonzero(np.diff(dif[s0:]) != 0) + s0 + 1          # reads where the running difference changed
st = np.array(starts); sb = np.array(isb)
# classify each slip by the nearest unit start at or before it (within 40 reads: at the change)
cls = {'afterA': 0, 'afterB': 0, 'inside': 0}
for e in ev:
    i = np.searchsorted(st, e, 'right') - 1
    if i >= 1 and e - st[i] <= 40: cls['afterB' if sb[i - 1] else 'afterA'] += 1
    else: cls['inside'] += 1
nchg = len(st) - 1; nB = int(sb[:-1].sum())
big = np.abs(dif[s0:]).max() if n > s0 else 0
print('reads %d, unit changes %d (%d after B) | k wrong %.4f %%, count off %.3f %% of reads (max %d natives), slips %d: after A %d, after B %d, inside %d' % (
    n - s0, nchg, nB, 100 * kw, 100 * off, big, len(ev), cls['afterA'], cls['afterB'], cls['inside']))
