"""PC: the stream's hardware stamps (level-2 frames: BB+0xe90 read by the DMA after each 1024-item block) against the
items, and the frames' software stamps (mcycle at DAR) against the items. python stamps.py REC [REC...]"""
import sys
import numpy as np
from rd2 import load
P = 1703937   # e90 period, 100 MHz ticks (the BB frame timer resets every 17.039 ms; measured 2026-12-04)
for path in sys.argv[1:]:
    fr, _ = load(path, samples=False)
    m = fr['sit'] > 0
    sit = fr['sit'][m].astype(np.int64); e = fr['e90'][m].astype(np.int64)
    u = np.unique(sit, return_index=True)[1]; sit, e = sit[u], e[u]
    de = np.diff(e); de[de < 0] += P
    t = np.concatenate([[0], np.cumsum(de)]) * 4.0          # cycles
    blk = (sit - sit[0]) / 1024.0
    A = np.vstack([blk, np.ones_like(blk)]).T; c = np.linalg.lstsq(A, t, rcond=None)[0]; r = t - A @ c
    tp = np.unwrap(fr['tpos'].astype(np.int64), period=2**32).astype(float); pr = np.unwrap(fr['prod'].astype(np.int64), period=2**32).astype(float)
    cs = np.polyfit(pr, tp, 1); rs = tp - np.polyval(cs, pr)
    print('%s: %d frames, level %s' % (path.split('/')[-1], len(fr['seq']), set(fr['level'])))
    print('  hardware stamps: %d blocks, %.3f cycles per 1024-item block (%.4f a read incl. the stamp), residual sd %.1f p2p %.1f cycles' % (
        len(t), c[0], c[0] / 1024, r.std(), np.ptp(r)))
    d = np.diff(t) / np.diff(blk)
    v, n = np.unique(np.round(d), return_counts=True); top = np.argsort(-n)[:6]
    print('  per-block durations (cycles:count):', ' '.join('%g:%d' % (v[i], n[i]) for i in sorted(top)), ' min %g max %g' % (d.min(), d.max()))
    print('  software stamps (mcycle vs DAR items): %.4f cycles a read, residual sd %.0f p2p %.0f' % (cs[0], rs.std(), np.ptp(rs)))
    print('  radio CPU %.1f %%, lost %d, bad %d, maxgap %d cyc' % (100.0 * (fr['busy'][-1] - fr['busy'][0]) / (tp[-1] - tp[0]), fr['lost'][-1] - fr['lost'][0], fr['bad'][-1], fr['maxgap'].max() * 16))
