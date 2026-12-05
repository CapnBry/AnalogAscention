# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""d7sched: read schedules for format level 7 (radio image dd6, STREAM mode 53 with counter segments; sessions/2026-12-04/
dualdma NOTES 11), for rxbench syn ... dma53 (RXB_D53_SCHED): each unit MA (chain A) / MB (chain B) segments, each a
read of the 100 MHz counter BB+0xe90 and then 2016 / MA - 2 (A) or 1008 / MB - 2 (B) data reads.
  python d7sched.py rec REC.bin OUT.sched
      the schedule of a counter-source recording (tap e90: every data read carries the counter's low half), every
      spacing as the counter shows it (4-cycle steps; inside a segment snapped to the radio's 24 / 34 / 48 / 50 as
      d53sched.py does)
  python d7sched.py mk OUT.sched [frames 3300] [B share 0.5] [mean B run, units 2] [seed 1] [MA 1] [MB 8] [g]
      a synthetic one: A groups 32 then 30 (28 in 0.6 %), B groups 16 then 15 with dd3's short groups, long spacings
      34; the gaps either side of each counter drawn from dd6's (the C7H table of engine/dma_tl4.c: a unit start or
      inside a unit), on the 2-cycle lattice
Format: per frame u32 chain bits | 0x204 | MA << 16 | MB << 24, u32 items (counters and data reads), then per item the
spacing from the item before (u16, half cycles; the schedule's first item 0)."""
import struct, sys, random, re, os


def frames(path):
    d = open(path, 'rb').read(); p = 0
    while p + 16 <= len(d):
        mg, ln = struct.unpack_from('<4sI', d, p)
        if mg != b'AADR': break
        yield d[p + 16:p + 16 + ln]; p += 16 + ln


def write(out, fr):
    with open(out, 'wb') as o:
        for cw, sp in fr:
            o.write(struct.pack('<II', cw, len(sp))); o.write(struct.pack('<%dH' % len(sp), *sp))


def rec(path, out):
    fr = []; last = None; e = 0.0; S = [24, 34, 38, 42, 48, 50]
    for f in frames(path):
        if f[:4] != b'AAD1' or f[27] < 7: continue
        k = struct.unpack_from('<I', f, 8)[0]; s = struct.unpack_from('<%dH' % k, f, 78); cb = f[25] & 3; ma, mb = f[62], f[63]
        b = struct.unpack_from('<I', f, 58)[0]
        if last is not None and b != last[0] + 1: last = None
        sp = []; p = 0
        for u in range(2):
            isb = cb >> u & 1; m = mb if isb else ma; n = (1008 if isb else 2016) // m - 2
            for q in range(m):
                c = s[p] | s[p + 1] << 16; p += 2
                if last is None: sp.append(0); last = (b, c & 0xffff); e = 0.0
                else: sp.append(2 * 4 * ((c - last[1]) & 0xffff)); e = 0.0
                prev = c & 0xffff; first = True
                for r in range(n):
                    v = s[p]; p += 1; x = 4 * ((v - prev) & 0xffff)
                    if first: y = x; first = False
                    else: y = min(S, key=lambda z: abs(z - (x - e))) if x < 60 else 2 * round(x / 2)
                    e = max(-6.0, min(6.0, e + y - x)); sp.append(2 * y); prev = v
                last = (b, prev)
        fr.append((cb | 0x204 | ma << 16 | mb << 24, sp))
    write(out, fr); print('%d frames' % len(fr))


def c7tables():
    src = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'engine', 'dma_tl4.c')).read()
    lo = int(re.search(r'#define C7LO (\d+)', src).group(1))
    rows = re.findall(r'\{([0-9, ]+)\},\s*// g', src)
    return lo, [[int(x) for x in r.split(',')] for r in rows[:4]]


def mk(a):
    out = a[0]; nf = int(a[1]) if len(a) > 1 else 3300; pb = float(a[2]) if len(a) > 2 else 0.5
    runb = float(a[3]) if len(a) > 3 else 2.0; rnd = random.Random(int(a[4]) if len(a) > 4 else 1)
    ma = int(a[5]) if len(a) > 5 else 1; mb = int(a[6]) if len(a) > 6 else 8
    gi = 0 if len(a) > 7 and a[7] == 'g' else 2   # ('g': the segment starts inside a unit as clean as a unit start's: a radio that guards them)
    pBA = 1.0 / runb if pb > 0 else 0; pAB = (pb / (1 - pb)) * pBA if 0 < pb < 1 else (1.0 if pb >= 1 else 0)
    if pb >= 1: pBA = 0
    shortB = [(14, .045), (13, .022), (12, .018), (11, .014), (10, .003), (9, .002)]
    lo, H = c7tables()

    def tick(q):
        x = rnd.random() * sum(H[q]); acc = 0
        for i, v in enumerate(H[q]):
            acc += v
            if x < acc: return lo + i
        return lo + len(H[q]) - 1

    def gap(q):   # cycles on the 2-cycle lattice within the tick's 4 cycles
        return 4 * tick(q) + rnd.choice((0, 2))

    def groups(isb, n):
        L = []; tot = 0; first = True
        while tot < n:
            if isb:
                x = rnd.random(); acc = 0; g = 15
                for l_, p in shortB:
                    acc += p
                    if x < acc: g = l_; break
                g += 1 if first else 0
            else: g = (32 if first else 30) if rnd.random() >= .006 or first else 28
            L.append(g); tot += g; first = False
        return L

    fr = []; isb = 0; started = False
    for f in range(nf):
        cb = 0; sp = []
        for u in range(2):
            if f or u: isb = (rnd.random() < pAB) if not isb else (rnd.random() >= pBA)
            cb |= int(isb) << u; m = mb if isb else ma; n = (1008 if isb else 2016) // m - 2
            for q in range(m):
                sp.append(2 * gap(0 if q == 0 else gi) if started else 0); started = True
                sp.append(2 * gap(1 if q == 0 else gi + 1))
                gl = groups(isb, n); r = 1; nxt = gl[0]; gk = 0
                while r < n:
                    if r == nxt: sp.append(2 * 34); gk += 1; nxt += gl[gk]
                    else: sp.append(2 * 24)
                    r += 1
        fr.append((cb | 0x204 | ma << 16 | mb << 24, sp))
    write(out, fr)
    nb = sum(bin(c & 3).count('1') for c, _ in fr); print('%d frames, chain B %.1f %% of units' % (len(fr), 50.0 * nb / len(fr)))


if __name__ == '__main__':
    if sys.argv[1] == 'rec': rec(sys.argv[2], sys.argv[3])
    else: mk(sys.argv[2:])
