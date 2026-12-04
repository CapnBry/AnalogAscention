"""PC: the native sample grid at code 3 from DMA reads with the measured deterministic read timing (run 1 / run 4):
read n of a block at 24 n + 10 x (hiccups so far: after read 15, then every 15) + 96 - 24 per block boundary.
Fit the hold period H and phase by the repeats (equal neighbours)."""
import sys
import numpy as np
from lab import records, iq
from ana1 import actions

def times(n, blk):
    t = np.zeros(n); j = np.arange(n)
    pos = j % blk; b = j // blk
    hic = np.where(pos >= 16, (pos - 16) // 15 + 1, 0)
    return 24.0 * pos + 10.0 * hic + b * (24.0 * (blk - 1) + 10.0 * ((blk - 1 - 16) // 15 + 1) + 96.0)

def fit(t, rep):
    best = (0, 0, 0)
    for H in np.arange(35.50, 36.00, 0.002):
        for ph in np.arange(0, H, 1.0):
            k = np.floor((t - ph) / H); pr = k[1:] == k[:-1]
            s = np.mean(pr == rep)
            if s > best[0]: best = (s, H, ph)
    return best

acts = actions(sys.argv[2]); code = None
for kind, tag, st, w in records(sys.argv[1]):
    a = acts[tag]
    if kind == 3:
        if a.startswith('code='): code = int(a[5:])
        continue
    if kind != 1 or st or code != 3 or 'a_b4095' not in a: continue
    d = w[16:]; x = iq(d, 0); rep = x[1:] == x[:-1]
    t = times(len(d), 4095)
    s, H, ph = fit(t[:4095], rep[:4094])
    # refine over all blocks
    best = (0, 0, 0)
    for HH in np.arange(H - 0.01, H + 0.01, 0.0002):
        for p in np.arange(ph - 2, ph + 2, 0.25):
            k = np.floor((t - p) / HH); sc = np.mean((k[1:] == k[:-1]) == rep)
            if sc > best[0]: best = (sc, HH, p)
    print('%s code 3: hold H = %.4f cycles (%.4f MS/s), phase %.2f; repeats predicted right %.4f (block 1 only: %.4f, H %.3f)' % (
        a.split('/')[-1][:12], best[1], 400 / best[1], best[2], best[0], s, H))
