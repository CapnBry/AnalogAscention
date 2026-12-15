// SPDX-License-Identifier: GPL-3.0-or-later
/* Host test of the dmafuse radio code (firmware/dmafuse/fuse.inc, the text that mkfuse.py appends to the radio's
 * rf_device.c): the same source compiled for the PC against a simulated DW_ahb_dmac (two channels on the hardware
 * handshake, LLIs), simulated taps / e90 / the rate word, the handshake mux, the clock registers (hclk, CPU clock,
 * mtime) and a zero-copy USB queue. (The lab's tools/mr2_test.c, for the production subset.)
 *   make fusetest      (cc -O1 -Wall -Wextra -Iengine -o build/fuse_test firmware/dmafuse/fuse_test.c engine/aa_fusion.c)
 * Checks (prints PASS or every failure):
 *   HCLK: the refusals (wrong MHz / dead-man time / c, a clock not at stock, a stream on, raised already); the raise
 *   writes exactly 0x14001101, 0x94001101; a wrong read-back lowers at once; renew; the dead man; op 3; a foreign
 *   clock value is never written over; the lowering writes exactly 0x14001101, 0x12001101.
 *   STREAM mode 61: the refusals; the configuration (hardware handshake 4 / 6, the mux 0x0604, put back at the stop);
 *   frames: magic, seq, unit index, k, trailer, frame-header checksum, flags, the measured P, the rate word, the stamps
 *   (e90 at the stamp reads), payload = the samples the simulated DMA read, and on the 20 MS/s geometry (reads every
 *   20 cycles, A and B in turn, native period 20) every read its own native sample, B one native after A;
 *   with the lab tools' n (0x034008bf) the same stream.
 *   Clock and stream together: the clock lowered at STREAM 0, at another mode, at an error stop (a unit that never
 *   ends: code 74), by the dead man while streaming (code 85, error frame), by op 3 (code 84); always after the
 *   channels are off; a restart of mode 61 keeps it raised; a raise refused while a stream is on.
 *   Every frame also through the engine's parser (engine/aa_fusion.c): the same fields.
 *   No register write outside the DMAC's channel 0 / 1 / common registers, the mux and the clock word 0x0a104004;
 *   no clock word but the three constants. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#define AA_FUSION 1
#include "aa_fusion.h"   /* (the engine's parser, engine/aa_fusion.c: every frame the radio code makes is parsed by it too) */

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

/* ---------------- simulated machine ---------------- */
static uint32_t cyc;                       /* mcycle */
#define MEMB 98304u
#define BUS0 UINT32_C(0x00240000)
static uint8_t mem[MEMB] __attribute__((aligned(64)));
static uint32_t mux = 0x00112233u, nmuxw, bad_writes;
/* signal model: native period simN cycles; A(k), B(k) deterministic */
static uint32_t simN = 20;
static uint32_t hsh(uint32_t k) { k ^= k >> 16; k *= 0x7feb352du; k ^= k >> 15; k *= 0x846ca68bu; k ^= k >> 16; return k; }
static uint32_t shA, shB;                 /* each antenna's level: its samples shifted down by this many bits */
static uint32_t scl(uint32_t h, uint32_t sh) { const int i = (int8_t)h >> sh, q = (int8_t)(h >> 8) >> sh; return (uint32_t)(uint8_t)i | (uint32_t)(uint8_t)q << 8; }
static uint32_t sA(uint32_t k) { const uint32_t h = hsh(k); return scl((h & 0xffu) | (h >> 8 & 0xffu) << 8, shA); }
static uint32_t sB(uint32_t k) { return scl(hsh(k ^ 0x5a5a5a5au) & 0xffffu, shB); }
static uint32_t pw(uint32_t h) { const int i = (int8_t)h, q = (int8_t)(h >> 8); return (uint32_t)(i * i + q * q); }
static uint32_t nat(uint32_t t) { return t / simN; }
static uint32_t e90v(uint32_t t) { return (t / 4u) % 1703937u; }
static uint32_t wt[MEMB / 2];               /* per destination halfword: the read time of the item that wrote it */
struct ch { uint32_t en, sar, dar, llp, ctl, cth, done, cfglo, cfghi, nextt; };
static struct ch C[2];
static uint32_t dmacfg, rawerr, stall_after = ~0u, items_total;
static uint32_t hw_period = 40, hw_off1 = 20;
/* the order of events: DMA off (ChEnReg 0x0300 written with a channel on) and clock writes */
static int ev_n; static char ev[256];
static void evt(char c) { if (ev_n < 255) { ev[ev_n++] = c; ev[ev_n] = 0; } }
static uint32_t *M32(uint32_t bus) { return (uint32_t *)(void *)(mem + (bus - BUS0)); }
static void load_lli(int c, uint32_t llp)
{
	const uint32_t *l = M32(llp);
	C[c].sar = l[0]; C[c].dar = l[1]; C[c].llp = l[2]; C[c].ctl = l[3]; C[c].cth = l[4] & 0xfffu; C[c].done = 0;
}
static uint32_t src(uint32_t a, uint32_t t)
{
	if (a == 0x0a110e90u) return e90v(t);
	if (a == 0x0a110e78u) return sA(nat(t));
	if (a == 0x0a110e74u) return sB(nat(t)) << 16 | 0x000cu;
	printf("FAIL: DMA source %08x\n", a); fails++; return 0;
}
static void item(int c, uint32_t t)
{
	const uint32_t w = (C[c].ctl >> 1) & 7u;   /* dst width 1 = 16, 2 = 32 */
	const uint32_t v = src(C[c].sar, t), d = C[c].dar;
	if (d < BUS0 || d + 4 > BUS0 + MEMB) { printf("FAIL: DMA destination %08x\n", d); fails++; C[c].en = 0; return; }
	if (w == 1) { *(uint16_t *)(void *)(mem + d - BUS0) = (uint16_t)v; C[c].dar += 2; }
	else { *(uint32_t *)(void *)(mem + d - BUS0) = v; C[c].dar += 4; }
	wt[(d - BUS0) / 2] = t;
	items_total++;
	if (++C[c].done >= C[c].cth) {
		if (C[c].llp) { load_lli(c, C[c].llp); C[c].nextt = t + hw_period; } else { C[c].en = 0; }
	}
}
static void sim_run(void)
{
	for (int c = 0; c < 2; c++) {
		if (!C[c].en) continue;
		const uint32_t tt = (C[c].ctl >> 20) & 7u, sw = (C[c].cfglo >> 11) & 1u, hs = (C[c].cfghi >> (c ? 11 : 7)) & 0xfu;
		if (tt != 2u || sw) { printf("FAIL: channel %d not P2M on the hardware handshake (tt %u sw %u)\n", c, tt, sw); fails++; C[c].en = 0; continue; }
		if ((mux & 0xffffu) != 0x0604u) continue;           /* (no request line routed: no reads) */
		(void)hs;
		while (C[c].en && (int32_t)(cyc - C[c].nextt) >= 0) {
			const uint32_t t = C[c].nextt; C[c].nextt += hw_period;
			if (items_total >= stall_after) { C[c].nextt = cyc + 0x40000000u; break; }   /* (failure injection: the DMA stalls) */
			item(c, t);
		}
	}
}
static uint32_t dr(uint32_t o)
{
	cyc += 30; sim_run();
	const uint32_t c = o >= 0x58u && o < 0xb0u ? 1u : 0u, r = o - 0x58u * c;
	if (o == 0x3a0u) return C[0].en | C[1].en << 1;
	if (o == 0x2e0u) return rawerr;
	if (o == 0x398u) return dmacfg;
	if (o < 0xb0u) {
		switch (r) { case 0x00: return C[c].sar; case 0x08: return C[c].dar; case 0x10: return C[c].llp; case 0x18: return C[c].ctl;
		             case 0x1c: return C[c].done; case 0x40: return C[c].cfglo; case 0x44: return C[c].cfghi; default: break; }
	}
	printf("FAIL: DMAC read of %03x\n", o); fails++;
	return 0;
}
static void dw(uint32_t o, uint32_t v)
{
	cyc += 4; sim_run();
	const uint32_t c = o >= 0x58u && o < 0xb0u ? 1u : 0u, r = o - 0x58u * c;
	if (o == 0x3a0u) {
		if ((v & 0x0300u) == 0x0300u && !(v & 3u)) evt('D');
		for (int k = 0; k < 2; k++) if ((v >> (8 + k)) & 1u) {
			if ((v >> k) & 1u) { if (!C[k].en) { C[k].en = 1; if (C[k].llp) load_lli(k, C[k].llp); C[k].nextt = cyc + 60u + (k ? hw_off1 : 0u); } }
			else C[k].en = 0;
		}
		if (v & 0xfcfcu) bad_writes++;
		return;
	}
	if (o == 0x398u) { dmacfg = v; return; }
	if (o >= 0x310u && o <= 0x358u) return;                 /* Mask* / Clear* */
	if (o < 0xb0u && (r == 0x00 || r == 0x08 || r == 0x10 || r == 0x18 || r == 0x1c || r == 0x40 || r == 0x44)) {
		if (C[c].en) { printf("FAIL: channel %u register %02x written while enabled\n", c, r); fails++; }
		if (r == 0x00) C[c].sar = v; else if (r == 0x08) C[c].dar = v; else if (r == 0x10) C[c].llp = v & ~3u;
		else if (r == 0x18) C[c].ctl = v; else if (r == 0x1c) C[c].cth = v & 0xfffu; else if (r == 0x40) C[c].cfglo = v; else C[c].cfghi = v;
		return;
	}
	printf("FAIL: DMAC write to %03x\n", o); fails++; bad_writes++;
}
/* USB zero-copy queue (depth 4); a transfer takes 20000 cycles once started; frames copied out when complete */
struct fr { const uint8_t *p; uint32_t len, t; };
static struct fr Q[4]; static uint32_t qn;
#define MAXF 3000
static uint8_t *got[MAXF]; static uint32_t gotlen[MAXF], ngot, *gta[MAXF], *gta4[MAXF], *gtb[MAXF], gts[MAXF][2];
struct fupub { uint32_t S, SS, AOFF, U; };
static struct fupub fup(void);
static unsigned txroom(void) { return 4u - qn; }
static void txpoll(void)
{
	cyc += 20;
	if (qn && cyc - Q[0].t >= 20000u) {
		if (ngot < MAXF) {   /* the frame, and the read times of its slot's A / B items and stamps (the slot is held until now) */
			got[ngot] = malloc(Q[0].len); memcpy(got[ngot], Q[0].p, Q[0].len); gotlen[ngot] = Q[0].len;
			const struct fupub P = fup(); const uint32_t off = (uint32_t)(Q[0].p - mem), j = P.SS ? off / P.SS : 0;
			gta[ngot] = malloc(4 * 2016); gta4[ngot] = malloc(4 * 2016); gtb[ngot] = malloc(4 * 2016);   /* (channel 0: 16- and 32-bit items) */
			for (uint32_t p = 0; p < P.U && p < 2016; p++) { gta[ngot][p] = wt[(j * P.SS + P.AOFF + 8 + 2 * p) / 2]; gta4[ngot][p] = wt[(j * P.SS + P.AOFF + 8 + 4 * p) / 2]; gtb[ngot][p] = wt[(j * P.SS + 96 + 4 * p) / 2]; }
			gts[ngot][0] = wt[(j * P.SS + P.AOFF + 4) / 2]; gts[ngot][1] = wt[(j * P.SS + P.AOFF) / 2];
			ngot++; }
		memmove(Q, Q + 1, sizeof(Q[0]) * 3); qn--; if (qn) Q[0].t = cyc;
	}
}
static int zcbusy(const uint8_t *p) { for (uint32_t i = 0; i < qn; i++) if (Q[i].p == p) return 1; return 0; }
static void send(const uint8_t *p, uint32_t len) { if (qn >= 4) { printf("FAIL: send on a full queue\n"); fails++; return; } Q[qn].p = p; Q[qn].len = len; Q[qn].t = cyc; if (!qn) Q[0].t = cyc; qn++; }
/* the clock registers */
static uint32_t R_HCK = 0x12001101u, R_CCK = 0x11001100u, R_CLK0 = 0x1000u, R_MT;
static int nlog, hck_stuck; static uint32_t la[64], lv[64];
static uint32_t rd(uint32_t a)
{
	if (a == 0xe000bff8u) { R_MT += 400u; return R_MT; }
	if (a == 0x0a104004u) return R_HCK;
	if (a == 0x0a104014u) return R_CCK;
	if (a == 0x0a104000u) return R_CLK0;
	printf("FAIL: read of %08x\n", a); fails++; return 0;
}
static void wr(uint32_t a, uint32_t v)
{
	if (nlog < 64) { la[nlog] = a; lv[nlog] = v; nlog++; }
	evt('K');
	if (a != 0x0a104004u) { printf("FAIL: clock write to %08x\n", a); fails++; bad_writes++; return; }
	if (v != 0x14001101u && v != 0x94001101u && v != 0x12001101u) { printf("FAIL: clock word %08x\n", v); fails++; bad_writes++; }
	if (hck_stuck) { v &= ~UINT32_C(0x80000000); }
	R_HCK = v;
}
static uint32_t simW = 0x30000000u;

#define FU_HOST 1
#define FU_DR(o) dr(o)
#define FU_DW(o, v) dw((o), (v))
#define FU_CYC() (cyc += 2, sim_run(), cyc)
#define FU_BB(o) ((o) == 0x20cu ? simW : (printf("FAIL: BB read %x\n", (unsigned)(o)), fails++, 0u))
#define FU_MUXR() (mux)
#define FU_MUXW(v) (mux = (v), nmuxw++)
#define FU_RD(a) rd(a)
#define FU_CKW(a, v) wr((a), (v))
#define FU_SPIN() (cyc += 1000u)
#define FU_MTIME() rd(UINT32_C(0xe000bff8))
#define FU_DC(p, l, op) ((void)(p), (void)(l), (void)(op))
#define FU_MEM (mem)
#define FU_MEMB MEMB
#define FU_BUS(off) (BUS0 + (uint32_t)(off))
#define FU_TXROOM() txroom()
#define FU_TXPOLL() txpoll()
#define FU_ZCBUSY(p) zcbusy(p)
#define FU_SEND(p, l) send((p), (l))
#define FU_OPT __attribute__((noinline))
#define FU_CKOPT __attribute__((noinline))
static uint32_t FU_MISA(void) { return 0x4090910du; }
#include "fuse.inc"
static struct fupub fup(void) { struct fupub r = {fu.S, fu.SS, fu.AOFF, fu.U}; return r; }

/* ---------------- frame checks ---------------- */
static uint32_t le(const uint8_t *p, int n) { uint32_t v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i]; return v; }
struct res { uint32_t frames, units_bad, flag2, flag4, err, notone, P256min, P256max, stampbad, w20, kinds[8], levbad, rulebad, last76; };
/* decode and check every captured frame from index f0: U pairs; geom: reads 20 cycles apart, each its own native
   sample, B one after A */
static struct res check_frames(uint32_t f0, uint32_t U, int geom)
{
	struct res r; memset(&r, 0, sizeof r); r.P256min = ~0u;
	int first = 1; uint32_t lastseq = 0, lastunit = 0, plev[3] = {0, 0, 0};
	for (uint32_t i = f0; i < ngot; i++) {
		const uint8_t *f = got[i]; const uint32_t len = gotlen[i];
		CHECK(f[0] == 0xaa, "frame %u byte 0 %02x", i, f[0]);
		uint8_t x = 0xff; for (int q = 0; q < 17; q++) x ^= f[q];
		CHECK(x == f[17], "frame %u header checksum", i);
		const uint32_t L = le(f + 1, 4); CHECK(L + 19 == len, "frame %u length %u vs %u", i, L, len);
		CHECK(f[18 + L] == 0xbb, "frame %u trailer", i);
		const uint8_t *h = f + 18;
		CHECK(le(h, 4) == 0x31504141u, "frame %u magic", i);
		const uint32_t seq = le(h + 4, 4), k = le(h + 8, 4), unit = le(h + 12, 4), fl = h[25];
		if (!first) CHECK(seq == lastseq + 1, "frame %u seq %u after %u", i, seq, lastseq);
		lastseq = seq; r.frames++;
		CHECK(h[24] == 61 && h[26] == 1 && h[27] == 16 && h[77] == 255 && (h[65] & 3u) == 3u, "frame %u mode / level / format / misa", i);
		aa_fusion_frame_t ef; const int pr = aa_fusion_parse(h, L, &ef);
		CHECK(pr == ((fl & 4) ? 1 : 0) && ef.seq == seq && ef.k == k && ef.sources == h[76] && ef.level_a == le(h + 56, 2) && ef.level_b == le(h + 58, 2) && ef.p256 == le(h + 28, 4) && ef.e90_b == le(h + 44, 4)
		      && (pr == 1 ? ef.error == (int)le(h + 32, 4) : ef.pairs == h + 78), "frame %u: the engine's parser says %d", i, pr);
		if (fl & 4) { r.flag4++; r.err = le(h + 32, 4); CHECK(L == 78 && k == 0, "error frame %u: L %u k %u", i, L, k); continue; }
		if (!first) CHECK(unit == lastunit + 1, "frame %u unit %u after %u", i, unit, lastunit);
		lastunit = unit;
		CHECK(k == U && L == 78 + 4 * U, "frame %u k %u L %u", i, k, L);
		CHECK((fl & ~2u) == 0x40u, "frame %u flags %02x", i, fl);
		CHECK(le(h + 16, 4) == 0 && le(h + 42, 2) == 0 && le(h + 60, 4) == 0 && h[64] == 0, "frame %u: mr2's SW-only fields not 0", i);
		const uint32_t kd = h[76] & 3u, tail = (h[76] >> 2) & 1u, pol = (h[76] >> 4) & 3u, la = le(h + 56, 2), lb = le(h + 58, 2);
		CHECK(kd <= 2u && !(h[76] & 0xc8u) && (!tail || (kd && pol == 1u)) && (pol == 1u || (la == 0 && lb == 0)), "frame %u sources %02x", i, h[76]);
		r.kinds[kd + 4u * tail]++;
		if (pol == 1u && !(fl & 2)) {   /* the levels: the payload's last 16 reads of each antenna read (a tail's level not checked here) */
			uint32_t s0 = 0, s1 = 0; for (uint32_t p = U - 16u; p < U; p++) { const uint32_t w = le(h + 78 + 4 * p, 4); s0 += pw(w); s1 += pw(w >> 16); }
			const uint32_t ea = kd == 2u ? 0u : s0 / 16u, eb = kd == 0u || kd == 2u ? s1 / 16u : 0u;
			if ((kd != 2u && la != ea) || (kd != 1u && lb != eb) || (tail && (!la || !lb))) { r.levbad++; if (r.levbad < 4) printf("  frame %u kind %u tail %u: levels %u %u, expected %u %u\n", i, kd, tail, la, lb, ea, eb); }
		}
		if (!first && pol == 1u && plev[2] == 1u) {   /* this unit's sources from the unit before's levels (U4's rule, hy 200, floor 48) */
			const uint32_t hi = plev[0] > plev[1] ? plev[0] : plev[1], lw = plev[0] > plev[1] ? plev[1] : plev[0];
			const uint32_t want = plev[0] && plev[1] && hi * 100u > lw * 200u && hi >= 48u ? (plev[0] > plev[1] ? 1u : 2u) : 0u;
			if (kd != want || tail != (want != 0u)) { r.rulebad++; if (r.rulebad < 4) printf("  frame %u: kind %u tail %u after levels %u %u\n", i, kd, tail, plev[0], plev[1]); }
		}
		plev[0] = la; plev[1] = lb; plev[2] = pol == 1u && !(fl & 2);
		r.last76 = h[76];
		CHECK(le(h + 48, 2) == U && le(h + 50, 2) == U, "frame %u items %u %u", i, le(h + 48, 2), le(h + 50, 2));
		if (fl & 2) r.flag2++;
		const uint32_t P = le(h + 28, 4); if (P < r.P256min) r.P256min = P; if (P > r.P256max) r.P256max = P;
		r.w20 = le(h + 36, 4);
		/* the stamps: channel 0's e90 low half, channel 1's e90, at their own reads */
		if (le(h + 40, 2) != (e90v(gts[i][0]) & 0xffffu) || le(h + 44, 4) != e90v(gts[i][1])) r.stampbad++;
		const uint8_t *Pl = h + 78;
		uint32_t bad = 0;
		for (uint32_t p = 0; p < U; p++) {
			const uint32_t ta = kd == 2u ? gta4[i][p] : gta[i][p], tb = gtb[i][p], w = le(Pl + 4 * p, 4);
			const uint32_t e0 = kd == 2u ? sB(nat(ta)) : sA(nat(ta)), e1 = kd == 1u ? sA(nat(tb)) : sB(nat(tb));
			if ((w & 0xffffu) != e0 || (w >> 16) != e1) bad++;
			if (geom && (nat(tb) != nat(ta) + 1u || tb - ta != 20u || (p && nat(ta) != nat(kd == 2u ? gta4[i][p - 1] : gta[i][p - 1]) + 2u))) r.notone++;
		}
		if (bad) { r.units_bad++; if (r.units_bad < 4) printf("  frame %u (unit %u, flags %02x): %u of %u pairs not as read\n", i, unit, fl, bad, U); }
		first = 0;
	}
	return r;
}
static void loop_units(uint32_t n)
{
	const uint32_t target = ngot + n;
	for (uint32_t it = 0; it < 60u * n + 200u && ngot < target; it++) {
		ar_fu_tick(rd(0xe000bff8u));                  /* main's loop: the dead man, the gate, the rest, the service */
		ar_fu_gate();
		cyc += 3000;
		if (txroom() > 1u || fu.err) { int hd = 0; (void)ar_fu_dms(2, 0, 0, 0, &hd); } else txpoll();
	}
}
static int stream61(uint32_t tap, uint32_t n) { int hd = 0; const int r = ar_fu_dms(1, 61, tap, n, &hd); CHECK(hd, "mode 61 not taken"); return r; }
/* main.c's STREAM request: another mode first lowers the clock (ar_fu_stream_other), then ar_aa_dms(0) */
static void stream_other(void) { ar_fu_stream_other(); int hd = 0; (void)ar_fu_dms(0, 0, 0, 0, &hd); }
static void drain(void) { for (int i = 0; i < 200 && qn; i++) { cyc += 30000; txpoll(); } }
static int hclk(uint32_t op, uint32_t a, uint32_t b, uint32_t c, unsigned streaming, uint32_t o[16]) { const uint32_t w[5] = {0x4b43524du, op, a, b, c}; return ar_fu_hclk(w, o, streaming); }
static void reset_sim(void) { memset(C, 0, sizeof C); dmacfg = 0; rawerr = 0; qn = 0; stall_after = ~0u; items_total = 0; ev_n = 0; ev[0] = 0; nlog = 0; }

int main(void)
{
	uint32_t o[16];
	/* ---- HCLK alone ---- */
	{
		CHECK(hclk(1, 400, 1000, 0, 0, o) == -22 && hclk(1, 150, 1000, 0, 0, o) == -22 && hclk(1, 300, 50, 0, 0, o) == -22 && hclk(1, 300, 120001, 0, 0, o) == -22 && hclk(1, 300, 1000, 1, 0, o) == -22 && nlog == 0, "raise: bad arguments refused");
		CHECK(hclk(7, 0, 0, 0, 0, o) == -22 && hclk(4, 1, 0, 0, 0, o) == -22 && hclk(8, 0, 0, 0, 0, o) == -22, "lab ops refused");
		{ const uint32_t w[5] = {0x12345678u, 1, 300, 1000, 0}; CHECK(ar_fu_hclk(w, o, 0) == -22 && nlog == 0, "wrong magic refused"); }
		CHECK(hclk(1, 300, 1000, 0, 1, o) == -16 && nlog == 0, "raise while a stream is on refused");
		R_HCK = 0x92001101u; CHECK(hclk(1, 300, 1000, 0, 0, o) == -1 && nlog == 0, "raise: hclk not stock refused");
		R_HCK = 0x12001101u; R_CCK = 0x91011100u; CHECK(hclk(1, 300, 1000, 0, 0, o) == -1 && nlog == 0, "raise: CPU clock not stock refused");
		R_CCK = 0x11001100u;
		CHECK(hclk(2, 0, 1000, 0, 0, o) == -1, "renew while not raised refused");
		int st = hclk(1, 300, 1000, 0, 0, o);
		CHECK(st == 0 && nlog == 2 && la[0] == 0x0a104004u && lv[0] == 0x14001101u && lv[1] == 0x94001101u && R_HCK == 0x94001101u, "raise 300: words %08x %08x", lv[0], lv[1]);
		CHECK(o[0] == 0x94001101u && o[1] == 0x11001100u && o[3] == 300 && o[4] == 1 && o[5] >= 990 && o[5] <= 1000 && o[6] == 1 && o[8] == 0x94001101u && o[9] == 0x94001101u && o[15] == 0x31535546u, "raise reply");
		CHECK(hclk(1, 300, 1000, 0, 0, o) == -16 && nlog == 2, "raise twice refused");
		CHECK(hclk(2, 0, 50, 0, 0, o) == -22 && hclk(2, 0, 2000, 0, 0, o) == 0 && o[5] >= 1990, "renew");
		/* the dead man: not before its time, then lowered */
		ar_fu_tick(fu_last + 40000u * 1000u); CHECK(aa_fu_armed == 1 && R_HCK == 0x94001101u, "dead man early");
		nlog = 0; ar_fu_tick(fu_last + 40000u * 1001u);
		CHECK(aa_fu_armed == 0 && R_HCK == 0x12001101u && nlog == 2 && lv[0] == 0x14001101u && lv[1] == 0x12001101u, "dead man: lowered (%u writes)", nlog);
		CHECK(hclk(0, 0, 0, 0, 0, o) == 0 && o[7] == 1 && o[10] == 1 && o[3] == 0 && o[4] == 0, "status after the dead man");
		/* op 3 */
		CHECK(hclk(1, 300, 5000, 0, 0, o) == 0, "raise again"); nlog = 0;
		CHECK(hclk(3, 0, 0, 0, 0, o) == 0 && R_HCK == 0x12001101u && nlog == 2 && aa_fu_armed == 0, "op 3 lowers");
		nlog = 0; CHECK(hclk(3, 0, 0, 0, 0, o) == 0 && nlog == 0, "op 3 at stock: no write");
		/* a foreign value is never written over */
		R_HCK = 0x91001101u; nlog = 0; CHECK(hclk(3, 0, 0, 0, 0, o) == -5 && nlog == 0 && R_HCK == 0x91001101u, "op 3 leaves a foreign value alone");
		R_HCK = 0x12001101u;
		/* a read-back that is not the word written: lowered at once */
		hck_stuck = 1; nlog = 0; st = hclk(1, 300, 1000, 0, 0, o); hck_stuck = 0;
		CHECK(st == -5 && aa_fu_armed == 0 && R_HCK == 0x12001101u && nlog == 4 && o[9] == 0x14001101u, "raise read-back wrong: lowered (st %d, %u writes, hclk %08x)", st, nlog, R_HCK);
	}
	/* ---- mode 61: refusals ---- */
	reset_sim();
	CHECK(stream61(0, 0x3fu) == -22, "SW variant (n bit 7 clear) refused");
	CHECK(stream61(0, 0xffu) == -22, "12-bit (n bit 6) refused");
	CHECK(stream61(0, 0x81u) == -22, "U 32 refused");
	CHECK(stream61(0, 0x100000bfu) == -22, "n bits 31:28 refused");
	CHECK(stream61(0x0a110e78u, 0xbfu) == -22 && stream61(0x0a110e90u, 0xbfu) == -22 && stream61(0x0a110e74u, 0xbfu) == -22, "probe / lab / other taps refused");
	C[0].en = 1; C[0].ctl = 2u << 20; CHECK(stream61(0, 0xbfu) == -16, "channel busy refused"); C[0].en = 0;
	CHECK(nlog == 0 && nmuxw == 0, "refusals touched nothing");
	/* ---- mode 61 on the 20 MS/s geometry: 20-cycle reads A, B in turn, native period 20 (hclk 300, rate word 0x30000000) ---- */
	reset_sim(); cyc = 999; simN = 20; hw_period = 40; hw_off1 = 20; nmuxw = 0; mux = 0x00112233u; simW = 0x30000000u;
	{
		CHECK(hclk(1, 300, 3000, 0, 0, o) == 0, "raise for the stream");
		const uint32_t f0 = ngot; int r = stream61(0, 0xbfu); CHECK(r == 0, "start (%d)", r);
		CHECK(fu.S == 5 && fu.SS == 16352u && fu.TOFF == 16288u && fu.U == 2016u, "layout S %u SS %u", fu.S, fu.SS);
		CHECK((mux & 0xffffu) == 0x0604u && (mux >> 16) == 0x0011u, "mux %08x", mux);
		CHECK(C[0].cfglo == 1u << 10 && C[1].cfglo == 1u << 10 && C[0].cfghi == (4u | 8u << 7) && C[1].cfghi == (4u | 9u << 7 | 1u << 11) && dmacfg == 1, "channel configuration");
		for (int i = 0; i < 6; i++) { loop_units(5); CHECK(hclk(2, 0, 3000, 0, 1, o) == 0, "renew while streaming"); }
		struct res s = check_frames(f0, 2016, 1);
		CHECK(s.frames >= 30 && s.units_bad == 0 && s.flag2 == 0 && s.flag4 == 0 && s.stampbad == 0, "pairs: frames %u bad %u broken %u err %u stamps %u", s.frames, s.units_bad, s.flag2, s.flag4, s.stampbad);
		CHECK(s.notone == 0, "20 MS/s geometry: %u reads not their own native sample", s.notone);
		CHECK(s.P256min >= 40u * 256u && s.P256max < 42u * 256u && s.w20 == 0x30000000u, "measured P %u .. %u / 256, rate word %08x", s.P256min, s.P256max, s.w20);
		CHECK(R_HCK == 0x94001101u && aa_fu_armed, "clock raised while streaming");
		/* a restart of mode 61 keeps the clock */
		nlog = 0; r = stream61(0, 0xbfu); CHECK(r == 0 && nlog == 0 && R_HCK == 0x94001101u, "restart keeps the clock");
		CHECK(hclk(1, 300, 3000, 0, 1, o) == -16, "raise while streaming refused");
		loop_units(3);
		/* STREAM 0: DMA off, then the clock lowered; mux back */
		ev_n = 0; nlog = 0; int hd = 0; r = ar_fu_dms(0, 0, 0, 0, &hd); drain();
		CHECK(r == 0 && hd && C[0].en == 0 && C[1].en == 0 && dmacfg == 0 && mux == 0x00112233u, "STREAM 0: off, mux back");
		CHECK(R_HCK == 0x12001101u && !aa_fu_armed && !strcmp(ev, "DKK"), "STREAM 0: lowered after the DMA (%s)", ev);
	}
	/* ---- the lab tools' n (0x034008bf: P, lag check, stamps bits): the same stream; at the stock clock's spacing ---- */
	reset_sim(); cyc = 5555; simN = 18; hw_period = 52; hw_off1 = 24; mux = 0x00112233u; simW = 0x276db6dcu;
	{
		const uint32_t f0 = ngot; int r = stream61(0, 0x034008bfu); CHECK(r == 0, "start with the lab n (%d)", r);
		loop_units(10);
		struct res s = check_frames(f0, 2016, 0);
		CHECK(s.frames >= 10 && s.units_bad == 0 && s.flag4 == 0 && s.P256min >= 52u * 256u && s.P256max < 55u * 256u && s.w20 == 0x276db6dcu, "lab n: frames %u bad %u P %u .. %u", s.frames, s.units_bad, s.P256min, s.P256max);
		/* another mode requested: stopped (no error frame), nothing to lower */
		nlog = 0; stream_other(); drain();
		CHECK(!fu.on && C[0].en == 0 && C[1].en == 0 && mux == 0x00112233u && nlog == 0, "another mode: stopped");
	}
	/* ---- U 64, raised, another mode: stopped, then lowered ---- */
	reset_sim(); cyc = 77; simN = 20; hw_period = 40; hw_off1 = 20; simW = 0x30000000u;
	{
		CHECK(hclk(1, 300, 3000, 0, 0, o) == 0, "raise");
		const uint32_t f0 = ngot; CHECK(stream61(0, 0x82u) == 0, "start U 64");
		loop_units(20);
		struct res s = check_frames(f0, 64, 1);
		CHECK(s.frames >= 20 && s.units_bad == 0 && s.notone == 0, "U 64: frames %u bad %u", s.frames, s.units_bad);
		ev_n = 0; stream_other(); drain();
		CHECK(!fu.on && R_HCK == 0x12001101u && !aa_fu_armed && !strcmp(ev, "DKK"), "another mode while raised: off, then lowered (%s)", ev);
	}
	/* ---- the dead man while streaming: error stop 85, error frame, lowered after the DMA ---- */
	reset_sim(); cyc = 4242; mux = 0x00aabbccu;
	{
		CHECK(hclk(1, 300, 100, 0, 0, o) == 0, "raise 100 ms");
		const uint32_t f0 = ngot; CHECK(stream61(0, 0xbfu) == 0, "start");
		loop_units(2);
		ev_n = 0; ar_fu_tick(fu_last + 40000u * 101u);
		loop_units(1); drain();
		struct res s = check_frames(f0, 2016, 1);
		CHECK(!fu.on && s.flag4 == 1 && s.err == 85 && C[0].en == 0 && C[1].en == 0 && mux == 0x00aabbccu, "dead man: error frames %u code %u", s.flag4, s.err);
		CHECK(R_HCK == 0x12001101u && !aa_fu_armed && !strncmp(ev, "DKK", 3), "dead man: lowered after the DMA (%s)", ev);
		CHECK(hclk(0, 0, 0, 0, 0, o) == 0 && o[11] == 85 && o[12] == 0, "status: last stop 85");
		stream_other();
	}
	/* ---- op 3 while streaming: stop 84, then lowered ---- */
	reset_sim(); cyc = 31337;
	{
		CHECK(hclk(1, 300, 3000, 0, 0, o) == 0, "raise");
		const uint32_t f0 = ngot; CHECK(stream61(0, 0xbfu) == 0, "start");
		loop_units(2);
		ev_n = 0; CHECK(hclk(3, 0, 0, 0, 1, o) == 0, "op 3 while streaming");
		loop_units(1); drain();
		struct res s = check_frames(f0, 2016, 1);
		CHECK(!fu.on && s.flag4 == 1 && s.err == 84 && R_HCK == 0x12001101u && !strncmp(ev, "DKK", 3), "op 3: code %u, %s", s.err, ev);
		stream_other();
	}
	/* ---- a unit that never ends (the DMA stalls): error stop 74, the clock lowered ---- */
	reset_sim(); cyc = 1;
	{
		CHECK(hclk(1, 300, 3000, 0, 0, o) == 0, "raise");
		const uint32_t f0 = ngot; CHECK(stream61(0, 0xbfu) == 0, "start");
		stall_after = 3u * 2u * 2017u + 500u;
		loop_units(8); drain();
		struct res s = check_frames(f0, 2016, 1);
		CHECK(!fu.on && s.flag4 == 1 && s.err == 74 && s.units_bad == 0 && C[0].en == 0 && C[1].en == 0 && R_HCK == 0x12001101u && !aa_fu_armed, "stall: error frames %u code %u, clock %08x", s.flag4, s.err, R_HCK);
		/* the engine's restart: STREAM 0, raise, STREAM 61 */
		stream_other(); stall_after = ~0u;
		CHECK(hclk(1, 300, 3000, 0, 0, o) == 0, "raise after the error");
		const uint32_t f1 = ngot; CHECK(stream61(0, 0xbfu) == 0, "start again");
		loop_units(5);
		struct res s2 = check_frames(f1, 2016, 1);
		CHECK(s2.frames >= 5 && s2.units_bad == 0 && s2.flag4 == 0, "after the restart: frames %u", s2.frames);
		stream_other(); drain();
		CHECK(R_HCK == 0x12001101u && !fu.on, "end: stock, off");
	}
	/* ---- a DMA error (RawErr): error stop 73 ---- */
	reset_sim(); cyc = 2;
	{
		const uint32_t f0 = ngot; CHECK(stream61(0, 0xbfu) == 0, "start");
		loop_units(2); rawerr = 1; loop_units(3); drain(); rawerr = 0;
		struct res s = check_frames(f0, 2016, 1);
		CHECK(!fu.on && s.flag4 == 1 && s.err == 73, "RawErr: code %u", s.err);
		stream_other();
	}
	/* ---- the source policy (HCLK op 9): forced A, forced B, the radio's choice per unit (U4), the floor ---- */
	reset_sim(); cyc = 8080; simN = 20; hw_period = 40; hw_off1 = 20; simW = 0x30000000u; mux = 0x00112233u;
	{
		CHECK(hclk(9, 4, 0, 0, 0, o) == -22 && hclk(9, 1, 100, 0, 0, o) == -22 && hclk(9, 1, 1001, 0, 0, o) == -22 && hclk(9, 1, 0, 16385, 0, o) == -22, "op 9 refusals");
		CHECK(hclk(9, 2, 0, 0, 0, o) == 0 && o[8] == 2 && o[9] == (200u | 48u << 16), "op 9 forced A (reply %u %08x)", o[8], o[9]);
		uint32_t f0 = ngot; CHECK(stream61(0, 0xbfu) == 0, "start forced A");
		loop_units(6);
		struct res s = check_frames(f0, 2016, 1);
		CHECK(s.frames >= 6 && s.units_bad == 0 && s.notone == 0 && s.kinds[1] == s.frames && s.flag2 == 0, "forced A: frames %u bad %u kinds %u/%u/%u", s.frames, s.units_bad, s.kinds[0], s.kinds[1], s.kinds[2]);
		/* changed while streaming: from the next unit on */
		CHECK(hclk(9, 3, 0, 0, 1, o) == 0, "op 9 forced B while streaming");
		loop_units(2); f0 = ngot; loop_units(6);
		s = check_frames(f0, 2016, 1);
		CHECK(s.frames >= 6 && s.units_bad == 0 && s.notone == 0 && s.kinds[2] == s.frames && s.flag2 == 0, "forced B: frames %u bad %u notone %u broken %u kinds %u/%u/%u", s.frames, s.units_bad, s.notone, s.flag2, s.kinds[0], s.kinds[1], s.kinds[2]);
		/* the radio's choice: B 18 dB down -> A on both (probe of B); then A down -> B on both; then equal -> dual */
		shA = 0; shB = 3;
		CHECK(hclk(9, 1, 0, 0, 1, o) == 0, "op 9 policy 1");
		loop_units(2); f0 = ngot; loop_units(10);
		s = check_frames(f0, 2016, 1);
		CHECK(s.frames >= 10 && s.units_bad == 0 && s.notone == 0 && s.levbad == 0 && s.rulebad == 0 && s.flag2 == 0 && s.kinds[5] >= 8, "policy 1, B weak: frames %u kinds dual %u A+tail %u B+tail %u, levels bad %u, rule bad %u", s.frames, s.kinds[0], s.kinds[5], s.kinds[6], s.levbad, s.rulebad);
		shA = 3; shB = 0; loop_units(2); f0 = ngot; loop_units(10);
		s = check_frames(f0, 2016, 1);
		CHECK(s.units_bad == 0 && s.levbad == 0 && s.rulebad == 0 && s.flag2 == 0 && s.kinds[6] >= 7, "policy 1, A weak: kinds dual %u A+tail %u B+tail %u, levels bad %u, rule bad %u", s.kinds[0], s.kinds[5], s.kinds[6], s.levbad, s.rulebad);
		shA = 0; shB = 0; loop_units(2); f0 = ngot; loop_units(10);
		s = check_frames(f0, 2016, 1);
		CHECK(s.units_bad == 0 && s.levbad == 0 && s.rulebad == 0 && s.flag2 == 0 && s.kinds[0] >= 7, "policy 1, equal: kinds dual %u A+tail %u B+tail %u, rule bad %u", s.kinds[0], s.kinds[5], s.kinds[6], s.rulebad);
		/* both weak (under the floor): dual whatever the ratio */
		shA = 5; shB = 7; loop_units(2); f0 = ngot; loop_units(8);
		s = check_frames(f0, 2016, 1);
		CHECK(s.units_bad == 0 && s.rulebad == 0 && s.kinds[0] >= 6 && s.kinds[5] + s.kinds[6] <= 2, "policy 1, under the floor: kinds dual %u A+tail %u B+tail %u", s.kinds[0], s.kinds[5], s.kinds[6]);
		shA = shB = 0;
		CHECK(hclk(9, 0, 0, 0, 1, o) == 0, "op 9 back to dual");
		loop_units(6);
		stream_other(); drain();
		CHECK(!fu.on && C[0].en == 0 && C[1].en == 0 && mux == 0x00112233u, "policy runs: off");
	}
	CHECK(bad_writes == 0, "%u writes outside the allowed registers / words", bad_writes);
	{   /* FUSE_DUMP=FILE: every frame as an 'AADR' record (aaprec -o's format), for the bench's analysis tools */
		const char *d = getenv("FUSE_DUMP"); FILE *df = d ? fopen(d, "wb") : NULL;
		for (uint32_t i = 0; df && i < ngot; i++) { const uint32_t L = gotlen[i] - 19, hh[2] = {0x52444141u, L}; const uint64_t ns = (uint64_t)i * 200000u; fwrite(hh, 4, 2, df); fwrite(&ns, 8, 1, df); fwrite(got[i] + 18, 1, L, df); }
		if (df) fclose(df);
	}
	printf(fails ? "%d FAILURES\n" : "PASS (dmafuse: HCLK raise / renew / dead man / lower / refusals, STREAM mode 61 HW pairs on the 20 MS/s geometry, stops and error stops with the clock lowered after the DMA, per-unit sources: forced A / B, the radio's choice (U4) with the probe tail, the floor)\n", fails);
	return fails ? 1 : 0;
}
