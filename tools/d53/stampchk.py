"""stampchk.py REC: a counter-source mode-53 recording (w53r): each frame's stamp (items, mcycle) against the counter
value of the stamped read. The counter is 100 MHz = radio cycles / 4, 16 bits per sample (compacted B: the low half).
The stamped read, as ardsp_dma_l4 takes it: in the next frame (slot), unit 0, off = items - first - 4032 slot items in;
reads = off (A unit) or off / 2 (B unit); the read index there is reads - 1 (items is a count). Prints the offset
mcycle / 4 - counter (mod 65536) by the next frame's unit-0 chain, for read index reads - 1 + d, d = -2 .. 2."""
import sys, struct, numpy as np, collections
d = open(sys.argv[1], 'rb').read(); p = 0; F = []
while p + 16 <= len(d):
    ln = struct.unpack_from('<I', d, p + 4)[0]; f = d[p + 16:p + 16 + ln]; p += 16 + ln
    seq, k, first, mc, items = struct.unpack_from('<IIIII', f, 4)
    F.append((first, k, mc, items, f[25], np.frombuffer(f, '<u2', k, 78).astype(np.int64)))
res = collections.defaultdict(list)
for a, b in zip(F[:-1], F[1:]):
    first, k, mc, items, ch, s = a; f2, k2, _, _, ch2, s2 = b
    if f2 - first != 4032: continue
    off = (items - first) - 4032
    if not (0 <= off < 2016): continue
    isb = ch2 & 1; r = off // 2 if isb else off
    for dd in range(-2, 3):
        i = r - 1 + dd
        if 0 <= i < len(s2):
            res[(isb, dd)].append(((mc >> 2) - s2[i]) % 65536)
for isb in (0, 1):
    for dd in range(-2, 3):
        v = np.array(res[(isb, dd)])
        if len(v): print('next unit 0 %s, read reads-1%+d: n %d, offset (counter steps of 4 cycles) median %d, IQR %d..%d, 5-95 %% %d..%d' % (
            'AB'[isb], dd, len(v), np.median(v), *np.percentile(v, [25, 75, 5, 95])))
