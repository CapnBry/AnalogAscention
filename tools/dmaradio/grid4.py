"""PC: the native grid at codes 4 and 5 (run 4, noise, LO 100 MHz off the VTX): no repeats there, so the grid is found
from the noise correlation of neighbouring reads, grouped by their native lag under a hypothesised period H and phase."""
import sys
import numpy as np
from lab import records, iq
from ana1 import actions
from grid import times

def contrast(t, x, H, ph):
    k = np.floor((t - ph) / H); L = (k[1:] - k[:-1]).astype(int)
    c = np.real(x[1:] * np.conj(x[:-1])) / np.mean(np.abs(x) ** 2)
    out = {}
    for l in np.unique(L):
        m = L == l
        if m.sum() > 200: out[l] = (c[m].mean(), m.sum())
    vals = [v[0] for v in out.values()]
    return (max(vals) - min(vals)) if len(vals) > 1 else 0, out

acts = actions(sys.argv[2]); code = None; data = {}
for kind, tag, st, w in records(sys.argv[1]):
    a = acts[tag]
    if kind == 3:
        if a.startswith('code='): code = int(a[5:])
        continue
    if kind == 1 and not st and 'a_b4095' in a:
        data.setdefault(code, []).append(w[16:])
for code in sorted(data):
    for H0, nm in ((35.7143, '11.2'), (17.8571, '22.4'), (8.92857, '44.8')):
        res = []
        for d in data[code]:
            x = iq(d, 0); x = x - x.mean(); t = times(len(d), 4095)
            best = max((contrast(t, x, H0, ph)[0], ph) for ph in np.arange(0, H0, 0.5))
            res.append(best)
        cs = [r[0] for r in res]
        d = data[code][0]; x = iq(d, 0); x = x - x.mean(); t = times(len(d), 4095)
        _, groups = contrast(t, x, H0, res[0][1])
        print('code %d, native %s MS/s: best contrast per run %s; run 0 groups (lag: corr, n) %s' % (
            code, nm, ' '.join('%.3f' % c for c in cs), {k: ('%.3f' % v[0], v[1]) for k, v in groups.items()}))
    # control: a wrong period
    res = []
    for d in data[code][:3]:
        x = iq(d, 0); x = x - x.mean(); t = times(len(d), 4095)
        res.append(max(contrast(t, x, 17.5, ph)[0] for ph in np.arange(0, 17.5, 0.5)))
    print('code %d, control H 17.5: %s' % (code, ' '.join('%.3f' % c for c in res)))
