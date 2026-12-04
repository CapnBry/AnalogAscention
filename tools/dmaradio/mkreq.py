"""PC: DLAB request payloads (fw/dlab.inc) for the DMA lab image. python mkreq.py OUTDIR -> OUTDIR/*.bin + list.txt
Each file: one DMA program. Names say what it does; list.txt gives name, data offset, words to PEEK."""
import os, struct, sys

TAPA, TAPB, E70, E7C, CNT = 0x0a110e78, 0x0a110e74, 0x0a110e70, 0x0a110e7c, 0x0a110e90
CTL_FIX = 2 << 1 | 2 << 4 | 2 << 9 | 1 << 25        # 32-bit, dst incr, src fixed, src master 1, dst master 0
CTL_INC = 2 << 1 | 2 << 4 | 0 << 9 | 1 << 25        # src incrementing
CFG_SW = 3 << 10                                    # software handshake both sides
D0 = 512                                            # first data word in aa_buf


def payload(chans, llis, tmo=40_000_000, flags=0, caddr=TAPA, pgap=0, fill=(D0, 16384 - D0)):
    """chans: [(cfg_lo, cfg_hi, mux or None, first)], llis: [(sar, doff, items, ctl, next or None)]"""
    w = [0x42414c44, len(chans), tmo, flags, caddr, pgap]
    for c in range(2):
        if c < len(chans):
            lo, hi, mux, first = chans[c]
            w += [lo, hi, 0xffffffff if mux is None else mux, first]
        else:
            w += [0, 0, 0, 0]
    w += [fill[0], fill[1], len(llis)]
    for sar, doff, items, ctl, nx in llis:
        w += [sar, doff, items, ctl, 0xffffffff if nx is None else nx]
    return struct.pack('<%dI' % len(w), *w)


def chain(src, total, blk, doff=D0, ctl=CTL_FIX, first_index=0):
    """LLIs reading src into consecutive words, blocks of blk items"""
    out, n, i = [], 0, first_index
    while n < total:
        k = min(blk, total - n)
        out.append([src, doff + n, k, ctl, i + 1]); n += k; i += 1
    out[-1][4] = None
    return [tuple(x) for x in out]


def main():
    od = sys.argv[1]; os.makedirs(od, exist_ok=True)
    reqs = {}
    N = 12285
    # E0/E1: single channel, tap A or the counter, block sizes
    for blk in (4095, 1024, 256, 64):
        reqs['a_b%d' % blk] = (payload([(CFG_SW, 4, None, 0)], chain(TAPA, N, blk)), N)
        reqs['t_b%d' % blk] = (payload([(CFG_SW, 4, None, 0)], chain(CNT, N, blk)), N)
    # master 0 for the source
    reqs['t_b4095_m0'] = (payload([(CFG_SW, 4, None, 0)], chain(CNT, N, 4095, ctl=CTL_FIX & ~(3 << 25))), N)
    # counter with the CPU reading the tap at the same time (bridge contention)
    reqs['t_b4095_cpu'] = (payload([(CFG_SW, 4, None, 0)], chain(CNT, N, 4095), flags=1, caddr=TAPA), N)
    reqs['t_b4095_poll'] = (payload([(CFG_SW, 4, None, 0)], chain(CNT, N, 4095), pgap=0), N)
    reqs['t_b4095_poll400'] = (payload([(CFG_SW, 4, None, 0)], chain(CNT, N, 4095), pgap=400), N)
    # E2: a stamp before every 1023 tap reads (one channel)
    ll = []
    n = 0; i = 0
    while n + 1024 <= N:
        ll.append((CNT, D0 + n, 1, CTL_FIX, i + 1)); ll.append((TAPA, D0 + n + 1, 1023, CTL_FIX, i + 2)); n += 1024; i += 2
    ll[-1] = ll[-1][:4] + (None,)
    reqs['st_a1023'] = (payload([(CFG_SW, 4, None, 0)], ll), n)
    # E3: both chains with one channel: e74, e78 (incrementing source) per LLI, 64 LLIs, the last back to the first?
    # (no: a finite chain) -> 2 x 64 words; and e70..e7c (4 words) once, to see the neighbours
    ll = [(TAPB, D0 + 2 * k, 2, CTL_INC, k + 1) for k in range(64)]; ll[-1] = ll[-1][:4] + (None,)
    reqs['ab_inc2'] = (payload([(CFG_SW, 4, None, 0)], ll), 128)
    ll = [(TAPA, D0 + 7 * k, 7, CTL_INC, k + 1) for k in range(64)]; ll[-1] = ll[-1][:4] + (None,)
    reqs['n_inc7'] = (payload([(CFG_SW, 4, None, 0)], ll), 448)
    # stamped tap reads: [e90][tap x k] per LLI pair, for k = 15, 63, 1023 (the time of every tap read by interpolation)
    for k in (15, 63, 1023):
        for tap, tn in ((TAPA, 'a'), (TAPB, 'b')):
            ll = []; n = 0; i = 0
            while n + k + 1 <= N:
                ll.append((CNT, D0 + n, 1, CTL_FIX, i + 1)); ll.append((tap, D0 + n + 1, k, CTL_FIX, i + 2)); n += k + 1; i += 2
                if len(ll) >= 62: break
            ll[-1] = ll[-1][:4] + (None,)
            reqs['st%s%d' % (tn, k)] = (payload([(CFG_SW, 4, None, 0)], ll), n)
    # 16-bit source reads of tap A (and of 0xe76): destination 16-bit or 32-bit (packed by the DMA), 3 x 4032 samples
    C16 = 2 << 9 | 1 << 25 | 1 << 4        # src 16-bit fixed, master 1; dst incr, master 0
    for nm, src, dw in (('h_a16', TAPA, 1), ('h_a16w', TAPA, 2), ('h_76', 0x0a110e76, 1)):
        ll = [(src, D0 + 2016 * j, 4032, C16 | dw << 1, j + 1) for j in range(3)]; ll[-1] = ll[-1][:4] + (None,)
        reqs[nm] = (payload([(CFG_SW, 4, None, 0)], ll), 3 * 2016)
    # two channels on different AHB masters: ch0 counter (master 1), ch1 tap A (master 0) / both master 1
    l0 = chain(CNT, N // 2, 4095); l1 = chain(TAPA, N // 2, 4095, doff=D0 + N // 2, first_index=len(l0),
                                               ctl=CTL_FIX & ~(3 << 25))
    reqs['2c_m10'] = (payload([(CFG_SW, 4, None, 0), (CFG_SW, 4, None, len(l0))], l0 + l1), 2 * (N // 2))
    # pairs with a stamp: [e90][e74,e78] x 64 (3 words a pair)
    ll = []
    for k in range(64):
        ll.append((CNT, D0 + 3 * k, 1, CTL_FIX, 2 * k + 1)); ll.append((TAPB, D0 + 3 * k + 1, 2, CTL_INC, 2 * k + 2))
    ll[-1] = ll[-1][:4] + (None,)
    reqs['ab_inc2_st'] = (payload([(CFG_SW, 4, None, 0)], ll), 192)
    # two channels: ch0 counter, ch1 tap B; variants of priority, FIFO mode, MAX_ABRST, flow-control mode
    H = N // 2
    for name, lo0, lo1, hi in (('2c', CFG_SW, CFG_SW, 4), ('2c_pri', CFG_SW | 7 << 5, CFG_SW, 4),
                               ('2c_fifo', CFG_SW, CFG_SW, 4 | 2), ('2c_abrst1', CFG_SW | 1 << 20, CFG_SW | 1 << 20, 4),
                               ('2c_fc', CFG_SW, CFG_SW, 4 | 1), ('2c_fifofc', CFG_SW, CFG_SW, 4 | 3)):
        l0 = chain(CNT, H, 4095)
        l1 = chain(TAPB, H, 4095, doff=D0 + H, first_index=len(l0))
        for msz, tag in ((0, ''), (1, '_ms4')):
            c = (lambda x: x) if not msz else None
            def sz(l):
                return [(a, b, cc, ct | 1 << 11 | 1 << 14, nx) for a, b, cc, ct, nx in l] if msz else l
            reqs[name + tag] = (payload([(lo0, hi, None, 0), (lo1, hi, None, len(l0))], sz(l0) + sz(l1)), 2 * H)
    # E4: hardware handshake scan, source the counter, 64 items, per to mem (TT_FC 2), 1 ms
    CTL_P2M = CTL_FIX | 2 << 20
    for mux in list(range(0, 0x20)) + list(range(0x30, 0x100)):
        for pol in (0,):
            reqs['hs_%02x' % mux] = (payload([(1 << 10 | pol << 19, 4, mux, 0)], [(CNT, D0, 64, CTL_P2M, None)],
                                             tmo=400_000, fill=(D0, 80)), 72)
    reqs['hs_none'] = (payload([(1 << 10, 4, None, 0)], [(CNT, D0, 64, CTL_P2M, None)], tmo=400_000, fill=(D0, 80)), 72)
    # E6: spectra (tap A, then tap B): 3 x 4095 at 16.2 MS/s
    reqs['spa'] = (payload([(CFG_SW, 4, None, 0)], chain(TAPA, N, 4095)), N)
    reqs['spb'] = (payload([(CFG_SW, 4, None, 0)], chain(TAPB, N, 4095)), N)
    # clock logs: {mcycle, e90, DAR} every 4000 cycles (10 us) x 3900 (39 ms), without and with the DMA ring on tap A
    for dma in (0, 1):
        reqs['clk%d' % dma] = (struct.pack('<5I', 0x4c4b4c43, 3900, 4000, dma, TAPA), 3 * 3900)
    reqs['clkslow'] = (struct.pack('<5I', 0x4c4b4c43, 3900, 20000, 1, TAPA), 3 * 3900)
    with open(os.path.join(od, 'list.txt'), 'w', newline='\n') as f:
        for k, (p, n) in reqs.items():
            open(os.path.join(od, k + '.bin'), 'wb').write(p)
            f.write('%s %d %d\n' % (k, D0, n))
    print(len(reqs), 'requests')


if __name__ == '__main__':
    main()
