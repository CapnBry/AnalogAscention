#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Part of AnalogAscention.
"""Both receive chains read alternately by the radio image's CAPTURE request (0x0c5a0041, address BB+0xe74, 2 words
per sample: 0xe74 = chain B in its high half, 0xe78 = chain A in its low half, read back to back, 115 ns apart).
python -I chaincap.py REP.bin [REP2.bin ...]      (REP: /tmp/analogascention-rep.bin of the receiver's "req" hook)
Per capture: duration (40 MHz timer), samples, each chain's mean amplitude and envelope ripple -> C/N estimate (the
receiver's own formula: -20 log10(sd / mean) - 3), how often a chain's value repeats (a stale register would), and
whether the two chains carry the same modulation at the same moment: the phase step of chain A over its 230 ns
against chain B's over the same 230 ns shifted by 115 ns. On a flat stretch of picture they agree when both
registers are fresh, i.e. a chain switch costs nothing beyond the read itself."""
import sys, struct, math, cmath
if len(sys.argv) < 2: sys.exit(__doc__)
for fn in sys.argv[1:]:
    d = open(fn, 'rb').read()
    st, ln = struct.unpack('<iI', d[:8]); body = d[8:8 + ln]
    if st != 0 or ln < 16: print('%s: status %d length %d' % (fn, st, ln)); continue
    w = struct.unpack('<%dI' % (ln // 4), body)
    t0, t1, x = w[0], w[1], w[2:]
    n = len(x) // 2
    def iq(v):
        i = v & 0xff; q = (v >> 8) & 0xff
        return complex(i - 256 if i > 127 else i, q - 256 if q > 127 else q)
    B = [iq(x[2 * k] >> 16) for k in range(n)]; A = [iq(x[2 * k + 1] & 0xffff) for k in range(n)]
    print('%s: %d sample pairs in %.1f us (%.1f ns a read)' % (fn, n, (t1 - t0) / 40.0, (t1 - t0) / 40.0 * 1000 / (2 * n)))
    for name, z in (('A', A), ('B', B)):
        a = [abs(v) for v in z]; m = sum(a) / n; sd = math.sqrt(sum((v - m) ** 2 for v in a) / n)
        rep = sum(z[k] == z[k - 1] for k in range(1, n))
        print('  chain %s: amplitude %.1f, ripple %.3f -> C/N about %.1f dB; repeats %d of %d' % (name, m, sd / max(m, 1e-9), -20 * math.log10(max(sd / max(m, 1e-9), 1e-4)) - 3, rep, n - 1))
    # steps over 230 ns: A_k vs A_{k-1}; B_{k+1} vs B_k (B_k read 115 ns before A_k): same span, shifted half a step
    sa = [cmath.phase(A[k] * A[k - 1].conjugate()) for k in range(1, n - 1)]
    sb = [cmath.phase(B[k + 1] * B[k].conjugate()) for k in range(1, n - 1)]
    dif = [abs(cmath.phase(cmath.exp(1j * (p - q)))) for p, q in zip(sa, sb)]
    dif.sort()
    print('  |step A - step B| over 230 ns (rad): median %.2f, 90 %% %.2f (fresh registers on a flat picture: small;'
          ' a stale one: about the step itself, %.2f)' % (dif[len(dif) // 2], dif[int(0.9 * len(dif))], sorted(abs(v) for v in sa)[len(sa) // 2]))
    ph = [cmath.phase(B[k] * A[k].conjugate()) for k in range(n)]
    print('  chain phase difference B - A (incl. 115 ns of modulation): first %.2f last %.2f rad' % (ph[0], ph[-1]))
