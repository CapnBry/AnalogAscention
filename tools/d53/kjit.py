"""kjit.py TRUTH OUT: dtl4's native count less the truth's, against its own running median over 16000 reads (~1 field
of 16 lines): the reads off by 1 / 2+ natives (a native = 59.5 ns), sampled every 50th read"""
import sys, numpy as np
t = np.fromfile(sys.argv[1], np.uint8).astype(np.int64); o = np.fromfile(sys.argv[2], np.uint8).astype(np.int64)
n = min(len(t), len(o)); dif = (np.cumsum(o[:n]) - np.cumsum(t[:n]))[4032::50]
W = 320; out = []
for i in range(0, len(dif) - W, W // 4):
    seg = dif[i:i + W]; out.append(seg - np.median(seg))
x = np.concatenate(out)
print('off 0: %.1f %%, +-1: %.1f %%, +-2..: %.1f %%, sd %.2f natives (%.0f ns)' % (100 * (x == 0).mean(), 100 * (abs(x) == 1).mean(), 100 * (abs(x) >= 2).mean(), x.std(), 59.5 * x.std()))
