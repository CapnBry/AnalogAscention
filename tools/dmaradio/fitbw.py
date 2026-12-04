"""PC: filter edge per code from run 3 (power vs carrier offset), with the signal's own spectrum (code 4, carrier near
the LO, 16.15 MS/s reads) as the model's signal. Filter model: flat, raised-cosine edges at +-F (-6 dB), width w."""
import numpy as np
z = np.load('../data/ana3.npz'); keys = z['keys']; spec = z['spec']; pw = z['pw']
FS = 400 / 24.69
f = (np.arange(1024) - 512) * FS / 1024
def get(c, o):
    for k, s, p in zip(keys, spec, pw):
        if k[0] == c and k[1] == o: return s, p
ref, _ = get(4, 1.0)
noise = np.median(ref[(np.abs(f) > 7.5)])
S = np.clip(ref - noise, 0, None); fs = f + 1.0   # signal in frequency relative to the carrier (carrier at LO+1)
print('signal: 90 %% of its power within %.1f..%.1f MHz of the carrier' % tuple(np.interp([0.05, 0.95], np.cumsum(S) / S.sum(), fs)))
def H(x, F, w):
    a = np.abs(x); h = np.ones_like(a)
    t = (a > F - w / 2) & (a < F + w / 2); h[t] = 0.5 * (1 + np.cos(np.pi * (a[t] - (F - w / 2)) / w)); h[a >= F + w / 2] = 0
    return h
for c in (3, 4):
    offs = np.array(sorted(set(k[1] for k in keys if k[0] == c)))
    P = np.array([get(c, o)[1] for o in offs])
    n0 = np.median(np.sort(P)[:4]); sig = P - n0; sig = sig / sig.max()
    best = None
    for F in np.arange(3, 13, 0.05):
        for w in (0.3, 0.6, 1.0, 1.5, 2.0):
            pred = np.array([np.sum(S * H(fs + o, F, w)) for o in offs]); pred /= pred.max()
            e = np.sum((pred - sig) ** 2)
            if best is None or e < best[0]: best = (e, F, w)
    print('code %d: -6 dB edge +-%.2f MHz (transition %.1f MHz), rms misfit %.3f' % (c, best[1], best[2], np.sqrt(best[0] / len(offs))))
