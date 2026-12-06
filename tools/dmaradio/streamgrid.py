"""PC: is the stream's read timing inside a 1024-item block the lab's exact model? Code-3 stream recording (repeats):
per block, fit the native-grid phase with the model (24 cycles, +10 after read 15 and every 15) and with a uniform
grid (24.766 cycles), and count how much of the repeat pattern each predicts. python streamgrid.py REC [frames]"""
import sys
import numpy as np
from rd2 import load
H = 250 / 7
D = int(sys.argv[3]) if len(sys.argv) > 3 else 1024
fr, x = load(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 3000)
first = fr['first'].astype(np.int64); k = fr['k'].astype(np.int64)
idx = np.concatenate([np.arange(f, f + kk) for f, kk in zip(first, k)])
pos = idx % D; blk = idx // D
hic = np.where(pos >= 16, (pos - 16) // 15 + 1, 0)
tm = 24.0 * pos + 10.0 * hic; tu = 24.766 * pos
res = []
for b in np.unique(blk)[1:-1]:
    m = np.flatnonzero(blk == b)
    if len(m) != D or np.any(np.diff(idx[m]) != 1): continue
    xb = x[m]; rep = xb[1:] == xb[:-1]
    out = []
    for t in (tm[m], tu[m]):
        best = 0
        for ph in np.arange(0, H, 0.5):
            kk = np.floor((t - ph) / H); best = max(best, np.mean((kk[1:] == kk[:-1]) == rep))
        out.append(best)
    # also: model with a free per-read rate (stretch) to see bus-slowed blocks
    best = (0, 0)
    for st in np.arange(0.990, 1.0101, 0.001):
        for ph in np.arange(0, H, 0.5):
            kk = np.floor((tm[m] * st - ph) / H); s = np.mean((kk[1:] == kk[:-1]) == rep)
            if s > best[0]: best = (s, st)
    res.append(out + list(best))
    if len(res) >= 300: break
r = np.array(res)
print('%s: %d blocks; repeats predicted by the lab model %.4f (min %.4f), by a uniform grid %.4f; with a free stretch %.4f, stretch %.4f sd %.4f' % (
    sys.argv[1].split('/')[-1], len(r), r[:, 0].mean(), r[:, 0].min(), r[:, 1].mean(), r[:, 2].mean(), r[:, 3].mean(), r[:, 3].std()))
print('fraction of blocks with the model >= 0.98: %.3f; >= 0.95: %.3f' % (np.mean(r[:, 0] >= 0.98), np.mean(r[:, 0] >= 0.95)))
