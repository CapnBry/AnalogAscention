# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""d53mk: a synthetic mode-53 read schedule on radio image dd3's cadence (sessions/2026-12-04/dualdma NOTES 9), for
rxbench syn ... dma53 (RXB_D53_SCHED, with RXB_D53_L5=1): any chain-B share and switching rate, the unit stamps at
dd3's coverage, the CPU's slot before each stamped read, and (auto) the probes' slots in each unit's guard window.
  python d53mk.py OUT.sched [frames 3300] [B share 0.5] [mean B run, units 2] [cov0 1.0] [cov1 0.79] [probes 0|1] [seed 1]
Statistics (dd3 counter recordings, rd53s.py on aadual_e53r): A groups 32 then 30 (28 in 0.6 %); B groups 16 then 15,
short ones 14 4.5 %, 13 2.2 %, 12 1.8 %, 11 1.4 %, 10 0.3 %, 9 0.2 %; long spacing 34; the CPU's slot 48 (52 / 56 / 60
in ~0.2 %); the stamp at the read after the unit's first (A) / second (B) long spacing. Unit-change gaps (cycles), by
whether the new unit is stamped (a guarded change) and the old unit's chain:
  stamped after A: 96 93 %, 98 - 120 5 %, 150 - 210 2 %;   stamped after B: 96 90 %, 98 - 124 7 %, 160 - 260 3 %;
  unstamped after A: 96 50 %, 104 - 124 40 %, 190 - 250 10 %;
  unstamped after B: 96 42 %, 100 - 124 28 %, 126 - 198 8 %, 200 - 340 22 %.
Format (as d53sched.py, plus bit 8 of the chain word: a u32 r0 | r1 << 16 follows, 0xffff = no stamp): per frame u32
chain bits | 0x104 (B compacted, stamps), u32 reads, u32 stamps, then per read the spacing from the read before (u16,
half cycles)."""
import struct, sys, random


def main():
    a = sys.argv[1:]
    out = a[0]; nf = int(a[1]) if len(a) > 1 else 3300; pb = float(a[2]) if len(a) > 2 else 0.5
    runb = float(a[3]) if len(a) > 3 else 2.0; cov = (float(a[4]) if len(a) > 4 else 1.0, float(a[5]) if len(a) > 5 else 0.79)
    probes = int(a[6]) if len(a) > 6 else 0; rnd = random.Random(int(a[7]) if len(a) > 7 else 1)
    # B runs of mean runb units, A runs of runb (1 - pb) / pb: the share pb
    pBA = 1.0 / runb if pb > 0 else 0; pAB = (pb / (1 - pb)) * pBA if 0 < pb < 1 else (1.0 if pb >= 1 else 0)
    if pb >= 1: pBA = 0
    shortB = [(14, .045), (13, .022), (12, .018), (11, .014), (10, .003), (9, .002)]

    def bgroup(first):
        x = rnd.random(); acc = 0
        for L, p in shortB:
            acc += p
            if x < acc: return L + (1 if first else 0)
        return 16 if first else 15

    def gap(stamped, afterB):
        x = rnd.random()
        if stamped and not afterB: return 96 if x < .93 else rnd.randrange(98, 121, 2) if x < .98 else rnd.randrange(150, 211, 2)
        if stamped: return 96 if x < .90 else rnd.randrange(98, 125, 2) if x < .97 else rnd.randrange(160, 261, 2)
        if not afterB: return 96 if x < .5 else rnd.randrange(104, 125, 2) if x < .9 else rnd.randrange(190, 251, 2)
        return 96 if x < .42 else rnd.randrange(100, 125, 2) if x < .70 else rnd.randrange(126, 199, 2) if x < .78 else rnd.randrange(200, 341, 2)

    def slot():
        x = rnd.random(); return 48 if x < .998 else rnd.choice((52, 56, 60))

    isb = rnd.random() < pb; nb = 0; nu = 0; prevb = isb
    with open(out, 'wb') as o:
        for f in range(nf):
            cb = 0; sp = []; st = []
            for u in range(2):
                if u or f:
                    if isb and rnd.random() < pBA: isb = False
                    elif not isb and rnd.random() < pAB: isb = True
                cb |= int(isb) << u; nu += 1; nb += isb
                n = 1008 if isb else 2016
                stamped = rnd.random() < cov[u]
                # groups: lengths and where the long spacings fall (index of the read after each)
                g = []; r = 0; first = True
                while r < n:
                    L = (bgroup(first) if isb else (32 if first else (28 if rnd.random() < .006 else 30)))
                    g.append(r + L); r += L; first = False
                ls = [x for x in g if x < n]
                sr = 0xffff
                if stamped and len(ls) >= (2 if isb else 1): sr = ls[1] if isb else ls[0]
                pr = set()
                if probes:                                 # (the guard window: the long spacings in the unit's last ~4000 cycles, up to 4)
                    pr = set([x for x in ls if x >= n - 165][:4])
                us = []
                for i in range(n):
                    if i == 0: s = 0 if f == 0 and u == 0 else gap(stamped, prevb)
                    elif i == sr: s = slot()
                    elif i in pr: s = 48
                    elif i in ls: s = 34
                    else: s = 24
                    us.append(2 * s)
                sp += us; st.append(sr); prevb = isb
            o.write(struct.pack('<III', cb | 0x104, len(sp), st[0] | st[1] << 16))
            o.write(struct.pack('<%dH' % len(sp), *sp))
    print('%s: %d frames, B share %.3f of units, mean B run %.1f, coverage %.2f / %.2f, probes %d' % (out, nf, nb / nu, runb, cov[0], cov[1], probes))


if __name__ == '__main__':
    main()
