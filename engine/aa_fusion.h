// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* The two-antenna pair stream (radio image analogascention-dmafuse.img, firmware/dmafuse/fuse.inc): STREAM mode 61
 * with the bus clock at 300 MHz; the receiver's own rate word (22.4 MS/s) and FIR taps by default (box 2026-12-16: the
 * 20.0 MS/s rate word 0x30000000 made the reads drop native samples; AA_FUSION_RATE=1 / AA_FUSION_TAPS=1 set it and
 * the taps w20a, for trials). A test setting (AA_FUSION_STREAM=1 with the DMA sample path), off by default; the
 * default path does not touch any of this.
 *
 * Two parts, both without the engine's state, so that engine/tests/fusion_test.c runs them against a simulated radio:
 * - the radio's side of a run: aa_fusion_radio_start / _renew / _policy / _stop, through a request function the
 *   engine gives (its arlink_request under its request lock). start: STREAM 0, the radio's own rate word and taps
 *   read (once a run), the bus clock raised (HCLK op 1, the dead man armed), the source policy (op 9), the options (op 10), the taps and
 *   the rate word written and read back, STREAM 61. Any refusal: everything undone. stop: STREAM 0 (the radio
 *   lowers the clock as mode 61 stops), HCLK op 3, the rate word and the taps the radio had. renew: HCLK op 2.
 * - the frames: aa_fusion_parse checks one 'AAP1' frame as the radio sends it; aa_fusion_frame (the engine's reader)
 *   parses, counts and hands every frame to the hook, the meeting point with the pair decoder (the fast decoder's
 *   pair branch, fusion-pairs: aaf_frame takes 'AAP1' frames as they are). No hook: counted only. */
#ifndef AA_FUSION_H
#define AA_FUSION_H
#include <stddef.h>
#include <stdint.h>

#define AA_FUSION_MODE 61
#define AA_FUSION_N 0xbfu                 /* STREAM n: U = 2016 pairs a frame, the hardware-handshake variant */
#define AA_FUSION_RATE 0x30000000u        /* BB+0x20c at code 4: native 20.0 MS/s, every 20-cycle read its own sample */
#define AA_FUSION_RATE_STOCK 0x276db6dcu  /* code 4's own (22.4 MS/s) */
#define AA_FUSION_NTAPS 33                /* FIR taps: BB+0x210 .. 0x290 */
#define AA_FUSION_REQ_STREAM 0x0c5a0045u
#define AA_FUSION_REQ_PEEK 0x0c5a0040u
#define AA_FUSION_REQ_POKE 0x0c5a004au
#define AA_FUSION_REQ_HCLK 0x0c5a004eu

/* ---- the frames ---- */
typedef struct {
    uint32_t seq, k, unit, t0, p256, cyc, rate_word, breaks, busy, full;   /* breaks: header 52, the quiet word in images with quiet units (fuse.inc; 0 otherwise) */
    uint32_t e90_a, e90_b;                /* each channel's start stamp: e90 at its read just before its first data read */
    uint32_t e90_a_end, e90_b_end;        /* each channel's end stamp: e90 at its read just after its last (channel 1: after the probe tail) */
    uint16_t items0, items1, level_a, level_b, pack16;
    uint8_t flags, sources, misa;
    uint8_t chain;                        /* [0] chained in (no CPU arm before it), [1] chained out, [2] counter source, [3] the end stamps after the probe tails, [5:4] n1 - 1, [7:6] n0 - 1 */
    /* the order of the two channels in this unit, estimated from the end stamps: channel 1's read i follows channel
       0's read i + order (0: B 20 cycles after A in every pair; 1: B after the next A; < 0: B ahead). Rule (bench
       2026-12-16, counter source against the stamps): order = floor(dE / 10), dE = end stamp B - end stamp A in e90
       ticks (4 cycles). order_conf: 2 = sure (a CPU-armed unit, dE mod 10 in 1 .. 8; measured right in 98.0 % of
       such units), 1 = likely (a chained unit with |order| <= 8, or dE mod 10 in 9 / 0; measured ~90 %), 0 = no
       estimate (error frame, an image without end stamps, the end stamps after probe tails (not measured), or a
       chained |order| > 8, where the order also changes inside the unit). */
    int order; uint8_t order_conf;
    int error;                            /* an error frame (flags 4): its code (in cycles) */
    int kind;                             /* sources [1:0]: 0 A | B, 1 A on both channels, 2 B on both, 3 the counter source (a test) */
    int tail, policy, near;               /* sources [2], [6:4] (0 dual, 1 the radio's choice, 2 A, 3 B, 4 sel), [3] the kind chosen from the unit just before */
    const uint8_t *pairs;                 /* k words: channel 0's read [15:0] | channel 1's read [31:16] */
} aa_fusion_frame_t;
/* the hook: every frame that parsed (data and error frames; f says which), on the engine's reader thread: return
   quickly (copy or queue; the frame's memory is the reader's and is reused for the next one) */
typedef void (*aa_fusion_hook_fn)(void *user, const uint8_t *p, size_t len, const aa_fusion_frame_t *f, int64_t t_rd);
typedef struct {
    uint64_t frames, pairs, bad, errors, seq_gaps, restarts, unit_gaps, broken, hooked, kind[4], tails, chained, order_conf[3];
    uint64_t switches, near;              /* units whose antenna differs from the unit before (single A <-> single B), units chosen from the unit just before */
    uint32_t last_error, p256, rate_word, level_a, level_b; int policy;
} aa_fusion_stats_t;

/* ---- the radio's side of a run ---- */
/* the request function: as arlink_request (status: 0, the radio's negative status, or a link error) */
typedef int (*aa_fusion_req_fn)(void *u, uint32_t reqid, const void *in, uint32_t inlen, void *out, uint32_t outcap, uint32_t *got);
typedef struct {
    aa_fusion_req_fn req; void *u;
    /* options (aa_fusion_ctl_init: from AA_FUSION_* in the environment) */
    int hclk, rate, taps;                 /* 1 = raise the clock / write the rate word / the taps (default all 1) */
    uint32_t dead_ms;                     /* the dead man (default 3000; renewed every second) */
    int policy; uint32_t hy, floor;       /* HCLK op 9 (AA_FUSION_POLICY dual / auto / a / b / sel = 0 .. 4, default dual; hy 0 / floor 0: the radio's defaults) */
    uint32_t sel_hys, sel_dwell, avg;     /* op 9 for sel: AA_FUSION_SEL_HYS (0.1 dB, 0 = the radio's 15), AA_FUSION_SEL_DWELL (units); AA_FUSION_AVG (the radio's running mean of d: 0 .. 3, sent as 1 .. 4; unset: 0 = the radio's 1) */
    int opt; uint32_t n0, n1, mloop;      /* HCLK op 10, always sent before STREAM 61 (the radio keeps it): AA_FUSION_OPT (fuse.inc's op 10 a, default 0: chained units, the taps; with AA_FUSION_POLICY auto / sel and no AA_FUSION_OPT: 1, quiet units, so the next unit's kind comes from the unit just before), _N0, _N1 (stamp reads, 0 = the radio's 1), _LOOP (quiet units: main's loop once in that many units, 1 .. 16; 0 = the radio's default: 4 from the image after f3fa98c0, every unit before) */
    /* state */
    int have_old, raised, rate_set, taps_set, streaming;
    uint32_t rate_old, taps_old[AA_FUSION_NTAPS];
    uint32_t hclk_reply[16]; int last_status; const char *last_step;
} aa_fusion_ctl_t;

/* Built in with AA_FUSION defined (the application's Makefile does); without it (the engine's other tests) the
   functions below do nothing and the engine never starts the pair stream. */
#ifdef AA_FUSION
#define AA_FUSION_BUILT 1
extern const uint32_t aa_fusion_w20a[AA_FUSION_NTAPS];   /* bandwidth/fir/req/w20a.req: +-9.5 MHz at 20 MS/s */
extern const uint32_t aa_fusion_taps_stock[AA_FUSION_NTAPS];   /* the radio's default taps (read back on the box) */
/* p: the frame from 'AAP1' on (the sample socket's record after its arlink_sock_rec). 0 = a data frame, 1 = an error
   frame, < 0 = not a mode-61 frame or not whole (-1 too short / magic, -2 mode / format, -3 length against k, or
   sources code 3 without the counter-source bit) */
int  aa_fusion_parse(const uint8_t *p, size_t len, aa_fusion_frame_t *f);
void aa_fusion_set_hook(aa_fusion_hook_fn fn, void *user);   /* NULL: frames counted only */
void aa_fusion_frame(const uint8_t *p, size_t len, int64_t t_rd);   /* the reader's: parse, count, hook */
/* each antenna's level from one frame, as the engine's per-antenna sums of modes 53 - 59 have it: |I| + |Q| of every
   16th pair from the 8th (dual units: the low half antenna A, the high half B; units of one antenna: both halves that
   antenna), the count, those at a rail (|I| or |Q| >= 126), added to s / n / k [0] A, [1] B. Error frames, the counter
   source and frames that do not parse add nothing; returns the number of halves counted */
uint32_t aa_fusion_amp(const uint8_t *p, size_t len, uint64_t s[2], uint64_t n[2], uint64_t k[2]);
void aa_fusion_reset(void);                                         /* counters to 0 (a new run) */
void aa_fusion_stats(aa_fusion_stats_t *s);
void aa_fusion_ctl_init(aa_fusion_ctl_t *c, aa_fusion_req_fn req, void *u);   /* options from the environment */
int  aa_fusion_opt_ok(int a);                      /* AA_FUSION_OPT (HCLK op 10 a) as the radio takes it */
int  aa_fusion_radio_start(aa_fusion_ctl_t *c);   /* 0: mode 61 runs; else the step's status, all undone */
int  aa_fusion_radio_renew(aa_fusion_ctl_t *c);   /* 0; -1: the radio has lowered the clock (dead man, a stop) */
int  aa_fusion_radio_policy(aa_fusion_ctl_t *c, int policy);   /* HCLK op 9 now (while streaming too) */
void aa_fusion_radio_stop(aa_fusion_ctl_t *c);    /* everything back as the radio had it; any number of calls */
#else
#define AA_FUSION_BUILT 0
static inline void aa_fusion_set_hook(aa_fusion_hook_fn fn, void *user) { (void)fn; (void)user; }
static inline void aa_fusion_frame(const uint8_t *p, size_t len, int64_t t_rd) { (void)p; (void)len; (void)t_rd; }
static inline uint32_t aa_fusion_amp(const uint8_t *p, size_t len, uint64_t s[2], uint64_t n[2], uint64_t k[2]) { (void)p; (void)len; (void)s; (void)n; (void)k; return 0; }
static inline void aa_fusion_reset(void) {}
static inline void aa_fusion_stats(aa_fusion_stats_t *s) { *s = (aa_fusion_stats_t){0}; }
static inline void aa_fusion_ctl_init(aa_fusion_ctl_t *c, aa_fusion_req_fn req, void *u) { *c = (aa_fusion_ctl_t){0}; c->req = req; c->u = u; c->last_step = "-"; }
static inline int  aa_fusion_radio_start(aa_fusion_ctl_t *c) { (void)c; return -38; }
static inline int  aa_fusion_radio_renew(aa_fusion_ctl_t *c) { (void)c; return 0; }
static inline int  aa_fusion_radio_policy(aa_fusion_ctl_t *c, int policy) { (void)c; (void)policy; return -38; }
static inline void aa_fusion_radio_stop(aa_fusion_ctl_t *c) { (void)c; }
#endif
#endif
