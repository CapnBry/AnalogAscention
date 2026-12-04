"""kpos.py TRUTH OUT REC: dtl4's k errors by unit type and position in the unit, and by group position in B units"""
import sys, struct, numpy as np
t = np.fromfile(sys.argv[1], np.uint8).astype(int); o = np.fromfile(sys.argv[2], np.uint8).astype(int)
d = open(sys.argv[3], 'rb').read(); p = 0; ut = []; pos = []
while p + 16 <= len(d):
    ln = struct.unpack_from('<I', d, p + 4)[0]; f = d[p + 16:p + 16 + ln]; p += 16 + ln
    k = struct.unpack_from('<I', f, 8)[0]
    if f[27] >= 4 and f[24] == 53:
        c = f[25]; u0 = 1008 if c & 1 else 2016
        for u, n in ((c & 1, u0), (c >> 1 & 1, k - u0)): ut.append(np.full(n, u)); pos.append(np.arange(n))
    else: ut.append(np.zeros(k, int)); pos.append(np.arange(k))
ut = np.concatenate(ut); pos = np.concatenate(pos); n = min(len(t), len(o), len(ut)); t, o, ut, pos = t[4032:n], o[4032:n], ut[4032:n], pos[4032:n]
w = t != o
for u in (0, 1):
    m = ut == u
    if not m.any(): continue
    print('%s units: reads %d, k wrong %.3f %%; first 40 reads %.2f %%, rest %.3f %%' % ('AB'[u], m.sum(), 100 * w[m].mean(), 100 * w[m & (pos < 40)].mean(), 100 * w[m & (pos >= 40)].mean()))
    tk = t[m]; ok = o[m]
    for kk in (1, 2, 3):
        mm = tk == kk; print('   truth k=%d: %d reads, wrong %.3f %%, as %s' % (kk, mm.sum(), 100 * (ok[mm] != kk).mean(), np.bincount(ok[mm], minlength=5)[:5]))
