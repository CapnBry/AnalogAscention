"""PC: run 3 (box/run3.sh): the VTX carrier swept across the step filter by the LO, codes 4, 5, 3, chain A, gain 85.
Per code and LO offset (carrier - LO): tap power, and the averaged spectrum of the 16.15 MS/s DMA reads."""
import re, sys
import numpy as np
from lab import records, iq
from ana1 import actions
acts = actions(sys.argv[2])
code, lo = None, None
P = {}; S = {}
for kind, tag, st, w in records(sys.argv[1]):
    a = acts[tag]
    if kind == 3:
        if a.startswith('code='): code = int(a[5:])
        if a.startswith('lo='): lo = int(a[3:])
        continue
    if kind != 1 or st: continue
    x = iq(w[16:], 0); x = x - x.mean()
    off = (5740000 - lo) / 1000.0
    P.setdefault((code, off), []).append(np.mean(np.abs(x) ** 2))
    X = np.abs(np.fft.fftshift(np.fft.fft(x[:12288 // 1024 * 1024 - 1024].reshape(-1, 1024) * np.hanning(1024), axis=1), axes=1)) ** 2
    S.setdefault((code, off), []).append(X.mean(0))
np.savez('../data/ana3.npz', keys=np.array(list(S.keys())), spec=np.array([np.mean(v, 0) for v in S.values()]),
         pw=np.array([np.mean(P[k]) for k in S.keys()]))
offs = sorted(set(k[1] for k in P))
print('carrier-LO MHz | power dB (codes 4 5 3)')
for o in offs:
    print('%+5.0f ' % o + ' '.join('%7.2f' % (10 * np.log10(np.mean(P[(c, o)]))) if (c, o) in P else '   -   ' for c in (4, 5, 3)))
