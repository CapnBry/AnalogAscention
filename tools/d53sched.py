# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""d53sched: the read schedule of a mode-53 recording made with the lab counter source (tap e90; dualdma w53r), for
the host's planning and the synthetic mode-53 streams (rxbench syn ... dma53, RXB_D53_SCHED).
  python d53sched.py REC.bin [OUT.sched]
Prints the unit-change gaps by transition (A>A, A>B, B>A, B>B; cycles, full histogram) and the group lengths (reads
between long spacings) by unit type, with the priors dtl4 would use (-ln p). OUT.sched: per frame
  u32 chain bits (byte 25 of the frame, bit 4 cleared), u32 reads, then per read an int32 time in half cycles from the
  frame's first read's unit start (the counter's 4-cycle steps made exact: 32 / 36 -> 34, 52 -> 50 where the pair
  allows; every unit re-anchored on the counter), so that the stream's timing is the radio's own.
The counter is BB+0xe90 (100 MHz, x4 radio cycles); compacted B units keep its low half."""
import struct, sys, numpy as np

def frames(path):
    d = open(path, 'rb').read(); p = 0
    while p + 16 <= len(d):
        mg, ln = struct.unpack_from('<4sI', d, p)
        if mg != b'AADR': break
        yield d[p + 16:p + 16 + ln]; p += 16 + ln

def main():
    path = sys.argv[1]; out = sys.argv[2] if len(sys.argv) > 2 else None; n0 = 4032
    F = []
    for f in frames(path):
        if f[:4] != b'AAD1': continue
        seq, k, first = struct.unpack_from('<III', f, 4)
        F.append((first, f[25], f[24], np.frombuffer(f, '<u2', k, 78).astype(np.int64)))
    H = 2 if F[0][2] == 53 else 1
    units = []                                     # (frame, h, isB, counter values)
    for i, (first, chv, mode, s) in enumerate(F):
        p = 0
        for h in range(H):
            b = chv >> h & 1; ns = n0 // (2 * H) if b else n0 // H
            units.append((i, h, b, s[p:p + ns])); p += ns
    gaps = {}; grp = {0: [], 1: []}; spac = {0: [], 1: []}
    for a, b in zip(units, units[1:]):
        if b[0] != a[0] + (1 if a[1] == H - 1 else 0): continue
        if F[b[0]][0] - F[a[0]][0] not in (0, n0): continue
        g = ((int(b[3][0]) - int(a[3][-1])) % 65536) * 4
        gaps.setdefault((a[2], b[2]), []).append(g)
    for u in units:
        d = (np.diff(u[3]) % 65536) * 4; spac[u[2]].append(d)
        l = np.flatnonzero(d != 24)
        if len(l): grp[u[2]].append(l[0] + 1); grp[u[2]].extend(np.diff(l).tolist())
    nm = 'AB'
    for key in sorted(gaps):
        v = np.array(gaps[key]); u, c = np.unique(v, return_counts=True)
        print('gap %s>%s: n %d: %s' % (nm[key[0]], nm[key[1]], len(v), ' '.join('%d:%d' % x for x in zip(u, c))))
    for b in (0, 1):
        if not spac[b]: continue
        g = np.array(grp[b]); u, c = np.unique(g, return_counts=True)
        print('groups in %s units (the first of each unit included): %s' % (nm[b], ' '.join('%d:%d' % x for x in zip(u, c))))
        d = np.concatenate(spac[b]); u, c = np.unique(d, return_counts=True)
        print('spacings in %s units: %s' % (nm[b], ' '.join('%d:%d' % x for x in zip(u, c) if x[1] > 2)))
    # priors for dtl4 (after A / after B, either next chain): -ln p, p over 2-cycle bins (the counter's 4-cycle steps
    # spread over the two bins they cover)
    for b in (0, 1):
        if not any(k[0] == b for k in gaps): continue
        v = np.concatenate([np.array(gaps[k]) for k in gaps if k[0] == b])
        print('after %s: n %d, 96: %.1f %%, 98-118: %.1f %%, 120-258: %.1f %%, 260-360: %.1f %%, over 360: %.2f %%' % (
            nm[b], len(v), 100 * (v == 96).mean(), 100 * ((v > 96) & (v < 120)).mean(), 100 * ((v >= 120) & (v < 260)).mean(),
            100 * ((v >= 260) & (v <= 360)).mean(), 100 * (v > 360).mean()))
    if out:
        # per frame: u32 chain bits, u32 reads, then per read the spacing from the read before (u16, half cycles; the
        # first read of the recording 0). The counter shows times to 4 cycles; the radio's spacings are 24 inside a
        # group and 34 / 38 / 42 / 48 / 50 at a long spacing, block changes on the 2-cycle lattice: each counter step
        # is snapped to the nearest of those that keeps the running time within the counter's (greedy)
        allc = np.concatenate([f[3] for f in F]); dc = (np.diff(allc) % 65536) * 4
        starts = set(); r = 0
        for first, chv, mode, s in F:
            starts.add(r); u0 = (n0 // (2 * H) if chv & 1 else n0 // H) if H == 2 else None
            if u0: starts.add(r + u0)
            r += len(s)
        S = np.array([24, 34, 38, 42, 48, 50]); e = 0.0; d = np.zeros(len(dc), np.int64)
        for i, x in enumerate(dc):
            if (i + 1) in starts: s_ = 2 * int(round(x / 2)); s_ = 96 if abs(s_ - 96) <= 4 else max(s_, 92)
            else: s_ = int(S[np.argmin(np.abs(S - (x - e)))])
            d[i] = s_; e += s_ - x
            e = max(-6.0, min(6.0, e))
        d = np.concatenate([[0], 2 * d]).astype(np.uint16)
        p = 0
        with open(out, 'wb') as o:
            for first, chv, mode, s in F:
                o.write(struct.pack('<II', chv & 15, len(s))); o.write(d[p:p + len(s)].tobytes()); p += len(s)
        print('schedule: %d frames, %d reads, %.4f s -> %s' % (len(F), p, d.astype(float).sum() / 2 / 400e6, out))

if __name__ == '__main__':
    main()
