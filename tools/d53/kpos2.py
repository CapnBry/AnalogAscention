"""kpos2.py SCHED TRUTH OUT: B-unit k errors by the read's place in its group and by the group's length"""
import sys, struct, numpy as np, collections
d = open(sys.argv[1], 'rb').read(); p = 0; sp = []; ub = []
while p < len(d):
    a, n = struct.unpack_from('<II', d, p); v = np.frombuffer(d, np.uint16, n, p + 8) // 2; p += 8 + 2 * n
    u0 = 1008 if a & 1 else 2016; b = np.zeros(n, int); b[:u0] = a & 1; b[u0:] = a >> 1 & 1; sp.append(v); ub.append(b)
sp = np.concatenate(sp); ub = np.concatenate(ub)
t = np.fromfile(sys.argv[2], np.uint8).astype(int); o = np.fromfile(sys.argv[3], np.uint8).astype(int)
n = min(len(t), len(o)); sp, ub, t, o = sp[:n], ub[:n], t[:n], o[:n]; w = (t != o)
# group: from a read after a non-24 spacing to the next one; place = index in group, glen = its length
brk = np.flatnonzero(sp != 24); gs = np.zeros(n, int); gl = np.zeros(n, int)
for a, b in zip(brk[:-1], brk[1:]): gs[a:b] = np.arange(b - a); gl[a:b] = b - a
for u in (0, 1):
    m = (ub == u) & (np.arange(n) > 4032)
    print('AB'[u], 'k wrong %.3f %%' % (100 * w[m].mean()))
    c = collections.Counter(); e = collections.Counter()
    for L in np.unique(gl[m]):
        mm = m & (gl == L)
        if mm.sum() > 20000: print('   group %d: %.0f k reads, wrong %.3f %%; by place:' % (L, mm.sum() / 1000, 100 * w[mm].mean()), ' '.join('%.1f' % (100 * w[mm & (gs == i)].mean()) for i in range(L)))
