"""PC: run 1 of the DMA lab (box/run1.sh): read timing, LLI boundaries, contention, both chains, two channels.
python ana1.py RECORDS RUNSCRIPT"""
import re, sys
import numpy as np
from lab import records, stamps, iq

SENT = 0xa5a5a5a5


def actions(script):
    s = open(script).read()
    a = re.search(r'aalab -o \S+ (.*?) >', s).group(1).split()
    return a


def main():
    acts = actions(sys.argv[2])
    names = {}
    for i, a in enumerate(acts):
        m = re.match(r'run=/root/aadr/req/(\w+)\.bin', a)
        names[i] = m.group(1) if m else a
    code = 4
    seen = {}
    for kind, tag, st, w in records(sys.argv[1]):
        nm = names[tag]
        if kind == 3:
            if nm.startswith('code='): code = int(nm[5:])
            continue
        r, d = w[:16], w[16:]
        k = seen.get((nm, code), 0); seen[(nm, code)] = k + 1
        hdr = '%-16s c%d #%d st %d/%d' % (nm, code, k, st, np.int32(r[0]))
        if st or np.int32(r[0]):
            print(hdr, 'done', r[1], r[2], 'cth %x %x err %x tfr %x chen %x' % (r[5], r[6], r[7], r[8], r[14])); continue
        n = len(d); valid = int(np.sum(d != SENT))
        t0 = r[1]
        if nm.startswith('a_b') or nm == 'spa':
            blk = int(nm[3:]) if nm.startswith('a_b') else 4095
            print(hdr, 'items %d/%d done %d cyc -> %.3f cyc/item (blocks of %d); repeats %.4f' % (
                valid, n, t0, t0 / n, blk, np.mean(d[1:] == d[:-1])))
        elif nm.startswith('t_b'):
            blk = int(re.match(r't_b(\d+)', nm).group(1))
            t = stamps(d); dt = np.diff(t)
            inb = np.ones(len(dt), bool); inb[blk - 1::blk] = False
            v, c = np.unique(np.round(dt[inb]), return_counts=True)
            print(hdr, 'done %d = %.3f cyc/item; stamps: in-block %.3f sd %.2f [%s]; boundary %.1f sd %.1f (extra %.1f); cpu reads %d' % (
                t0, t0 / n, dt[inb].mean(), dt[inb].std(), ' '.join('%g:%d' % x for x in zip(v, c) if x[1] > 5),
                dt[~inb].mean(), dt[~inb].std(), dt[~inb].mean() - dt[inb].mean(), r[9]))
        elif nm.startswith('st'):
            kk = int(re.match(r'st_?[ab](\d+)', nm).group(1)); ch = 0 if 'a' in nm[2:4] else 1
            m = len(d) // (kk + 1); blocks = d[:m * (kk + 1)].reshape(m, kk + 1)
            ts = stamps(blocks[:, 0]); dts = np.diff(ts)
            per = dts.mean() / (kk + 1)
            x = iq(blocks[:, 1:].ravel(), ch)
            rep = np.mean(x[1:] == x[:-1])
            print(hdr, 'stamp period %.2f sd %.2f cyc per %d reads (%.3f cyc/read incl. LLI); repeats %.4f' % (
                dts.mean(), dts.std(), kk + 1, per, rep))
        elif nm in ('ab_inc2', 'n_inc7', 'ab_inc2_st'):
            g = {'ab_inc2': 2, 'n_inc7': 7, 'ab_inc2_st': 3}[nm]
            b = d[:len(d) // g * g].reshape(-1, g)
            print(hdr, 'done %d cyc for %d LLIs = %.1f cyc per LLI (%d reads)' % (t0, len(b), t0 / len(b), g))
            if nm == 'ab_inc2':
                print('   e74 low halves', np.unique(b[:, 0] & 0xffff), 'e78 high halves', np.unique(b[:, 1] >> 16))
            if nm == 'n_inc7':
                for j, a in enumerate(range(0xe78, 0xe94, 4)):
                    col = b[:, j]
                    print('   %03x: %s' % (a, ' '.join('%08x' % v for v in col[:6])), '... distinct %d' % len(np.unique(col)))
                tt = stamps(b[:, 6]); print('   e90 per LLI: %.1f sd %.1f cyc' % (np.diff(tt).mean(), np.diff(tt).std()))
            if nm == 'ab_inc2_st':
                tt = stamps(b[:, 0]); print('   stamp per LLI pair (3 reads, 2 LLIs): %.1f sd %.1f cyc' % (np.diff(tt).mean(), np.diff(tt).std()))
        elif nm.startswith('2c'):
            h = n // 2; a, b = d[:h], d[h:]
            ok = a != SENT
            t = stamps(a[ok]); dt = np.diff(t)
            big = dt > 40
            runs_ = np.diff(np.concatenate([[-1], np.flatnonzero(big)]))
            print(hdr, 'done %d %d cyc; total %.2f cyc/item; ch0 gaps>40: %d, mean gap %.0f cyc; ch0 run lengths %s' % (
                r[1], r[2], max(r[1], r[2]) / (int(ok.sum()) + int(np.sum(b != SENT))), big.sum(),
                dt[big].mean() if big.any() else 0, np.unique(runs_, return_counts=True)))
        elif nm.startswith('h_'):
            hw = np.frombuffer(d.astype('<u4').tobytes(), '<u2')
            print(hdr, 'done %d cyc for %d samples = %.3f cyc/sample; first halfwords %s; zero %.4f repeats %.4f' % (
                t0, len(hw), t0 / len(hw), ' '.join('%04x' % v for v in hw[:8]), np.mean(hw == 0), np.mean(hw[1:] == hw[:-1])))
        elif nm.startswith('clk'):
            L = d[:len(d) // 3 * 3].reshape(-1, 3).astype(np.int64)
            c = np.unwrap(L[:, 0], period=2**32).astype(float); e = np.unwrap(L[:, 1], period=2**32).astype(float)
            pe = np.polyfit(c, e, 1); re_ = e - np.polyval(pe, c)
            s = '%s e90 %.5f MHz (vs 400 MHz mcycle); e90 residual sd %.2f p2p %.1f ticks' % (hdr, pe[0] * 400, re_.std(), np.ptp(re_))
            if L[:, 2].any():
                dar = L[:, 2]; base = int(r[11]) + 4 * 12288
                off = (dar - base) // 4
                items = np.concatenate([[0], np.cumsum((np.diff(off) % 4096))]).astype(float)
                pi = np.polyfit(c, items, 1); ri = items - np.polyval(pi, c)
                pj = np.polyfit(e, items, 1); rj = items - np.polyval(pj, e)
                S = np.abs(np.fft.rfft(ri - ri.mean())) ** 2; kk = np.argsort(-S[1:])[:3] + 1
                dt = (c[-1] - c[0]) / (len(c) - 1)
                s += '\n   DMA: %.4f cyc/item (mcycle), %.4f e90 ticks/item; items vs mcycle residual sd %.2f p2p %.1f; vs e90 sd %.2f p2p %.1f; residual peaks at %s Hz' % (
                    1 / pi[0], 1 / pj[0], ri.std(), np.ptp(ri), rj.std(), np.ptp(rj), ', '.join('%.0f' % (k / (len(c) * dt) * 400e6) for k in kk))
            print(s)
        elif nm.startswith('hs'):
            print(hdr, 'items %d done %d' % (valid, t0))
        else:
            print(hdr, 'n', n)


if __name__ == '__main__':
    main()
