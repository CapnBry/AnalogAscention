"""kexc.py TRUTH OUT REC: the count's excursions (dtl4 less truth, against the level held over the unit before): where
they start (read in unit, unit type), how long they last (reads), how big"""
import sys, struct, numpy as np, collections
t = np.fromfile(sys.argv[1], np.uint8).astype(np.int64); o = np.fromfile(sys.argv[2], np.uint8).astype(np.int64)
d = open(sys.argv[3], 'rb').read(); p = 0; st = []; sb = []; r = 0
while p + 16 <= len(d):
    ln = struct.unpack_from('<I', d, p + 4)[0]; f = d[p + 16:p + 16 + ln]; p += 16 + ln
    k = struct.unpack_from('<I', f, 8)[0]
    if f[27] >= 4 and f[24] == 53: c = f[25]; u0 = 1008 if c & 1 else 2016; st += [r, r + u0]; sb += [c & 1, c >> 1 & 1]
    else: st.append(r); sb.append(0)
    r += k
n = min(len(t), len(o)); dif = np.cumsum(o[:n]) - np.cumsum(t[:n]); st = np.array(st); sb = np.array(sb)
ch = np.flatnonzero(np.diff(dif) != 0) + 1
# runs of constant dif: their lengths and levels
runs = np.split(np.arange(4032, n), np.flatnonzero(np.diff(dif[4032:n]) != 0) + 1)
L = np.array([len(x) for x in runs]); V = np.array([dif[x[0]] for x in runs])
print('runs of a constant count error: %d; lengths: <=2 reads %d, 3-30 %d, 31-300 %d, >300 %d' % (len(L), (L <= 2).sum(), ((L > 2) & (L <= 30)).sum(), ((L > 30) & (L <= 300)).sum(), (L > 300).sum()))
big = [(x[0], len(x), dif[x[0]]) for x in runs if 30 < len(x)]
lv = np.array([b[2] for b in big]); dl = np.diff(lv)
print('level changes between runs over 30 reads: %d: %s' % (len(dl), dict(collections.Counter(np.clip(dl, -5, 5).tolist()))))
# where the long runs begin: at a unit start (within 3 reads) or inside, by the unit's type
pos = collections.Counter()
for (a, ln_, v), dv in zip(big[1:], dl):
    if dv == 0: continue
    i = np.searchsorted(st, a, 'right') - 1
    off = a - st[i]; typ = 'AB'[sb[i]]
    pos[(typ, 'start' if off <= 40 else 'end' if (i + 1 < len(st) and st[i + 1] - a <= 40) else 'mid')] += 1
print('where the level changes:', dict(pos))
