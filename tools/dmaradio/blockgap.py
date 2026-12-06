"""PC: level-2 stream recording at code 3 (repeats): how well the per-block hardware stamp (BB+0xe90, read by the DMA
between blocks) fixes the time of the reads around it. For each block, the native-grid phase is fitted from the repeat
pattern of its first and of its last R reads (lab read model inside the block); then the spread (circular, mod the
hold 250/7 cycles) of stamp time minus fitted read time, before and after the stamp, over all blocks.
Also the total gap per boundary in holds. python blockgap.py REC DBLK [frames]"""
import sys
import numpy as np
from rd2 import load
H = 250 / 7; P = 1703937; R = 256
D = int(sys.argv[2])
fr, x = load(sys.argv[1], int(sys.argv[3]) if len(sys.argv) > 3 else 100000)
first = fr['first'].astype(np.int64); k = fr['k'].astype(np.int64)
idx = np.concatenate([np.arange(f, f + kk) for f, kk in zip(first, k)])
def model(pos):
    hic = np.where(pos >= 16, (pos - 16) // 15 + 1, 0); return 24.0 * pos + 10.0 * hic
def phase(xs, t):
    rep = xs[1:] == xs[:-1]; best = (-1, 0)
    for ph in np.arange(0, H, 0.25):
        kk = np.floor((t - ph) / H); s = np.mean((kk[1:] == kk[:-1]) == rep)
        if s > best[0]: best = (s, ph)
    return best
# stamps: S (item index) -> e90, unwrapped to cycles
m = fr['sit'] > 0; sit = fr['sit'][m]; e = fr['e90'][m].astype(np.int64)
u = np.unique(sit, return_index=True)[1]; sit, e = sit[u], e[u]
de = np.diff(e); de[de < 0] += P; tau = 4.0 * np.concatenate([[0], np.cumsum(de)])
wr = np.concatenate([[0], np.cumsum(np.diff(e) < 0)])
st = dict(zip(sit.tolist(), tau)); seg = dict(zip(sit.tolist(), wr))
pos_of = {v: i for i, v in enumerate(idx.tolist())}
pre, post, sc, sg = [], [], [], []
for S, ts in st.items():
    a0, b0 = S - R, S + R
    if a0 not in pos_of or b0 not in pos_of: continue
    ia, ib = pos_of[a0], pos_of[S]
    if idx[ia + R - 1] != S - 1 or idx[ib + R - 1] != S + R - 1: continue
    xa = x[ia:ia + R]; ta = model(np.arange(D - R, D)) - model(np.array([D - 1]))[0]   # time relative to the last read
    xb = x[ib:ib + R]; tb = model(np.arange(0, R))                                      # relative to the first read
    sa, pa = phase(xa, ta); sb, pb = phase(xb, tb)
    sc.append((sa, sb)); sg.append(seg[S])
    pre.append((ts - pa) % H)     # stamp minus last read (mod H, up to a constant)
    post.append((pb - ts) % H)    # first read minus stamp (mod H, up to a constant)
pre, post, sc, sg = np.array(pre), np.array(post), np.array(sc), np.array(sg)
def circ(v):
    z = np.exp(2j * np.pi * v / H); m_ = np.angle(z.mean()) * H / (2 * np.pi) % H
    d = (v - m_ + H / 2) % H - H / 2; return m_, d.std(), np.percentile(np.abs(d), 95)
print('%s: %d boundaries with stamps (fit scores before %.3f after %.3f)' % (sys.argv[1].split('/')[-1], len(pre), sc[:, 0].mean(), sc[:, 1].mean()))
for nm, v in (('stamp - last read', pre), ('first read - stamp', post), ('whole gap (first - last)', (pre + post) % H)):
    mm, sd, p95 = circ(v)
    print('  %-26s mod %.3f: mean %.1f, sd %.1f cycles, 95 %% within +-%.1f' % (nm, H, mm, sd, p95))
# within one e90 period (no unwrap): spread of each side around its own segment's mean
for nm, v in (('stamp - last read', pre), ('first read - stamp', post)):
    sds = []; good = sc[:, 0 if nm.startswith('stamp') else 1] >= 0.97
    for g in np.unique(sg):
        mm = (sg == g) & good
        if mm.sum() >= 8: sds.append(circ(v[mm])[1])
    print('  %-26s within an e90 period (fit >= 0.97): sd %.1f cycles (median over %d periods)' % (nm, np.median(sds), len(sds)))
