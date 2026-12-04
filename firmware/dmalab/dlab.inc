
/* ---- AscentAnalog DMA lab (research image only; sessions/2026-12-04/dmaradio) ----
 * DLAB 0x0c5a004c runs one bounded DMA program on channels 0 and 1 of the DW_ahb_dmac and waits for it (at most
 * 0.2 s); the host reads the results from aa_buf with PEEK. RX only. Sources: only the sample taps BB+0xe70..0xe7c
 * and the BB's 100 MHz counter BB+0xe90 (fixed address, or incrementing inside 0xe70..0xe7f). Destinations: only the
 * data part of aa_buf. LLIs: only in the first 2 KiB of aa_buf, built here from the host's list. Optional hardware
 * handshake: the channel's own source handshake interface (8 + ch, as stock dma_hs_select) and its byte of the
 * handshake mux 0x01a00040 (restored afterwards); the SPI request numbers 0x20..0x2f are refused. Anything not
 * matching these rules is refused before a register is touched; at the end both channels and the controller are off.
 * Payload (u32): 0 magic 'DLAB', 1 channels (1..2), 2 timeout cycles, 3 flags (bit 0: CPU reads of word 4 during the
 * run), 4 address for those reads (a tap or 0xe90), 5 cycles between the CPU's ChEnReg polls, 6..9 ch0 {cfg lo,
 * cfg hi, mux (0..255 or ~0 none), first LLI}, 10..13 ch1, 14 sentinel fill offset (words), 15 fill count, 16 LLIs n,
 * then n x {sar, destination offset in aa_buf words, items, ctl lo, next LLI (~0 = last)}.
 * Reply (16 words): status, ch0 / ch1 done (cycles after enable, ~0 never), DAR0, DAR1, CTL hi 0, 1, RawErr, RawTfr,
 * CPU reads done, mux word before, aa_buf, cycles in all, LLP0, ChEnReg at the end of the wait, BB+0x9f8. */
#define AL_LLIW 512u
#define AL_MUX UINT32_C(0x01a00040)
static int al_src_ok(uint32_t sar, uint32_t items, uint32_t sinc)
{
	/* (not 0xe70: the step energy is read as four successive reads, a read may advance it) */
	if (sinc == 2u) { return sar == UINT32_C(0x0a110e74) || sar == UINT32_C(0x0a110e78) || sar == UINT32_C(0x0a110e7c) ||
	                         sar == UINT32_C(0x0a110e84) || sar == UINT32_C(0x0a110e90); }
	if (sinc == 0u) { return sar >= UINT32_C(0x0a110e74) && sar <= UINT32_C(0x0a110e90) && !(sar & 3u) &&
	                         sar + 4u * items <= UINT32_C(0x0a110e94); }
	return 0;
}
static int al_ctl_ok(uint32_t c)
{
	if (c & (1u | UINT32_C(3) << 17 | 1u << 19 | UINT32_C(0x7) << 29 | UINT32_C(3) << 27)) { return 0; }   /* no IRQ, gather, scatter */
	if (((c >> 1) & 7u) - 1u > 1u || ((c >> 4) & 7u) - 1u > 1u || ((c >> 7) & 3u) != 0u) { return 0; }   /* 16/32-bit, dst incrementing */
	if (((c >> 11) & 7u) > 4u || ((c >> 14) & 7u) > 4u) { return 0; }
	const uint32_t tt = (c >> 20) & 7u;
	if (tt != 0u && tt != 2u) { return 0; }
	if (((c >> 23) & 3u) > 1u || ((c >> 25) & 3u) > 1u) { return 0; }
	return 1;
}
__attribute__((noinline)) int ar_aa_dlab(const uint32_t *w, unsigned nw, uint32_t out[16])
{
	for (unsigned i = 0; i < 16; i++) { out[i] = 0; }
	out[11] = (uint32_t)(uintptr_t)aa_buf;
	if (nw < 17 || w[0] != UINT32_C(0x42414c44)) { return -22; }
	const uint32_t nch = w[1], tmo = w[2], flags = w[3], caddr = w[4], pgap = w[5], foff = w[14], fn = w[15], nl = w[16];
	if (nch < 1u || nch > 2u || tmo > 80000000u || pgap > 100000u || nl < 1u || nl > AL_LLIW / 8u || nw != 17u + 5u * nl) { return -22; }
	if ((flags & 1u) && !al_src_ok(caddr, 1, 2)) { return -22; }
	if (foff < AL_LLIW || foff > AA_BUF_WORDS || fn > AA_BUF_WORDS - foff) { return -22; }
	for (uint32_t c = 0; c < nch; c++) {
		const uint32_t *p = w + 6 + 4 * c;
		if (p[0] & ~(UINT32_C(7) << 5 | UINT32_C(3) << 10 | UINT32_C(3) << 18 | UINT32_C(0x3ff) << 20)) { return -22; }
		if (!(p[0] & (1u << 10))) { return -22; }                                   /* destination: software handshake */
		if (p[1] & ~UINT32_C(0x1f)) { return -22; }                                 /* FCMODE, FIFO_MODE, PROTCTL only */
		if (p[2] != ~UINT32_C(0) && (p[2] > 255u || (p[2] >= 0x20u && p[2] <= 0x2fu))) { return -22; }
		if (p[3] >= nl) { return -22; }
	}
	const uint32_t *L = w + 17;
	for (uint32_t i = 0; i < nl; i++) {
		const uint32_t sar = L[5 * i], doff = L[5 * i + 1], items = L[5 * i + 2], ctl = L[5 * i + 3], nx = L[5 * i + 4];
		if (!al_ctl_ok(ctl) || items < 1u || items > 4095u) { return -22; }
		if (((ctl >> 4) & 7u) == 1u) {   /* 16-bit source items: only the fixed tap halfwords 0xe78 (chain A) and 0xe76 */
			if (((ctl >> 9) & 3u) != 2u || (sar != UINT32_C(0x0a110e78) && sar != UINT32_C(0x0a110e76)) || (items & 1u)) { return -22; }
		} else if (!al_src_ok(sar, items, (ctl >> 9) & 3u)) { return -22; }
		if (doff < AL_LLIW || doff + (((ctl >> 4) & 7u) == 1u ? items / 2u : items) > AA_BUF_WORDS || (nx != ~UINT32_C(0) && nx >= nl)) { return -22; }
	}
	const uint32_t en = (1u << nch) - 1u;
	if (aa_dr(0x3a0) & 0xffu) { return -16; }                                     /* a channel is on (the stream?) */
	/* the LLIs and the sentinel fill, written back to RAM */
	struct aa_lli *const T = (struct aa_lli *)aa_buf;
	for (uint32_t i = 0; i < nl; i++) {
		const uint32_t nx = L[5 * i + 4];
		T[i].sar = L[5 * i]; T[i].dar = (uint32_t)(uintptr_t)(aa_buf + L[5 * i + 1]);
		T[i].llp = nx == ~UINT32_C(0) ? 0u : (uint32_t)(uintptr_t)&T[nx];
		T[i].ctl = L[5 * i + 3] | UINT32_C(3) << 27; T[i].cth = L[5 * i + 2];
		T[i].pad[0] = T[i].pad[1] = T[i].pad[2] = 0;
	}
	for (uint32_t i = 0; i < fn; i++) { aa_buf[foff + i] = UINT32_C(0xa5a5a5a5); }
	ar_aa_dms_dc(aa_buf, 4u * AA_BUF_WORDS, 2);
	/* the controller and the channels */
	aa_dw(0x398, 1);
	aa_dw(0x3a0, en << 8);
	for (uint32_t o = 0x310; o <= 0x330; o += 8) { aa_dw(o, UINT32_C(0xff00)); aa_dw(o + 0x28, 0xffu); }
	volatile uint32_t *const mux = (volatile uint32_t *)(uintptr_t)AL_MUX;
	const uint32_t mux0 = *mux; uint32_t muxw = mux0; int mux_set = 0;
	out[10] = mux0;
	for (uint32_t c = 0; c < nch; c++) {
		const uint32_t *p = w + 6 + 4 * c, b = 0x58u * c, f = p[3];
		aa_dw(b + 0x00, T[f].sar); aa_dw(b + 0x08, T[f].dar); aa_dw(b + 0x10, (uint32_t)(uintptr_t)&T[f]);
		aa_dw(b + 0x18, T[f].ctl); aa_dw(b + 0x1c, T[f].cth);
		aa_dw(b + 0x40, p[0]);
		aa_dw(b + 0x44, p[1] | (8u + c) << 7 | c << 11);
		if (p[2] != ~UINT32_C(0)) { muxw = (muxw & ~(UINT32_C(0xff) << (8 * c))) | p[2] << (8 * c); mux_set = 1; }
	}
	if (mux_set) { *mux = muxw; }
	volatile const uint32_t *const cr = (volatile const uint32_t *)(uintptr_t)caddr;
	uint32_t done[2] = {~UINT32_C(0), ~UINT32_C(0)}, nread = 0, left = en, chen = 0;
	const uint32_t t0 = aa_dcyc();
	aa_dw(0x3a0, en << 8 | en);
	uint32_t t = t0, tp = t0;
	for (;;) {
		t = aa_dcyc();
		if (t - tp >= pgap) {
			tp = t; chen = aa_dr(0x3a0) & 0xffu;
			for (uint32_t c = 0; c < nch; c++) { if ((left >> c & 1u) && !(chen >> c & 1u)) { done[c] = t - t0; left &= ~(1u << c); } }
			if (!left) { break; }
		}
		if (t - t0 > tmo) { break; }
		if (flags & 1u) { (void)*cr; nread++; }
	}
	out[12] = t - t0; out[14] = chen;
	int st = 0;
	if (left) {
		st = -62;
		aa_dw(0x3a0, en << 8);
		for (unsigned k = 0; k < 100000u && (aa_dr(0x3a0) & en); k++) { }
		if (aa_dr(0x3a0) & en) { st = -5; }
	}
	out[1] = done[0]; out[2] = done[1];
	out[3] = aa_dr(0x08); out[5] = aa_dr(0x1c); out[13] = aa_dr(0x10);
	if (nch > 1u) { out[4] = aa_dr(0x58 + 0x08); out[6] = aa_dr(0x58 + 0x1c); }
	out[7] = aa_dr(0x2e0); out[8] = aa_dr(0x2c0); out[9] = nread;
	if (mux_set) { *mux = mux0; }
	for (uint32_t o = 0x338; o <= 0x358; o += 8) { aa_dw(o, 0xffu); }
	if (!(aa_dr(0x3a0) & 0xffu)) { aa_dw(0x398, 0); }
	ar_aa_dms_dc(aa_buf, 4u * AA_BUF_WORDS, 0);
	out[15] = read32(BB + 0x9f8);
	out[0] = (uint32_t)st;
	return 0;
}
/* DLAB clock log (magic 'CLKL'): u32 magic, count (<= 5000), period cycles (100..1000000), with_dma (0/1), tap.
 * Every period cycles the CPU writes {mcycle, BB+0xe90, DAR of channel 0} to aa_buf from word 512; with_dma runs
 * channel 0 meanwhile on a circular list of 4 LLIs x 1024 reads of the tap into the last 16 KiB of aa_buf (words
 * 12288..16383, a ring as the stream's), so the log has at most 3925 entries then.
 * Reply as DLAB: [0] status, [12] cycles in all, [11] aa_buf. */
__attribute__((noinline)) int ar_aa_clkl(const uint32_t *w, unsigned nw, uint32_t out[16])
{
	for (unsigned i = 0; i < 16; i++) { out[i] = 0; }
	out[11] = (uint32_t)(uintptr_t)aa_buf;
	if (nw != 5 || w[0] != UINT32_C(0x4c4b4c43)) { return -22; }
	const uint32_t n = w[1], per = w[2], dma = w[3], tap = w[4];
	const uint32_t maxn = dma ? (12288u - AL_LLIW) / 3u : (AA_BUF_WORDS - AL_LLIW) / 3u;
	if (!n || n > maxn || per < 100u || per > 1000000u || dma > 1u || (uint64_t)n * per > 80000000u) { return -22; }
	if (dma && tap != UINT32_C(0x0a110e78) && tap != UINT32_C(0x0a110e74)) { return -22; }
	if (aa_dr(0x3a0) & 0xffu) { return -16; }
	struct aa_lli *const T = (struct aa_lli *)aa_buf;
	if (dma) {
		for (uint32_t i = 0; i < 4; i++) {
			T[i].sar = tap; T[i].dar = (uint32_t)(uintptr_t)(aa_buf + 12288u + 1024u * i);
			T[i].llp = (uint32_t)(uintptr_t)&T[(i + 1) & 3u];
			T[i].ctl = (UINT32_C(2) << 1 | UINT32_C(2) << 4 | UINT32_C(2) << 9 | UINT32_C(1) << 25) | UINT32_C(3) << 27; T[i].cth = 1024;
			T[i].pad[0] = T[i].pad[1] = T[i].pad[2] = 0;
		}
		ar_aa_dms_dc(aa_buf, 4u * AL_LLIW, 2);
		aa_dw(0x398, 1); aa_dw(0x3a0, UINT32_C(0x100));
		for (uint32_t o = 0x310; o <= 0x330; o += 8) { aa_dw(o, UINT32_C(0xff00)); aa_dw(o + 0x28, 0xffu); }
		aa_dw(0x00, T[0].sar); aa_dw(0x08, T[0].dar); aa_dw(0x10, (uint32_t)(uintptr_t)&T[0]);
		aa_dw(0x18, T[0].ctl); aa_dw(0x1c, T[0].cth); aa_dw(0x40, UINT32_C(3) << 10); aa_dw(0x44, 4);
		aa_dw(0x3a0, UINT32_C(0x101));
	}
	volatile const uint32_t *const e90 = (volatile const uint32_t *)(uintptr_t)UINT32_C(0x0a110e90);
	uint32_t *L = aa_buf + AL_LLIW;
	const uint32_t t0 = aa_dcyc();
	uint32_t next = t0;
	for (uint32_t i = 0; i < n; i++) {
		while ((int32_t)(aa_dcyc() - next) < 0) { }
		const uint32_t c = aa_dcyc(), b = *e90, d = dma ? aa_dr(0x08) : 0u;
		L[3 * i] = c; L[3 * i + 1] = b; L[3 * i + 2] = d;
		next += per;
	}
	out[12] = aa_dcyc() - t0;
	int st = 0;
	if (dma) {
		out[7] = aa_dr(0x2e0);
		aa_dw(0x3a0, UINT32_C(0x100));
		for (unsigned k = 0; k < 100000u && (aa_dr(0x3a0) & 1u); k++) { }
		if (aa_dr(0x3a0) & 1u) { st = -5; }
		for (uint32_t o = 0x338; o <= 0x358; o += 8) { aa_dw(o, 0xffu); }
		if (!(aa_dr(0x3a0) & 0xffu)) { aa_dw(0x398, 0); }
	}
	ar_aa_dms_dc(aa_buf, 4u * AA_BUF_WORDS, 2);
	out[15] = read32(BB + 0x9f8);
	out[0] = (uint32_t)st;
	return 0;
}
