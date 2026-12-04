"""kgap.py TRUTH OUT REC: the native count's error made at each unit change (dtl4's count less the truth's, the change's
read against the read before: a persistent shift until the next change), after A / after B units; and inside units
(the same over each unit: its first read's and its last's)"""
import sys, struct, numpy as np
t = np.fromfile(sys.argv[1], np.uint8).astype(np.int64); o = np.fromfile(sys.argv[2], np.uint8).astype(np.int64)
d = open(sys.argv[3], 'rb').read(); p = 0; st = []; sb = []; r = 0
while p + 16 <= len(d):
    ln = struct.unpack_from('<I', d, p + 4)[0]; f = d[p + 16:p + 16 + ln]; p += 16 + ln
    k = struct.unpack_from('<I', f, 8)[0]
    if f[27] >= 4 and f[24] == 53:
        c = f[25]; u0 = 1008 if c & 1 else 2016; st += [r, r + u0]; sb += [c & 1, c >> 1 & 1]
    else: st.append(r); sb.append(0)
    r += k
n = min(len(t), len(o)); dif = np.cumsum(o[:n]) - np.cumsum(t[:n]); st = np.array(st); sb = np.array(sb)
m = (st > 4032) & (st + 1 < n); s = st[m]; b = np.concatenate([[0], sb[:-1]])[m]
ch = dif[s] - dif[s - 1]                       # at the change (the change's read)
for nm, mm in (('after A', b == 0), ('after B', b == 1)):
    x = ch[mm]; print('%s: %d changes, count error made: 0 %.1f %%, +-1 %.1f %%, +-2.. %.1f %%' % (nm, len(x), 100 * (x == 0).mean(), 100 * (abs(x) == 1).mean(), 100 * (abs(x) >= 2).mean()))
e = np.concatenate([s[1:] - 1]); u = dif[e] - dif[s[:-1]]
print('inside units: %d units, count error made: 0 %.1f %%, +-1 %.1f %%, +-2.. %.1f %%' % (len(u), 100 * (u == 0).mean(), 100 * (abs(u) == 1).mean(), 100 * (abs(u) >= 2).mean()))
