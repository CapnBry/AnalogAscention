"""PC: where the stream's in-block timing departs from the lab model (code-3 stream recording): best grid phase per
window of W reads along each block, and the phase steps between windows (in cycles, mod the native hold 250/7)."""
import sys
import numpy as np
from rd2 import load
H = 250 / 7; W = int(sys.argv[3]) if len(sys.argv) > 3 else 48
fr, x = load(sys.argv[1], int(sys.argv[2]))
first = fr['first'].astype(np.int64); k = fr['k'].astype(np.int64)
idx = np.concatenate([np.arange(f, f + kk) for f, kk in zip(first, k)])
pos = idx % 1024; blk = idx // 1024
hic = np.where(pos >= 16, (pos - 16) // 15 + 1, 0); tm = 24.0 * pos + 10.0 * hic
steps = []; nwin = 0; good = 0
for b in np.unique(blk)[1:-1][:400]:
    m = np.flatnonzero(blk == b)
    if len(m) != 1024: continue
    xb = x[m]; t = tm[m]; phs = []
    for w0 in range(0, 1024 - W, W):
        sl = slice(w0, w0 + W + 1); rep = xb[sl][1:] == xb[sl][:-1]
        sc = []
        for ph in np.arange(0, H, 0.25):
            kk = np.floor((t[sl] - ph) / H); sc.append(np.mean((kk[1:] == kk[:-1]) == rep))
        sc = np.array(sc); phs.append((np.argmax(sc) * 0.25, sc.max())); nwin += 1; good += sc.max() >= 0.99
    for a, c in zip(phs[:-1], phs[1:]):
        if a[1] >= 0.99 and c[1] >= 0.99:
            d = (c[0] - a[0]) % H
            steps.append(d)
steps = np.array(steps)
print('windows %d, with a phase fitting >= 99 %%: %.3f' % (nwin, good / nwin))
v, n = np.unique(np.round(steps), return_counts=True)
print('phase steps between neighbouring windows (cycles mod %.3f): %s' % (H, ' '.join('%g:%d' % (a, b) for a, b in zip(v, n) if b > 3)))
