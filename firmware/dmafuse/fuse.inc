
/* ---- AscentAnalog dmafuse (radio image analogascention-dmafuse.img): the two-antenna pair stream ----
 * Appended to src/rf_device.c by firmware/dmafuse/mkfuse.py; the image is the dmadiv image (STREAM mode 59 and
 * everything else of open8030-analog-dmadiv.patch, unchanged) plus this file. Built from the lab image mr2
 * (bandwidth lab2, fw/pairs.inc, fw/mrck.inc), measured on the VRX Pro on 2026-12-15/16; only its hardware-handshake
 * variant is here (no software pacing, no probes, no lab sources, no DLAB clock flags, no E9RS).
 *
 * 1. HCLK (request 0x0c5a004e, payload u32 magic 'MRCK' (0x4b43524d), op, a, b, c; the lab tools' request): the system
 *    bus clock hclk (0x0a104004) raised to 300 MHz for a bounded time, with a dead man. Reply 16 u32 (frame status =
 *    the op's result): [0] hclk register now, [1] CPU clock register now, [2] 0x0a104000, [3] MHz in force (300 or 0),
 *    [4] armed, [5] ms left before the dead man, [6] raises, [7] dead-man reverts, [8] / [9] op 1: word written / read
 *    back, [10] lowerings (all causes), [11] mode 61's last stop code, [12] mode 61 running, [13] its units, [14] its
 *    pairing breaks, [15] 'FUS1'.
 *      op 0 status.
 *      op 1 raise: a = 300 (nothing else), b = dead man in ms (100 .. 120000), c = 0. Refused -16 while any STREAM
 *           mode runs or already raised; -1 unless hclk = 0x12001101 and the CPU clock = 0x11001100 (what this image's
 *           boot leaves: hclk low half 200 MHz active, high half the ROM's 150; CPU 400 MHz). Writes 0x14001101 (the
 *           inactive high half: source 4 / 1 = 300 MHz), then 0x94001101 (bit 31: select it); a read-back other than
 *           0x94001101 lowers at once (-5).
 *      op 2 renew: the dead man gets b ms (100 .. 120000) from now; -1 if not raised.
 *      op 3 lower now: mode 61 is stopped first if it runs (stop code 84), then the clock is lowered.
 *    Lowering writes 0x14001101 (bit 31 cleared: back to the low half, 200 MHz), then 0x12001101 (the high half as
 *    the ROM left it); only if the register holds 0x94001101 or 0x14001101 (one of this file's own words): any other
 *    value is left alone (-5). These three constants are the only clock words this file ever writes.
 *    The clock is lowered: by the dead man (main's loop, the loop's own mtime read: the host must renew in time),
 *    when mode 61 stops for any reason (the host's STREAM 0 or another mode, an error stop, the dead man), by op 3,
 *    and by any STREAM request for a mode other than 61. The DMA channels are always off before the clock word is
 *    written. If the radio's CPU or bus hangs, only a power cycle helps (analogascention-ctl stop does one); the image
 *    is in RAM only.
 * 2. STREAM mode 61, the pair stream (both antennas, A and B read in turn by two DMA channels): STREAM 0x0c5a0045
 *    {61, tap 0, n}. n: [5:0] U / 32 (2 .. 63: 64 .. 2016 pairs a frame), [7] must be 1 (the hardware-handshake
 *    variant, the only one here), [6] and [31:28] must be 0; [27:8] are ignored (the lab image's software-pacing,
 *    stamp and lag-check options: the lab tools send them). Tap 0 only.
 *    Both channels run on the hardware handshake of the always-asserted UART TX requests 4 / 6 (mux word 0x01a00040
 *    low half 0x0604, saved at the start and put back at the stop): each reads as soon as the bus lets it, so the
 *    reads alternate channel 0, channel 1. Measured with the dual sources (mr2, bandwidth lab2 records n11 / n13): at
 *    hclk 300 the reads alternate on an exact 20-cycle grid, 9.85 M pairs/s, 39.4 MB/s over USB, 0 errors in 4
 *    minutes under load; at the stock hclk 7.57 M pairs/s (24 / 28-cycle steps). With the host's rate word 0x30000000
 *    (BB+0x20c, code 4: native 20.0 MS/s) every native sample is read exactly once, the two channels on alternate
 *    native samples.
 *    Per unit the sources (bandwidth report 12, receiver U4), the unit's kind: 0 dual: channel 0 chain A (BB+0xe78,
 *    16-bit items), channel 1 chain B (BB+0xe74, 32-bit items, I/Q in the high half), the measured stream; 1 single A:
 *    channel 1 reads e78 too (32-bit, I/Q in the low half, as mode 29's 32-bit ring); 2 single B: channel 0 reads e74
 *    too (32-bit); 3 / 4: 1 / 2 with a probe tail: channel 1 then reads 16 more items from the other antenna (e74 /
 *    e78) after its data, for that antenna's level. So one antenna is read at every native sample in a single unit.
 *    The policy (HCLK op 9, below; kept across streams, from the next unit on): 0 always dual (the default); 1 the
 *    radio decides per unit from the unit before: the levels of both antennas (mean I^2 + Q^2 of 16 reads, mode 59's
 *    measure: the last 16 reads of each channel, the tail for the antenna a single unit did not read); within hy
 *    (percent, default 200 = 3 dB) dual, else the stronger antenna on both channels with the probe tail (kind 3 / 4),
 *    never single on a level under the floor (default 48); dual while a level is unknown (the first unit); 2 single
 *    A; 3 single B (the host's choice; no tail).
 *    Per unit and channel the LLIs: a 1-item stamp (BB+0xe90: channel 0 its low half, channel 1 all of it), then
 *    the U data items (then channel 1's tail); the last LLI ends the channel. Every kind's LLIs are built and
 *    checked at the start (5 a slot); an arm only picks a kind's. The CPU arms every unit (both channels enabled by
 *    one ChEnReg write) when the one before has ended, so the DMA never writes a slot the CPU or the USB still holds:
 *    a unit the radio cannot take is a time gap (header 72 counts them), never an overwrite.
 *    Nothing here writes a BB register (the DMA and the CPU only READ BB+0xe74 / e78 / e90 and the CPU BB+0x20c once
 *    a unit), flash or OTP. DMA destinations: aa_buf only; LLIs: aa_buf only, checked before any enable.
 *    Error stops (the channels off, the mux back, the clock lowered, one header-only error frame: flags 4, the code
 *    in the cycles field @32): 73 a DMA error (RawErr), 74 a unit did not end in time, 81 a channel still enabled at
 *    an arm, 84 the clock lowered by op 3, 85 the dead man.
 *    HCLK op 9 (any time): a = policy 0 .. 3, b = hy (101 .. 1000; 0 = 200), c = floor (0 = 48, up to 16384); reply
 *    [8] the policy, [9] hy | floor << 16.
 * Frame "AAP1" (after the 18-byte frame header; 78 bytes, little endian; the lab image mr2's layout, so that its
 *   tools (prana.py, aaprec) and the fast decoder's pair branch read it unchanged; the bytes mr2 used for its
 *   software variant (56 .. 59, 76) carry the source choice here): 0 'AAP1', 4 seq, 8 k pairs, 12 unit index, 16 0
 *   (mr2: grid index), 20 mcycle at the unit's enable, 24 mode 61, 25 flags (1 PAIRING BROKEN, 2 error / stopped, 6
 *   the HW variant: always set; mr2's 0 / 3 / 4 / 5 / 7 never), 26 level 1, 27 format 16, 28 P x 256 (cycles a pair
 *   measured over the unit, the arm (and the tail) included), 32 cycles of the unit (error frame: the error code), 36
 *   BB+0x20c read before the unit, 40 u16 stamp of channel 0 (e90[15:0]), 42 u16 0, 44 u32 stamp of channel 1 (e90),
 *   48 u16 / 50 u16 items of channel 0 / 1 at the end check, 52 u32 pairing breaks (items) so far, 56 u16 / 58 u16
 *   the levels of A / B measured at this unit's end (policy 1; 0 = not measured), 60..64 0, 65 u8 misa bits (0 'P',
 *   1 'X'), 66 u16 pack cycles / 16, 68 u32 service cycles total, 72 u32 units the gate could not start (no free
 *   slot), 76 u8 the unit's sources: [1:0] 0 dual (channel 0 A, channel 1 B), 1 A on both, 2 B on both; [2] the probe
 *   tail; [5:4] the policy in force (error frame: the policy only), 77 u8 255.
 *   Payload: k words, channel 0's read [15:0] | channel 1's read [31:16] (bytes I Q I Q): dual A | B, then the 0xbb
 *   trailer byte. */
#ifndef FU_HOST
#define FU_DR(o) aa_dr(o)
#define FU_DW(o, v) aa_dw((o), (v))
#define FU_CYC() aa_dcyc()
#define FU_BB(o) (*(volatile const uint32_t *)(uintptr_t)(UINT32_C(0x0a110000) + (o)))
#define FU_MUXR() (*(volatile const uint32_t *)(uintptr_t)UINT32_C(0x01a00040))
#define FU_MUXW(v) (*(volatile uint32_t *)(uintptr_t)UINT32_C(0x01a00040) = (v))
#define FU_RD(a) (*(volatile const uint32_t *)(uintptr_t)(a))
#define FU_DC(p, l, op) ar_aa_dms_dc((p), (l), (op))
#define FU_MEM ((uint8_t *)aa_buf)
#define FU_MEMB (4u * AA_BUF_WORDS)
#define FU_BUS(off) ((uint32_t)(uintptr_t)aa_buf + (uint32_t)(off))
#define FU_TXROOM() ar_usb_tx_room()
#define FU_TXPOLL() ar_usb_tx_poll()
#define FU_ZCBUSY(p) ar_usb_zc_busy(p)
#define FU_SEND(p, l) do { ar_usb_zc_mark_cleaned(); (void)ar_usb_send_zc((p), (l)); } while (0)
#define FU_OPT __attribute__((noinline, optimize("O2")))
#define FU_CKOPT __attribute__((noinline))
extern unsigned ar_usb_tx_room(void);
extern void ar_usb_tx_poll(void);
extern int ar_usb_zc_busy(const uint8_t *data);
extern int ar_usb_send_zc(const uint8_t *data, size_t length);
extern void ar_usb_zc_mark_cleaned(void);
static inline __attribute__((always_inline)) uint32_t FU_MISA(void) { uint32_t m; __asm__ volatile("csrr %0, misa" : "=r"(m)); return m; }
#define FU_CKW(a, v) (*(volatile uint32_t *)(uintptr_t)(a) = (v))
#define FU_SPIN() do { for (volatile unsigned k_ = 0; k_ < 1000u; k_++) { } } while (0)
#define FU_MTIME() FU_RD(UINT32_C(0xe000bff8))
#endif
#define FU_HCK UINT32_C(0x0a104004)
#define FU_CCK UINT32_C(0x0a104014)
#define FU_CLK0 UINT32_C(0x0a104000)
#define FU_HCK_STOCK UINT32_C(0x12001101)
#define FU_HCK_HALF UINT32_C(0x14001101)
#define FU_HCK_300 UINT32_C(0x94001101)
#define FU_CCK_STOCK UINT32_C(0x11001100)
#define FU_CTL_A (UINT32_C(1) << 1 | UINT32_C(1) << 4 | UINT32_C(2) << 9 | UINT32_C(2) << 20 | UINT32_C(1) << 25 | UINT32_C(1) << 27 | UINT32_C(1) << 28)
#define FU_CTL_B (UINT32_C(2) << 1 | UINT32_C(2) << 4 | UINT32_C(2) << 9 | UINT32_C(2) << 20 | UINT32_C(1) << 25 | UINT32_C(1) << 27 | UINT32_C(1) << 28)
#define FU_E90 UINT32_C(0x0a110e90)
#define FU_TA UINT32_C(0x0a110e78)
#define FU_TB UINT32_C(0x0a110e74)
#define FU_HDR 78u
#define FU_SOFF 96u

/* the only two functions that store to the clock block (reviewed in the image's disassembly: firmware/dmafuse/
   clkscan.py); each writes two constant words, with a short wait after each as the ROM and Open8030 do */
FU_CKOPT void ar_fu_ck_up(void)
{
	FU_CKW(FU_HCK, FU_HCK_HALF); FU_SPIN();   /* the inactive high half: source 4 / 1 = 300 MHz */
	FU_CKW(FU_HCK, FU_HCK_300); FU_SPIN();    /* bit 31: select it */
}
FU_CKOPT void ar_fu_ck_down(void)
{
	FU_CKW(FU_HCK, FU_HCK_HALF); FU_SPIN();   /* bit 31 cleared: back to the low half (200 MHz) */
	FU_CKW(FU_HCK, FU_HCK_STOCK); FU_SPIN();  /* the high half as the ROM left it (150 MHz, inactive) */
}

#define FU_TAIL 16u                   /* the probe tail: reads of the antenna a single unit does not read */
#define FU_KINDS 5u                   /* unit kinds (sources): 0 dual, 1 A, 2 B, 3 A + probe of B, 4 B + probe of A */
#define FU_LLS 160u                   /* one kind's LLIs: channel 0 stamp, data; channel 1 stamp, data, tail */
#define FU_LPS (FU_KINDS * FU_LLS)    /* a slot's LLIs */
struct fu_lli { uint32_t sar, dar, llp, ctl, cth, pad[3]; };
struct fu_slot { uint32_t st, unit, t0, cyc, it0, it1, fl, P256, w20, kind, pol, la, lb; };   /* st: 0 free, 1 read, 2 queued, 3 DMA */
static struct {
	uint32_t on, err, errsent, U, n, S, SS, AOFF, TOFF, LOFF;
	uint32_t ur, us, seq, breaks, busy, full, misa, w20c, mux0, muxset, run, trun, est256, lasterr, nk, nkind[3];
} fu;
static struct fu_slot fu_sl[8];
/* the source policy (HCLK op 9; kept across streams): 0 both antennas alternating, 1 the radio decides per unit, 2 A on
   both channels, 3 B on both; hy: the level ratio (percent, of mean I^2 + Q^2) above which policy 1 reads only the
   stronger antenna; floor: never single on an antenna whose level is under it */
static struct { uint32_t policy, hy, floor; } fu_cfg = {0u, 200u, 48u};
/* the clock: raised (300) or not, the dead man's time left in mtime ticks (40 MHz) */
volatile uint32_t aa_fu_armed;
static uint32_t fu_mhz, fu_last, fu_raises, fu_reverts, fu_lowers;
static uint64_t fu_left;
int ar_fu_stop(uint32_t why, unsigned lower);

/* ---- 1. the bus clock ---- */
static int fu_ck_lower(void)
{
	const uint32_t v = FU_RD(FU_HCK);
	int r = 0;
	if (v == FU_HCK_300 || v == FU_HCK_HALF) { ar_fu_ck_down(); fu_lowers++; }
	else if (v != FU_HCK_STOCK) { r = -5; }                 /* (not a word of ours: left alone) */
	aa_fu_armed = 0; fu_mhz = 0;
	return r ? r : FU_RD(FU_HCK) == FU_HCK_STOCK ? 0 : -5;
}
/* the clock lowered, mode 61 stopped first if it runs (the DMA off before the clock changes) */
static int fu_ck_drop(uint32_t why)
{
	if (fu.on) { (void)ar_fu_stop(why, 0u); }
	return aa_fu_armed || FU_RD(FU_HCK) != FU_HCK_STOCK ? fu_ck_lower() : 0;
}
static int fu_ck_raise(uint32_t ms, uint32_t out[16])
{
	if (aa_fu_armed || fu_mhz) { return -16; }
	if (FU_RD(FU_HCK) != FU_HCK_STOCK || FU_RD(FU_CCK) != FU_CCK_STOCK) { return -1; }
	ar_fu_ck_up();
	const uint32_t rb = FU_RD(FU_HCK);
	out[8] = FU_HCK_300; out[9] = rb;
	if (rb != FU_HCK_300) { (void)fu_ck_lower(); return -5; }
	fu_mhz = 300u; fu_raises++;
	fu_left = (uint64_t)ms * 40000u; fu_last = FU_MTIME(); aa_fu_armed = 1;
	return 0;
}
/* main's loop, top, with the loop's own mtime read: the dead man */
void ar_fu_tick(uint32_t now)
{
	if (!aa_fu_armed) { return; }
	const uint32_t d = now - fu_last; fu_last = now;
	if ((uint64_t)d < fu_left) { fu_left -= d; return; }
	fu_reverts++;
	if (fu.on) { (void)ar_fu_stop(85u, 1u); } else { (void)fu_ck_lower(); }
}
/* any STREAM request for a mode other than 61 (main.c, before the stream changes): nothing runs at the raised clock
   but mode 61 */
void ar_fu_stream_other(void) { (void)fu_ck_drop(0u); }
/* request 0x0c5a004e; streaming: a STREAM mode is on (main.c's aa_stream_on) */
__attribute__((noinline)) int ar_fu_hclk(const uint32_t *w, uint32_t out[16], unsigned streaming)
{
	for (unsigned i = 0; i < 16; i++) { out[i] = 0; }
	int st = -22;
	if (w[0] == UINT32_C(0x4b43524d)) {
		const uint32_t op = w[1], a = w[2], b = w[3], c = w[4];
		if (op == 0u) { st = 0; }
		else if (op == 1u) { st = a != 300u || b < 100u || b > 120000u || c ? -22 : streaming ? -16 : fu_ck_raise(b, out); }
		else if (op == 2u) {
			if (!aa_fu_armed) { st = -1; }
			else if (b < 100u || b > 120000u) { st = -22; }
			else { fu_left = (uint64_t)b * 40000u; fu_last = FU_MTIME(); st = 0; }
		}
		else if (op == 3u) { st = fu_ck_drop(84u); }
		else if (op == 9u) {   /* the pair stream's source policy (any time; from the next unit on) */
			if (a > 3u || (b && (b < 101u || b > 1000u)) || c > 16384u) { st = -22; }
			else { fu_cfg.policy = a; fu_cfg.hy = b ? b : 200u; fu_cfg.floor = c ? c : 48u; fu.nk = 0u; st = 0; }
		}
	}
	out[0] = FU_RD(FU_HCK); out[1] = FU_RD(FU_CCK); out[2] = FU_RD(FU_CLK0); out[3] = fu_mhz; out[4] = aa_fu_armed;
	out[5] = aa_fu_armed ? (uint32_t)(fu_left / 40000u) : 0u; out[6] = fu_raises; out[7] = fu_reverts;
	if (w[0] == UINT32_C(0x4b43524d) && w[1] == 9u) { out[8] = fu_cfg.policy; out[9] = fu_cfg.hy | fu_cfg.floor << 16; }
	out[10] = fu_lowers; out[11] = fu.lasterr; out[12] = fu.on; out[13] = fu.ur; out[14] = fu.breaks; out[15] = UINT32_C(0x31535546);
	return st;
}

/* ---- 2. STREAM mode 61 ---- */
static inline __attribute__((always_inline)) uint32_t fu_sb(uint32_t j) { return j * fu.SS; }
static inline __attribute__((always_inline)) uint32_t fu_ao(uint32_t j) { return j * fu.SS + fu.AOFF; }
static inline __attribute__((always_inline)) uint32_t fu_lo(uint32_t j, uint32_t k) { return fu.LOFF + j * FU_LPS + k * FU_LLS; }
static inline __attribute__((always_inline)) uint32_t fu_items(uint32_t dar, uint32_t s, uint32_t w, uint32_t U) { return dar < s ? 0u : dar >= s + w * U ? U : (dar - s) / w; }
static inline __attribute__((always_inline)) void fu_wait(uint32_t n) { const uint32_t t = FU_CYC(); while (FU_CYC() - t < n) { } }
/* a kind's sources: channel 0's data, channel 1's data, channel 1's tail (0: none); channel 0 reads chain B (e74)
   with 32-bit items (its I/Q in the high half), chain A (e78) with 16-bit items; channel 1 always 32-bit (A: the low
   half of e78's word, as mode 29's 32-bit ring reads it) */
static uint32_t fu_s0(uint32_t k) { return k == 2u || k == 4u ? FU_TB : FU_TA; }
static uint32_t fu_s1(uint32_t k) { return k == 0u || k == 2u || k == 4u ? FU_TB : FU_TA; }
static uint32_t fu_st(uint32_t k) { return k == 3u ? FU_TB : k == 4u ? FU_TA : 0u; }
static uint32_t fu_w0(uint32_t k) { return fu_s0(k) == FU_TB ? 4u : 2u; }

static void fu_lli_build(void)
{
	for (uint32_t j = 0; j < fu.S; j++) {
		for (uint32_t k = 0; k < FU_KINDS; k++) {
			const uint32_t lo = fu_lo(j, k), a = fu_ao(j), b = fu_sb(j) + FU_SOFF, t = fu_sb(j) + fu.TOFF;
			struct fu_lli *const l = (struct fu_lli *)(void *)(FU_MEM + lo);
			l[0].sar = FU_E90; l[0].dar = FU_BUS(a + 4u); l[0].llp = FU_BUS(lo + 32u); l[0].ctl = FU_CTL_A; l[0].cth = 1u;
			l[1].sar = fu_s0(k); l[1].dar = FU_BUS(a + 8u); l[1].llp = 0u; l[1].ctl = fu_w0(k) == 4u ? FU_CTL_B : FU_CTL_A; l[1].cth = fu.U;
			l[2].sar = FU_E90; l[2].dar = FU_BUS(a); l[2].llp = FU_BUS(lo + 96u); l[2].ctl = FU_CTL_B; l[2].cth = 1u;
			l[3].sar = fu_s1(k); l[3].dar = FU_BUS(b); l[3].llp = fu_st(k) ? FU_BUS(lo + 128u) : 0u; l[3].ctl = FU_CTL_B; l[3].cth = fu.U;
			l[4].sar = fu_st(k) ? fu_st(k) : FU_E90; l[4].dar = FU_BUS(t); l[4].llp = 0u; l[4].ctl = FU_CTL_B; l[4].cth = FU_TAIL;   /* (kinds 0 - 2: not linked) */
			for (uint32_t q = 0; q < 5u; q++) { l[q].pad[0] = l[q].pad[1] = l[q].pad[2] = 0u; }
		}
	}
}
/* the hard checks on the LLIs as the DMA will read them: sources only the taps / e90, destinations only the slot's
   own areas inside aa_buf, links only inside the same slot and kind, every block inside its area */
static int fu_lli_ok(void)
{
	if (fu.LOFF + FU_LPS * fu.S > FU_MEMB || fu.S < 3u || fu.S > 8u || fu.U < 64u || fu.U > 2016u) { return 0; }
	FU_DC(FU_MEM + fu.LOFF, FU_LPS * fu.S, 0);
	for (uint32_t j = 0; j < fu.S; j++) {
		const uint32_t a = fu_ao(j), b = fu_sb(j) + FU_SOFF, t = fu_sb(j) + fu.TOFF;
		if (b + 4u * fu.U + 32u > a || a + 8u + 4u * fu.U > t || t + 4u * FU_TAIL > fu_sb(j) + fu.SS || fu_sb(j) + fu.SS > fu.LOFF) { return 0; }
		for (uint32_t k = 0; k < FU_KINDS; k++) {
			const uint32_t lo = fu_lo(j, k), w0 = fu_w0(k);
			const struct fu_lli *const l = (const struct fu_lli *)(const void *)(FU_MEM + lo);
			if (l[0].sar != FU_E90 || l[0].dar != FU_BUS(a + 4u) || l[0].llp != FU_BUS(lo + 32u) || l[0].ctl != FU_CTL_A || (l[0].cth & 0xfffu) != 1u ||
			    (l[1].sar != FU_TA && l[1].sar != FU_TB) || l[1].sar != fu_s0(k) || l[1].dar != FU_BUS(a + 8u) || l[1].llp ||
			    l[1].ctl != (w0 == 4u ? FU_CTL_B : FU_CTL_A) || (l[1].cth & 0xfffu) != fu.U ||
			    l[2].sar != FU_E90 || l[2].dar != FU_BUS(a) || l[2].llp != FU_BUS(lo + 96u) || l[2].ctl != FU_CTL_B || (l[2].cth & 0xfffu) != 1u ||
			    (l[3].sar != FU_TA && l[3].sar != FU_TB) || l[3].sar != fu_s1(k) || l[3].dar != FU_BUS(b) || l[3].llp != (fu_st(k) ? FU_BUS(lo + 128u) : 0u) ||
			    l[3].ctl != FU_CTL_B || (l[3].cth & 0xfffu) != fu.U ||
			    (fu_st(k) && (l[4].sar != fu_st(k) || l[4].dar != FU_BUS(t) || l[4].llp || l[4].ctl != FU_CTL_B || (l[4].cth & 0xfffu) != FU_TAIL))) { return 0; }
		}
	}
	return 1;
}
/* program both channels for slot j, kind k (SAR / DAR / LLP / CTL from the first LLI) and enable them at once */
static int fu_arm(uint32_t j, uint32_t k)
{
	const uint32_t l0 = fu_lo(j, k), l1 = l0 + 64u;
	const struct fu_lli *const a = (const struct fu_lli *)(const void *)(FU_MEM + l0), *const b = (const struct fu_lli *)(const void *)(FU_MEM + l1);
	if (FU_DR(0x3a0) & 3u) { return -16; }
	FU_DW(0x00, a->sar); FU_DW(0x08, a->dar); FU_DW(0x10, FU_BUS(l0)); FU_DW(0x18, a->ctl); FU_DW(0x1c, a->cth);
	FU_DW(0x58, b->sar); FU_DW(0x60, b->dar); FU_DW(0x68, FU_BUS(l1)); FU_DW(0x70, b->ctl); FU_DW(0x74, b->cth);
	FU_DW(0x3a0, 0x0303u);
	return 0;
}
/* mean I^2 + Q^2 of 16 reads (mode 59's level measure, zs_pow): 16-bit items, or the low / high half of 32-bit ones */
static uint32_t fu_lev(const uint8_t *p, uint32_t w, uint32_t hi)
{
	uint32_t s = 0;
	FU_DC(p, 16u * w, 0);
	for (uint32_t i = 0; i < 16u; i++) {
		const uint8_t *const x = p + w * i + (hi ? 2u : 0u);
		const int32_t vi = (int8_t)x[0], vq = (int8_t)x[1];
		s += (uint32_t)(vi * vi + vq * vq);
	}
	return s / 16u;
}
/* the unit's end: no DMA error, DAR at the end of both data areas (and of the tail); with policy 1 the levels of
   both antennas (the last 16 reads of each channel, the tail for the antenna a single unit did not read) and the
   next unit's kind: within hy both alternating, else the stronger one on both channels (with the probe tail) */
static void fu_end(uint32_t j, struct fu_slot *sl)
{
	const uint32_t U = fu.U, k = sl->kind, w0 = fu_w0(k), a0 = FU_BUS(fu_ao(j) + 8u), b0 = FU_BUS(fu_sb(j) + FU_SOFF), t0 = FU_BUS(fu_sb(j) + fu.TOFF);
	if (FU_DR(0x2e0) & 3u) { (void)ar_fu_stop(73u, 1u); return; }
	const uint32_t d1 = FU_DR(0x60), i0 = fu_items(FU_DR(0x08), a0, w0, U), i1 = fu_st(k) && d1 >= t0 ? U : fu_items(d1, b0, 4u, U);
	sl->it0 = i0; sl->it1 = i1; sl->fl = 0x40u; sl->la = 0; sl->lb = 0;
	const uint32_t bad = (U - i0) + (U - i1) + (fu_st(k) && d1 != t0 + 4u * FU_TAIL ? 1u : 0u);   /* (the tail short: 1) */
	if (bad) { sl->fl |= 2u; fu.breaks += bad; }
	if (sl->pol == 1u && !bad) {
		const uint8_t *const A = FU_MEM + fu_ao(j) + 8u + w0 * (U - 16u), *const B = FU_MEM + fu_sb(j) + FU_SOFF + 4u * (U - 16u), *const T = FU_MEM + fu_sb(j) + fu.TOFF;
		uint32_t la = 0, lb = 0;
		if (k == 0u) { la = fu_lev(A, 2u, 0u); lb = fu_lev(B, 4u, 1u); }
		else if (k == 1u || k == 3u) { la = fu_lev(A, 2u, 0u); lb = k == 3u ? fu_lev(T, 4u, 1u) : 0u; }
		else { lb = fu_lev(B, 4u, 1u); la = k == 4u ? fu_lev(T, 4u, 0u) : 0u; }
		sl->la = la; sl->lb = lb;
		const uint32_t hi = la > lb ? la : lb, lw = la > lb ? lb : la;
		fu.nk = la && lb && hi * 100u > lw * fu_cfg.hy && hi >= fu_cfg.floor ? (la > lb ? 3u : 4u) : 0u;
	}
	sl->unit = fu.ur++; sl->st = 1u;
}
static void fu_free(void)
{
	for (uint32_t j = 0; j < fu.S; j++) {
		if (fu_sl[j].st == 2u && !FU_ZCBUSY(FU_MEM + fu_sb(j))) { fu_sl[j].st = 0; }
	}
}
/* main's loop, top: the unit in flight is left to the DMA while main's loop runs (USB, packing) until near its end
   (mcycle only); then ChEnReg is polled at a low rate; the next unit is armed as soon as a slot is free, with the
   sources the policy gives (policy 1: the kind fu_end chose from the unit before) */
FU_OPT void ar_fu_gate(void)
{
	if (!fu.on) { return; }
	if (fu.run) {
		const uint32_t j = fu.run - 1u, est = (fu.U * fu.est256) >> 8, te = fu.trun + est, tl = fu.trun + 4u * est + 200000u;
		struct fu_slot *const sl = &fu_sl[j];
		if ((int32_t)(FU_CYC() - (te - 1500u)) < 0) { return; }
		uint32_t en = 3u, first = 1u, caught = 0u;
		for (;;) {
			en = FU_DR(0x3a0) & 3u;
			if (first) { caught = en != 0u; first = 0u; }
			if (!en || (int32_t)(FU_CYC() - tl) > 0) { break; }
			fu_wait(300u);
		}
		const uint32_t tend = FU_CYC();
		fu.run = 0;
		if (en) { (void)ar_fu_stop(74u, 1u); return; }
		sl->cyc = tend - fu.trun;
		sl->P256 = sl->cyc / fu.U * 256u + ((sl->cyc % fu.U) << 8) / fu.U;
		if (caught) { fu.est256 = (7u * fu.est256 + sl->P256) >> 3; }
		fu_end(j, sl);
		if (!fu.on) { return; }
	}
	fu_free();
	const uint32_t j = fu.ur % fu.S;
	struct fu_slot *const sl = &fu_sl[j];
	if (sl->st) { fu.full++; return; }
	const uint32_t pol = fu_cfg.policy, k = pol == 0u ? 0u : pol == 2u ? 1u : pol == 3u ? 2u : fu.nk;
	if (fu_arm(j, k)) { (void)ar_fu_stop(81u, 1u); return; }
	fu.trun = FU_CYC();
	sl->st = 3u; sl->t0 = fu.trun; sl->w20 = FU_BB(0x20c); sl->kind = k; sl->pol = pol;
	fu.nkind[k == 0u ? 0u : k == 1u || k == 3u ? 1u : 2u]++;
	fu.run = j + 1u;
}

/* in place into channel 1's area: word i = channel 0's read i [15:0] | channel 1's read i [31:16] (bytes I Q I Q);
   kind 0: A (16-bit) | B (e74's high half); 1 / 3: A (16-bit) | A (e78's low half, moved up); 2 / 4: B (e74's high
   half, moved down) | B (high half). np is even (U is a multiple of 32); two pairs a pass. */
FU_OPT static void fu_pack(uint32_t *b, const uint32_t *a32, uint32_t np, uint32_t k)
{
	uint32_t *const e = b + np;
	if (k == 0u) {
		while (b < e) { const uint32_t a = *a32++; b[0] = (a & 0xffffu) | (b[0] & UINT32_C(0xffff0000)); b[1] = (a >> 16) | (b[1] & UINT32_C(0xffff0000)); b += 2; }
	} else if (k == 1u || k == 3u) {
		while (b < e) { const uint32_t a = *a32++; b[0] = (a & 0xffffu) | b[0] << 16; b[1] = (a >> 16) | b[1] << 16; b += 2; }
	} else {
		while (b < e) { b[0] = (a32[0] >> 16) | (b[0] & UINT32_C(0xffff0000)); b[1] = (a32[1] >> 16) | (b[1] & UINT32_C(0xffff0000)); a32 += 2; b += 2; }
	}
}
static void fu_put(uint8_t *h, uint32_t o, uint32_t v, uint32_t n) { for (uint32_t i = 0; i < n; i++) { h[o + i] = (uint8_t)(v >> (8u * i)); } }
/* header, frame header, trailer, write-back, queue. len = payload bytes (0: an error frame, code in the cycles field) */
FU_OPT static void fu_send(uint8_t *f, const struct fu_slot *sl, uint32_t k, uint32_t len, uint32_t sa, uint32_t sbw, uint32_t fl, uint32_t pk)
{
	uint8_t *const h = f + 18;
	const uint32_t seq = fu.seq++, L = FU_HDR + len;
	for (uint32_t q = 0; q < FU_HDR; q++) { h[q] = 0; }
	fu_put(h, 0, UINT32_C(0x31504141), 4); fu_put(h, 4, seq, 4); fu_put(h, 8, k, 4);
	fu_put(h, 12, sl ? sl->unit : fu.ur, 4); fu_put(h, 20, sl ? sl->t0 : FU_CYC(), 4);
	h[24] = 61u; h[25] = (uint8_t)fl; h[26] = 1u; h[27] = 16u;
	fu_put(h, 28, sl ? sl->P256 : 0u, 4); fu_put(h, 32, sl ? sl->cyc : fu.err, 4); fu_put(h, 36, sl ? sl->w20 : fu.w20c, 4);
	fu_put(h, 40, sa, 2); fu_put(h, 44, sbw, 4);
	fu_put(h, 48, sl ? sl->it0 : 0u, 2); fu_put(h, 50, sl ? sl->it1 : 0u, 2); fu_put(h, 52, fu.breaks, 4);
	if (sl) { fu_put(h, 56, sl->la > 0xffffu ? 0xffffu : sl->la, 2); fu_put(h, 58, sl->lb > 0xffffu ? 0xffffu : sl->lb, 2); }
	h[65] = (uint8_t)(((fu.misa >> 15) & 1u) | ((fu.misa >> 22) & 2u));
	fu_put(h, 66, pk >> 4 > 0xffffu ? 0xffffu : pk >> 4, 2); fu_put(h, 68, fu.busy, 4); fu_put(h, 72, fu.full, 4);
	h[76] = sl ? (uint8_t)((sl->kind == 0u ? 0u : sl->kind == 1u || sl->kind == 3u ? 1u : 2u) | (sl->kind >= 3u ? 4u : 0u) | sl->pol << 4) : (uint8_t)(fu_cfg.policy << 4);
	h[77] = 255u;
	f[0] = 0xaa; f[1] = (uint8_t)L; f[2] = (uint8_t)(L >> 8); f[3] = (uint8_t)(L >> 16); f[4] = (uint8_t)(L >> 24);
	const uint32_t fw[3] = {UINT32_C(0x0402075a), seq, UINT32_C(0x12345678)};
	uint8_t x = 0xff;
	for (unsigned q = 0; q < 17; q++) { if (q >= 5) { f[q] = (uint8_t)(fw[(q - 5) >> 2] >> (24 - 8 * ((q - 5) & 3))); } x ^= f[q]; }
	f[17] = x;
	f[18 + L] = 0xbb;
	FU_DC(f, 18u + L + 1u, 1);
	FU_SEND(f, 18u + L + 1u);
}
/* one unit's frame: invalidate (the DMA wrote it), stamps, pack in place, header, queue */
FU_OPT static void fu_frame(uint32_t j, struct fu_slot *sl)
{
	uint8_t *const f = FU_MEM + fu_sb(j), *const A = FU_MEM + fu_ao(j);
	uint32_t *const B = (uint32_t *)(void *)(f + FU_SOFF);
	const uint32_t *const a32 = (const uint32_t *)(const void *)(A + 8);
	const uint32_t U = fu.U, t0 = FU_CYC();
	FU_DC(A, 8u + fu_w0(sl->kind) * U, 0); FU_DC(B, 4u * U, 0);
	const uint32_t sbw = *(const uint32_t *)(const void *)A, sa = *(const uint16_t *)(const void *)(A + 4);
	fu_pack(B, a32, U, sl->kind);
	fu_send(f, sl, U, 4u * U, sa, sbw, sl->fl, FU_CYC() - t0);
}
FU_OPT int ar_fu_service(void)
{
	const uint32_t t_in = FU_CYC();
	fu_free();
	if (!fu.on) {   /* an error stop: one header-only frame (flags 4, the code in its cycles field) */
		if (fu.err && !fu.errsent && fu.S && FU_TXROOM() >= 2u && !FU_ZCBUSY(FU_MEM)) {
			FU_DC(FU_MEM, 128u, 2);
			fu_send(FU_MEM, (const struct fu_slot *)0, 0u, 0u, 0xffffu, ~UINT32_C(0), 0x44u, 0u);
			fu.errsent = 1u;
		}
		return 0;
	}
	for (uint32_t rep = 0; rep < fu.S; rep++) {
		const uint32_t j = fu.us % fu.S;
		struct fu_slot *const sl = &fu_sl[j];
		if (sl->st != 1u) { break; }
		FU_TXPOLL();
		if (FU_TXROOM() < 2u || FU_ZCBUSY(FU_MEM + fu_sb(j))) { break; }
		fu_frame(j, sl);
		sl->st = 2u; fu.us++;
	}
	FU_TXPOLL();
	fu.busy += FU_CYC() - t_in;
	return 0;
}
/* the channels off, the mux and the controller as found; why != 0: an error stop (its frame follows); lower: the
   clock lowered too (every stop but mode 61's own restart and fu_ck_drop, which lowers it itself), after the
   channels are off */
FU_OPT int ar_fu_stop(uint32_t why, unsigned lower)
{
	int r = 0;
	FU_DW(0x3a0, 0x0300u);                                   /* ChEnReg: channels 0 and 1 off */
	for (unsigned w = 0; w < 100000u && (FU_DR(0x3a0) & 3u); w++) { }
	if (FU_DR(0x3a0) & 3u) { r = -5; }
	if (fu.muxset) { FU_MUXW(fu.mux0); fu.muxset = 0; }     /* the handshake mux as found */
	for (uint32_t o = 0x338; o <= 0x358; o += 8) { FU_DW(o, 0xffu); }
	if (!(FU_DR(0x3a0) & 0xffu)) { FU_DW(0x398, 0u); }      /* DmaCfgReg: the controller off, as found */
	if (why) { fu.err = why; fu.errsent = 0; fu.lasterr = why; }
	fu.on = 0; fu.run = 0;
	if (lower) { (void)fu_ck_lower(); }                      /* (also after a channel that would not stop: stock is the goal) */
	return r;
}
FU_OPT int ar_fu_start(uint32_t tap, uint32_t n)
{
	if (fu.on) { (void)ar_fu_stop(0u, 0u); }
	if (FU_DR(0x3a0) & 0xffu) { return -16; }
	const uint32_t U = (n & 63u) * 32u;
	if (U < 64u || tap || !((n >> 7) & 1u) || ((n >> 6) & 1u) || (n >> 28)) { return -22; }
	{   /* zero-copy frames of the stream before still in the USB queue: let them go first (at most 100 ms) */
		const uint32_t t0 = FU_CYC();
		while (FU_TXROOM() < 4u && FU_CYC() - t0 < 40000000u) { FU_TXPOLL(); }
	}
	const uint32_t lasterr = fu.lasterr;
	{ uint32_t *w = (uint32_t *)(void *)&fu; for (uint32_t i = 0; i < sizeof fu / 4u; i++) { w[i] = 0; } }
	for (uint32_t j = 0; j < 8u; j++) { fu_sl[j].st = 0; }
	fu.lasterr = lasterr; fu.n = n; fu.U = U;
	fu.AOFF = (FU_SOFF + 4u * U + 32u + 31u) & ~31u; fu.TOFF = (fu.AOFF + 8u + 4u * U + 31u) & ~31u; fu.SS = fu.TOFF + 4u * FU_TAIL;
	fu.S = FU_MEMB / (fu.SS + FU_LPS); if (fu.S > 8u) { fu.S = 8u; }
	fu.LOFF = fu.S * fu.SS;
	if (fu.S < 3u) { return -22; }
	FU_DC(FU_MEM, FU_MEMB, 2);                               /* no dirty line may land on the DMA's data */
	fu_lli_build();
	FU_DC(FU_MEM + fu.LOFF, FU_LPS * fu.S, 2);
	if (!fu_lli_ok()) { return -91; }
	fu.w20c = FU_BB(0x20c); fu.misa = FU_MISA();
	FU_DW(0x398, 1u);                                        /* DmaCfgReg: controller on */
	FU_DW(0x3a0, 0x0300u);
	for (uint32_t o = 0x310; o <= 0x330; o += 8) { FU_DW(o, 0xff00u); FU_DW(o + 0x28u, 0xffu); }   /* Mask*: all; Clear*: all */
	FU_DW(0x40, UINT32_C(1) << 10); FU_DW(0x44, 4u | 8u << 7);   /* channel 0: hardware handshake, request 4 */
	FU_DW(0x98, UINT32_C(1) << 10); FU_DW(0x9c, 4u | 9u << 7 | 1u << 11);   /* channel 1: request 6 */
	fu.mux0 = FU_MUXR(); fu.muxset = 1u; FU_MUXW((fu.mux0 & ~UINT32_C(0xffff)) | UINT32_C(0x0604));   /* UART TX requests 4 / 6 */
	fu.est256 = UINT32_C(40) << 8;
	fu.on = 1u;
	return 0;
}
/* from ar_aa_dms (rf_device.c): op 0 stop, 1 start (a = mode), 2 service; *hd = 1 when this mode took it */
int ar_fu_dms(uint32_t op, uint32_t a, uint32_t b, uint32_t c, int *hd)
{
	if (op == 0u) {
		if (fu.on || (fu.err && !fu.errsent)) { *hd = 1; const int r = fu.on ? ar_fu_stop(0u, 1u) : (fu_ck_lower(), 0); fu.err = 0; fu.errsent = 1u; return r; }
		return 0;
	}
	if (op == 1u && a == 61u) { *hd = 1; return ar_fu_start(b, c); }
	if (op == 1u && fu.on) { (void)ar_fu_stop(0u, 1u); return 0; }
	if (op == 2u && (fu.on || (fu.err && !fu.errsent))) { *hd = 1; return ar_fu_service(); }
	return 0;
}
