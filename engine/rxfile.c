// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// rxfile: run ardsp (v3, or the DMA stage 1 for 'AADR' recordings) over a raw stream recording (the receiver's /tmp/analogascention-rec hook, see aa_engine.c);
// write fields as PGM (line-doubled; RX_COLOR: PPM, RX_RAW: the field's own luma and chroma) and print stats.
//   rxfile REC.bin OUTPREFIX [max_fields_to_write] [skip_fields]
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ardsp.h"
#ifdef RX_NO_STD                                   // (built against an older ardsp.c, without the standard setting)
#define ardsp_set_standard(d_, m_) ((void)(d_), (void)(m_))
#endif

static const char *prefix; static int maxw, written, skip; static ardsp_t *gd;

// ---- RX_AUTO=TWIN.bin:HOLES.txt: narrow AUTO in a closed loop on a DMA stream (tests). The input is the wide filter's
// stream, TWIN the narrow filter's of the same signal (rxbench syn dma4, the same read schedule), HOLES where a change
// the radio takes at each sweep hole lands ("frame read" lines, rxbench RXB_HOLES_OUT). aa_engine.c's rx_fast rule runs
// every 10 ms of stream time on the demodulator's stats (its thresholds; the level is the envelope's C/N only: rx_cn
// needs the radio's gain); a change is told to the demodulator after the next hole it reports (rx_move: up to 40 ms,
// at once when none was seen for 0.1 s) and the radio's stream changes at the sweep hole after that one.
static FILE *rxa_tw; static int rxa_on, rxa_nh, rxa_src, rxa_sp = -1, rxa_spf, rxa_spr, (*rxa_h)[2];
static int rxa_nar, rxa_ask = -1, rxa_ask_hc, rxa_n[2], rxa_hi; static double rxa_ask_t, rxa_tpic = -99, rxa_bad0 = -1, rxa_up0 = -1,
    rxa_dn0 = -1, rxa_tsw = -99, rxa_cnf = 99, rxa_hist[25], rxa_fail = -99, rxa_tdec, rxa_tnar, rxa_tlast;
static void rxa_open(void) {
    const char *e = getenv("RX_AUTO"); if (!e) return;
    char tw[512]; snprintf(tw, sizeof tw, "%s", e); char *c = strrchr(tw, ':'); if (!c) return; *c = 0;
    rxa_tw = fopen(tw, "rb"); FILE *hf = fopen(c + 1, "r"); if (!rxa_tw || !hf) { fprintf(stderr, "rxfile: RX_AUTO: cannot open %s\n", e); exit(2); }
    int cap = 0, f_, r_;
    while (fscanf(hf, "%d %d", &f_, &r_) == 2) { if (rxa_nh == cap) { cap = cap ? 2 * cap : 1024; rxa_h = realloc(rxa_h, (size_t)cap * sizeof *rxa_h); } rxa_h[rxa_nh][0] = f_; rxa_h[rxa_nh][1] = r_; rxa_nh++; }
    fclose(hf); rxa_on = 1; printf("auto: twin %s, %d sweep holes\n", tw, rxa_nh);
}
// the twin's record in step with the input's; the frame the radio sends: the wide one, the narrow one, or the two
// joined at the sweep hole where a change lands
static void rxa_frame(uint8_t *fr, uint32_t len, int fno) {
    static uint8_t ft[2 * 8192 + 64]; uint32_t ht[4];
    if (fread(ht, 4, 4, rxa_tw) != 4 || ht[1] != len || fread(ft, 1, len, rxa_tw) != len) { fprintf(stderr, "rxfile: RX_AUTO: the twin is not in step at frame %d\n", fno); exit(2); }
    ardsp_dmahdr_t dh; const uint16_t *ds;
    if (!ardsp_dma_parse(fr, (int)len, &dh, &ds)) return;
    const size_t o = (size_t)((const uint8_t *)ds - fr); const int k = (int)dh.k;
    if (rxa_sp >= 0 && fno == rxa_spf) {
        const int r = rxa_spr < k ? rxa_spr : k;
        if (rxa_sp) memcpy(fr + o + 2 * (size_t)r, ft + o + 2 * (size_t)r, 2 * (size_t)(k - r));   // (wide reads, then the narrow ones)
        else memcpy(fr + o, ft + o, 2 * (size_t)r);                                                // (narrow reads, then the wide ones)
        printf("auto: the radio takes %s at frame %d read %d\n", rxa_sp ? "narrow" : "wide", fno, r);
        rxa_src = rxa_sp; rxa_sp = -1;
    } else if (rxa_src) memcpy(fr + o, ft + o, 2 * (size_t)k);
}
static void rxa_post(ardsp_t *d, int fno, double now) {   // (after the frame; now: stream seconds)
    float hf; int hv, hp; double hpos; const int hc = ardsp_hole(d, &hf, &hv, &hp, &hpos);
    static int hseen = -1; static double hseen_t;
    if (hc != hseen) { hseen = hc; hseen_t = now; }
    if (rxa_ask >= 0 && (hc != rxa_ask_hc || now - rxa_ask_t >= 0.04 || hc == 0 || now - hseen_t > 0.1)) {   // (rx_after_hole)
        const int seen = hc != rxa_ask_hc;
        ardsp_set_rxfilter_at(d, rxa_ask, rxa_ask ? 2.0 : -2.0, seen ? hc + 1 : 0);
        int k = 0; while (k < rxa_nh && rxa_h[k][0] <= fno) k++;
        if (k < rxa_nh) { rxa_sp = rxa_ask; rxa_spf = rxa_h[k][0]; rxa_spr = rxa_h[k][1]; }
        printf("auto: t %.3f told %s (hole %d), the radio at frame %d\n", now, rxa_ask ? "narrow" : "wide", seen ? hc + 1 : 0, k < rxa_nh ? rxa_h[k][0] : -1);
        rxa_ask = -1;
    }
    static double next; if (now < next) return; next = now + 0.01;
    ardsp_stats_t st; ardsp_stats(d, &st);
    const int pic = st.locked && st.lev_ok;
    if (pic) rxa_tpic = now;
    if (rxa_nar) rxa_tnar += now - rxa_tlast;
    rxa_tlast = now;
    if (rxa_ask >= 0 || rxa_sp >= 0 || ardsp_rxfilter_pending(d)) { rxa_bad0 = rxa_up0 = rxa_dn0 = -1; return; }
    const double cn = st.cn_db > 0 ? st.cn_db - (rxa_nar ? 2.5 : 0.0) : 99;
    rxa_cnf += 0.35 * (cn - rxa_cnf);
    const double ago = rxa_hist[rxa_hi]; rxa_hist[rxa_hi] = rxa_cnf; rxa_hi = (rxa_hi + 1) % 25;
    const double dn = 4.0, up = 9.0, margin = 2.0, dropdb = 6.0, loss = 0.04, q = 0.3, q_s = 0.02, floor_ = 0.0, strong_db = 15.0;
    if (rxa_fail > -99) rxa_fail -= 0.2 * 0.01;
    if (now - rxa_tsw < 0.1) { rxa_bad0 = rxa_up0 = rxa_dn0 = -1; return; }
    int to = -1; const char *why = "";
    if (!rxa_nar) {
        const int tracking = st.stage == 3, recent = now - rxa_tpic < 5.0; int bad; double need = q_s;
        if (st.fade) { bad = rxa_cnf > floor_; why = "coasts through a fade with a carrier there"; }
        else if (!tracking) { bad = 1; why = "lost the lock"; }
        else if (!pic) { bad = 1; why = "lost the picture"; need = loss; }
        else { bad = st.edgeq < q; why = "sync edges failing"; }
        if (!recent) need = 1.0;
        if (!bad) rxa_bad0 = -1; else if (rxa_bad0 < 0) rxa_bad0 = now;
        const int lost = bad && now - rxa_bad0 >= need && rxa_cnf < strong_db;
        const int drop = pic && ago < 90 && ago - rxa_cnf >= dropdb && rxa_cnf < up;
        if (rxa_cnf < dn) { if (rxa_dn0 < 0) rxa_dn0 = now; } else rxa_dn0 = -1;
        const int deep = rxa_dn0 >= 0 && now - rxa_dn0 >= 0.02 && !(st.fade && rxa_cnf <= floor_);
        if (lost || drop || deep) { rxa_fail = rxa_cnf > rxa_fail ? rxa_cnf : rxa_fail; to = 1; if (!lost) why = drop ? "level falling fast" : "in a deep fade"; }
    } else {
        const double need = up > rxa_fail + margin ? up : rxa_fail + margin;
        if (rxa_cnf > need) { if (rxa_up0 < 0) rxa_up0 = now; } else rxa_up0 = -1;
        if (rxa_up0 >= 0 && now - rxa_up0 >= 0.03) { to = 0; why = "level over the need"; }
    }
    if (to >= 0) {
        printf("auto: t %.3f frame %d: %s -> %s (%s; level %.1f dB, edges %.2f, picture %d, fail %.1f)\n", now, fno, rxa_nar ? "narrow" : "wide", to ? "narrow" : "wide", why, rxa_cnf, st.edgeq, pic, rxa_fail);
        rxa_nar = to; rxa_n[to]++; rxa_tsw = now; rxa_ask = to; rxa_ask_hc = hc; rxa_ask_t = now; rxa_tdec = now;
        rxa_bad0 = rxa_up0 = rxa_dn0 = -1;
    }
}

static void on_field(void *u, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)parity; (void)pal; (void)line_us;
    if (getenv("RX_CSTAT")) {                          // RX_CSTAT: per field, the mean |chroma| (Cb, Cr against 128; rows 20 on)
        const uint8_t *c = ardsp_field_chroma(gd); double sum = 0; long n = 0;
        for (int y = 20; y < lines - 4; y += 2) for (int x = 40; x < ARDSP_COLS - 40; x++) { sum += abs((int)c[y * ARDSP_COLS + x] - 128); n++; }
        printf("cstat %llu %.2f\n", (unsigned long long)no, n ? sum / n : 0);
    }
    if (written >= maxw || (int)no <= skip) return;
    char name[512];
    if (getenv("RX_RAW")) {                            // raw field: u32 rows, luma rows x 720, chroma rows x 720 (Cb Cr pairs, even rows)
        snprintf(name, sizeof name, "%s_f%03llu.fld", prefix, (unsigned long long)no);
        FILE *f = fopen(name, "wb"); if (!f) return;
        const uint32_t nr = (uint32_t)lines; fwrite(&nr, 4, 1, f);
        fwrite(luma, 1, (size_t)lines * ARDSP_COLS, f); fwrite(ardsp_field_chroma(gd), 1, (size_t)lines * ARDSP_COLS, f);
        fclose(f); written++; return;
    }
    if (getenv("RX_COLOR")) {                          // colour PPM (BT.601), line-doubled
        const uint8_t *ch = ardsp_field_chroma(gd);
        snprintf(name, sizeof name, "%s_f%03llu.ppm", prefix, (unsigned long long)no);
        FILE *f = fopen(name, "wb"); if (!f) return;
        fprintf(f, "P6\n%d %d\n255\n", ARDSP_COLS, lines * 2);
        static uint8_t row[ARDSP_COLS * 3];
        for (int y = 0; y < lines; y++) {
            const uint8_t *Y = luma + y * ARDSP_COLS, *C = ch + (y & ~1) * ARDSP_COLS;
            for (int x = 0; x < ARDSP_COLS; x++) {
                float yy = Y[x], cb = C[x & ~1] - 128.0f, cr = C[x | 1] - 128.0f;
                int R = (int)(yy + 1.402f * cr), G = (int)(yy - 0.344f * cb - 0.714f * cr), B = (int)(yy + 1.772f * cb);
                row[3 * x] = (uint8_t)(R < 0 ? 0 : R > 255 ? 255 : R); row[3 * x + 1] = (uint8_t)(G < 0 ? 0 : G > 255 ? 255 : G); row[3 * x + 2] = (uint8_t)(B < 0 ? 0 : B > 255 ? 255 : B);
            }
            fwrite(row, 1, sizeof row, f); fwrite(row, 1, sizeof row, f);
        }
        fclose(f); written++; return;
    }
    snprintf(name, sizeof name, "%s_f%03llu.pgm", prefix, (unsigned long long)no);
    FILE *f = fopen(name, "wb"); if (!f) return;
    fprintf(f, "P5\n%d %d\n255\n", ARDSP_COLS, lines * 2);
    for (int r = 0; r < lines; r++) { fwrite(luma + r * ARDSP_COLS, 1, ARDSP_COLS, f); fwrite(luma + r * ARDSP_COLS, 1, ARDSP_COLS, f); }
    fclose(f);
    written++;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: rxfile REC.bin OUTPREFIX [max_fields] [skip_fields]\n"); return 2; }
    prefix = argv[2]; maxw = argc > 3 ? atoi(argv[3]) : 8; skip = argc > 4 ? atoi(argv[4]) : 0;
    FILE *in = fopen(argv[1], "rb"); if (!in) { perror("in"); return 1; }
    static uint16_t s[8192]; static float vt[16384], vv[16384]; static uint8_t ok[16384]; static ardsp_smp_t sm[16384];
    uint32_t h[4];
    ardsp_tb_t tb; memset(&tb, 0, sizeof tb);
    ardsp_tb3_t tb3; memset(&tb3, 0, sizeof tb3);
    if (getenv("ARDSP_V3HI")) tb3.hi = (uint64_t)strtoull(getenv("ARDSP_V3HI"), NULL, 0) << 32;   // (test: the radio clock as if N x 10.7 s had gone by)
    static uint16_t ln[253 * 16];
    // A recording starts wherever the receiver happened to be: from cold, the level window of the first boot is
    // placed from a few milliseconds of picture, and when that picture is bright or dark it lands far enough off to hold
    // a lock without levels for half a second (rp.bin / rf.bin of 2026-12-02: 51 / 74 % hsync instead of 98 % from frame
    // 0, 98 % from any later start). The boot check (ARDSP_BOOTCHK, opt-in in the receiver) at 0.5 MHz boots afresh on
    // this signal then; on in rxfile unless the variables say otherwise.
    setenv("ARDSP_BOOTCHK", "1", 0); setenv("ARDSP_BOOTCHK_MHZ", "0.5", 0);
    ardsp_t *d = ardsp_new(8.4e6, on_field, NULL, NULL); gd = d;
    // Test switches: RX_STD = standard (ardsp_set_standard: 0 auto, 1 NTSC, 2 PAL); RX_RETUNE = frame number at which
    // ardsp_retune() is called (a channel change); RX_LOCKLOG = print every change of the lock state (locked; solid =
    // locked with sync edges measured and levels found, the receiver's "picture" flag) with the frame number and the
    // stream time in lines of 63.556 us since the first frame; RX_MARK = frame number whose time is printed too.
    if (getenv("RX_STD")) ardsp_set_standard(d, atoi(getenv("RX_STD")));
    // RX_WEAKDEC=rlev,cr,lowsync (0 / 1 each): the weak-signal decoder's parts as the receiver's menu sets them
    // (ardsp_set_weak_decoder; 0,0,0 = the menu's default); RX_NCOLOUR=0/1: the narrow filter's colour (ardsp_set_narrow_colour)
    if (getenv("RX_WEAKDEC")) { int a_ = -1, b_ = -1, c_ = -1; sscanf(getenv("RX_WEAKDEC"), "%d,%d,%d", &a_, &b_, &c_); ardsp_set_weak_decoder(d, a_, b_, c_); }
    if (getenv("RX_NCOLOUR")) ardsp_set_narrow_colour(d, atoi(getenv("RX_NCOLOUR")));
#ifndef RX_NO_PIC                                  // (built against an ardsp.c without the picture settings: -DRX_NO_PIC)
    // RX_PIC=mode[,setup,brightness,contrast,saturation,hue,gamma,highlights]: the picture settings (ardsp_set_picture; mode 0 standard,
    // 2 legacy; setup -1 = by the standard, else tenths of IRE; contrast and saturation in %; defaults 0,-1,0,100,100,0,0,1)
    if (getenv("RX_PIC")) {
        ardsp_picture_t p = {0, -1, 0, 100, 100, 0, 100, 1, 100, 0, 0, 0};   // (RX_PIC=mode,setup,brightness,contrast,saturation,hue,gamma,highlights[,white,temp,tint,levelfix])
        sscanf(getenv("RX_PIC"), "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d", &p.mode, &p.setup, &p.brightness, &p.contrast, &p.saturation, &p.hue, &p.gamma, &p.highlights,
               &p.white, &p.temp, &p.tint, &p.levelfix);
        ardsp_set_picture(d, &p);
    }
#endif
    rxa_open();
    const int retune_at = getenv("RX_RETUNE") ? atoi(getenv("RX_RETUNE")) : -1, mark = getenv("RX_MARK") ? atoi(getenv("RX_MARK")) : -1;
    const int locklog = getenv("RX_LOCKLOG") != NULL;
    const int timing = getenv("RX_TIMING") != NULL; double t_push = 0;   // RX_TIMING: the tracking stage's time per stream second
    int fno = 0, pl_ = -1, ps_ = -1; uint64_t tcyc = 0; uint32_t lastend = 0;
    // (RX_LOCKLOG also sums up at the end: stream time locked, and the receiver's status line - LOCK or ---- once a
    // second - as the share of whole stream seconds that end locked; the snow test, engine/tests/snowlock.py, reads it)
    uint64_t tlock = 0; int secs = 0, secs_lock = 0;
    clock_t c0 = clock(); uint64_t total = 0;
    while (fread(h, 4, 4, in) == 4) {
        uint32_t kn[9], n; int nk, ki[9];
        if (h[0] == 0x33524141u) {                     // v3 record: magic, seq, nl, end stamp, start, timer, mode, 0; lines
            uint32_t h2[4]; uint32_t nl = h[2];
            if (fread(h2, 4, 4, in) != 4 || nl > 253 || fread(ln, 32, nl, in) != nl) break;
            tb3.mode = (int)(h2[2] & 0xff); tb3.ant = (int)(h2[2] >> 16) & 1; tb3.perline = (int)(h2[2] >> 17) & 1; tb3.plmask = (h2[2] >> 18) & 1 ? (int)(0x100 | h2[2] >> 24) : 0;
            if (fno == retune_at) ardsp_retune(d);
            if (getenv("RX_SWITCH")) {                 // RX_SWITCH=FRAME:NARROW:MHZ[,...]: ardsp_set_rxfilter at those frames (the
                                                       // receive filter's switch / an AFC step; with rxbench shift's recording)
                for (const char *q = getenv("RX_SWITCH"); q && *q; ) {
                    int f_ = 0, n_ = 0, h_ = 0; double m_ = 0;   // (:1 after the shift: the hole after the last one seen, as the receiver asks)
                    if (sscanf(q, "%d:%d:%lf:%d", &f_, &n_, &m_, &h_) >= 3 && f_ == fno) {
                        float hf_; int hv_, hp_; double hpos_; const int hn_ = h_ ? ardsp_hole(d, &hf_, &hv_, &hp_, &hpos_) + 1 : 0;
                        ardsp_set_rxfilter_at(d, n_, m_, hn_); printf("rxfilter narrow %d shift %+.3f MHz asked at frame %d (hole %d)\n", n_, m_, fno, hn_);
                    }
                    q = strchr(q, ','); if (q) q++;
                }
            }
            if (getenv("RX_STDAT")) {                  // RX_STDAT=FRAME:MODE[,FRAME:MODE...]: set the standard at those frames
                for (const char *q = getenv("RX_STDAT"); q && *q; ) {
                    int f_ = 0, m_ = 0; if (sscanf(q, "%d:%d", &f_, &m_) == 2 && f_ == fno) { ardsp_set_standard(d, m_); printf("standard %d at frame %d\n", m_, fno); }
                    q = strchr(q, ','); if (q) q++;
                }
            }
            int m3 = ardsp_frame_v3(d, &tb3, ln, (int)nl, h[3], sm, 16384);
            struct timespec ta, tb_; if (timing) clock_gettime(CLOCK_MONOTONIC, &ta);
            ardsp_push_block(d, sm, m3); total += 15 * nl;
            if (timing) { clock_gettime(CLOCK_MONOTONIC, &tb_); t_push += (tb_.tv_sec - ta.tv_sec) * 1e9 + (tb_.tv_nsec - ta.tv_nsec); }
            if (fno) { const uint32_t dc = (uint32_t)(h[3] - lastend); tcyc += dc; if (pl_ == 1) tlock += dc; }
            lastend = h[3];
            if (locklog && tcyc >= (uint64_t)(secs + 1) * 400000000u) { secs++; secs_lock += pl_ == 1; }
            const double tl = tcyc / (63.556e-6 * 400e6);
            if (fno == mark) printf("mark frame %d t %.1f lines\n", fno, tl);
            if (locklog) {
                ardsp_stats_t s_; ardsp_stats(d, &s_);
                const int l_ = s_.locked, so_ = s_.solid && s_.lev_ok;
                if (l_ != pl_ || so_ != ps_) printf("lockev frame %d t %.1f lines: locked %d solid %d hlost %llu\n", fno, tl, l_, so_, (unsigned long long)s_.hlost);
                pl_ = l_; ps_ = so_;
            }
            if (getenv("RX_QLOG")) {                   // RX_QLOG: per frame the sync quality and the picture flag (AUTO's inputs)
                ardsp_stats_t s_; ardsp_stats(d, &s_);
                printf("q %.2f %.3f %d %d %d %d %.1f %.3f\n", tl * 63.556e-3, s_.syncq, s_.sync32, s_.solid && s_.lev_ok, s_.fade, s_.stage, s_.cn_db, s_.edgeq);
            }
            if (getenv("RX_HOLES")) {                  // RX_HOLES: every sweep hole the demodulator reports (ardsp_hole)
                static int hc_; float hfl; int hv, hp; double hpos; const int c_ = ardsp_hole(d, &hfl, &hv, &hp, &hpos);
                if (c_ != hc_) { printf("hole %d frame %d field line %.2f valid %d\n", c_, fno, hfl, hv); hc_ = c_; }
            }
            fno++;
            continue;
        }
        if (h[0] == 0x52444141u) {                     // DMA stream record (aadmarec): 'AADR', len, u64 receive time; an AAD1 frame
            static uint8_t fr[2 * 8192 + 64]; static ardsp_tbd_t tbd; static ardsp_smp_t dm[16384]; ardsp_dmahdr_t dh; const uint16_t *ds;
            if (h[1] > sizeof fr || fread(fr, 1, h[1], in) != h[1]) break;
            if (rxa_on) rxa_frame(fr, h[1], fno);
            if (!ardsp_dma_parse(fr, (int)h[1], &dh, &ds)) continue;
            { static ardsp_dmal4_t l4; ardsp_dma_l4(&l4, &dh); }   // (format level 4: the read count, the stamp in reads)
            if (fno == retune_at) ardsp_retune(d);
            if (getenv("RX_SWITCH")) {                 // (as the v3 records: ardsp_set_rxfilter at those frames)
                for (const char *q = getenv("RX_SWITCH"); q && *q; ) {
                    int f_ = 0, n_ = 0, h_ = 0; double m_ = 0;
                    if (sscanf(q, "%d:%d:%lf:%d", &f_, &n_, &m_, &h_) >= 3 && f_ == fno) {
                        float hf_; int hv_, hp_; double hpos_; const int hn_ = h_ ? ardsp_hole(d, &hf_, &hv_, &hp_, &hpos_) + 1 : 0;
                        ardsp_set_rxfilter_at(d, n_, m_, hn_); printf("rxfilter narrow %d shift %+.3f MHz asked at frame %d (hole %d)\n", n_, m_, fno, hn_);
                    }
                    q = strchr(q, ','); if (q) q++;
                }
            }
            {   // RX_DMADROP=P: drop P % of the frames at random before the plan, as the engine's reader does when its queue
                // is full (an overloaded decoder); RX_DMADROP_SEED. After the asks: the host asks whether or not the
                // reader keeps that frame
                static int dp = -1; static uint32_t rs;
                if (dp < 0) { dp = getenv("RX_DMADROP") ? atoi(getenv("RX_DMADROP")) : 0; rs = getenv("RX_DMADROP_SEED") ? (uint32_t)atoi(getenv("RX_DMADROP_SEED")) : 1; }
                if (dp > 0) { rs = rs * 1664525u + 1013904223u; if ((int)((rs >> 8) % 100u) < dp) { fno++; continue; } }   // (counted: RX_SWITCH's frames stay the stream's)
                // RX_DMAGAP=FRAME:N[,FRAME:N...]: N frames in a row from FRAME dropped the same way (a stall of the decoder: the
                // display's mode change, 2026-12-05: 4072 frames a second, so 33 = 8 ms)
                if (getenv("RX_DMAGAP")) { int hit = 0;
                    for (const char *q = getenv("RX_DMAGAP"); q && *q; ) { int f_ = 0, n_ = 0; if (sscanf(q, "%d:%d", &f_, &n_) == 2 && fno >= f_ && fno < f_ + n_) hit = 1; q = strchr(q, ','); if (q) q++; }
                    if (hit) { fno++; continue; } }
            }
            {   // RX_DMANOISE=S: the engine's test noise (AA_DMA_NOISE, aa_engine.c dma_noise_add: S LSB rms a component, a
                // read equal to the one before takes that one's noise - a run of them its first read's -, the receiver's
                // off time (|z| < 8) left alone, a narrow filter frame RX_DMANOISE_NB dB (2.5, as the engine's) less;
                // RX_DMANOISE_OFF=1: noise on every read but a zero one, as until 2026-12-05 (the sweep hole decoded from
                // noise); RX_DMANOISE_OLD=1: the run's reads from the third on each the read before's table entry, as until
                // 2026-12-05; RX_DMANOISE_SEED: where in the table), to replay a recording weaker. RX_DMAPC=1: the
                // recording's carrier power (mean |z|^2 of the reads with |z| >= 8 that are not repeats, DC removed), on
                // stderr every 1000 frames: S for a C/N is sqrt(P / 10^(C/N / 10) / 2) (C/N per read; the narrow filter's
                // reads see 2.5 dB less noise than the wide filter's 20 MHz)
                static int8_t *nz, *nzn; static int ns = -1; static uint32_t nr = 1; enum { NZN = 65536 };
                if (ns < 0) {
                    const double s = getenv("RX_DMANOISE") ? atof(getenv("RX_DMANOISE")) : 0; ns = s > 0;
                    const double nb = getenv("RX_DMANOISE_NB") ? atof(getenv("RX_DMANOISE_NB")) : 2.5;
                    if (ns && (nz = malloc(NZN + 2 * 8192 + 16)) && (nzn = malloc(NZN + 2 * 8192 + 16))) {
                        if (getenv("RX_DMANOISE_SEED")) nr = (uint32_t)atoi(getenv("RX_DMANOISE_SEED"));
                        for (int t_ = 0; t_ < 2; t_++) {
                            uint64_t r = 0x9e3779b97f4a7c15ull; int8_t *tb_ = t_ ? nzn : nz; const double sg = t_ ? s * pow(10.0, -nb / 20.0) : s;
                            for (int i = 0; i < NZN + 2 * 8192 + 16; i += 2) {
                                double u[2]; for (int k = 0; k < 2; k++) { r ^= r << 13; r ^= r >> 7; r ^= r << 17; u[k] = ((double)(r >> 11) + 0.5) / 9007199254740992.0; }
                                const double m = sqrt(-2.0 * log(u[0])) * sg, a = 6.283185307179586 * u[1];
                                for (int k = 0; k < 2; k++) { const double v = lrint(m * (k ? sin(a) : cos(a))); tb_[i + k] = (int8_t)(v < -127 ? -127 : v > 127 ? 127 : v); }
                            }
                        }
                    } else ns = 0;
                }
                if (getenv("RX_DMAPC")) { static double sp, si, sq; static uint64_t np_; const uint16_t *s_ = (const uint16_t *)ds;
                    for (uint32_t i = 0; i < dh.k; i++) { const int I = (int8_t)(s_[i] & 0xff), Q = (int8_t)(s_[i] >> 8); if (I * I + Q * Q >= 64 && (i == 0 || s_[i] != s_[i - 1])) { sp += I * I + Q * Q; si += I; sq += Q; np_++; } }
                    if (!(fno % 1000)) fprintf(stderr, "rxfile: carrier power %.1f, DC %.2f %.2f, reads %llu\n", sp / np_ - (si / np_) * (si / np_) - (sq / np_) * (sq / np_), si / np_, sq / np_, (unsigned long long)np_); }
                if (ns && dh.k <= 8192) {
                    static uint16_t o_[8192]; uint16_t *s_ = (uint16_t *)ds; const int k_ = (int)dh.k;
                    int nrep_ = 0, non_ = 0; for (int i = 1; i < k_; i++) { non_ += s_[i] != 0; nrep_ += s_[i] != 0 && s_[i] == s_[i - 1]; }
                    nr = nr * 1664525u + 1013904223u;
                    const int8_t *z = (non_ > 200 && nrep_ * 100 > non_ * 15 ? nzn : nz) + 2 + ((nr >> 8) % (NZN / 2)) * 2;
                    memcpy(o_, s_, 2 * (size_t)k_);
                    static int old_ = -1; if (old_ < 0) old_ = getenv("RX_DMANOISE_OLD") && atoi(getenv("RX_DMANOISE_OLD"));
                    static int nzoff_ = -1; if (nzoff_ < 0) nzoff_ = getenv("RX_DMANOISE_OFF") && atoi(getenv("RX_DMANOISE_OFF"));
                    // RX_DMAFADE=F0:R:H:DB[,...]: a hand over the antenna - from frame F0 the signal (not the off time, not the
                    // noise) falls by DB dB over R frames (linear in dB), stays H frames, comes back over R frames (4072
                    // frames a second); with RX_DMANOISE as the receiver's own noise floor. F0:R:H:DB:DIP: during the hold,
                    // dips of DIP dB more, 4 - 32 frames long (1 - 8 ms), every 80 - 320 frames (the hand moving; as the
                    // engine's AA_DMA_FADE)
                    double fg_ = 1.0;
                    if (getenv("RX_DMAFADE")) for (const char *q = getenv("RX_DMAFADE"); q && *q; ) {
                        int f0 = 0, r_ = 1, h_ = 0; double db = 0, dip = 0;
                        if (sscanf(q, "%d:%d:%d:%lf:%lf", &f0, &r_, &h_, &db, &dip) >= 4 && r_ > 0) {
                            const int u = fno - f0; double a_ = 0;
                            if (u >= 0 && u < r_) a_ = db * u / r_; else if (u >= r_ && u < r_ + h_) a_ = db; else if (u >= r_ + h_ && u < 2 * r_ + h_) a_ = db * (2 * r_ + h_ - u) / r_;
                            if (dip > 0 && u >= r_ && u < r_ + h_) {   // (dips: a fixed pseudo-random pattern from the fade's start)
                                uint32_t rr = 7; int t_ = 0;
                                while (t_ <= u - r_) {
                                    rr = rr * 1664525u + 1013904223u; const int on = t_ + 80 + (int)((rr >> 8) % 241u);
                                    rr = rr * 1664525u + 1013904223u; const int len = 4 + (int)((rr >> 8) % 29u);
                                    if (u - r_ >= on && u - r_ < on + len) { a_ += dip; break; }
                                    t_ = on + len;
                                }
                            }
                            if (a_ > 0) fg_ *= pow(10.0, -a_ / 20.0);
                        }
                        q = strchr(q, ','); if (q) q++;
                    }
                    for (int i = 0, jp = 0; i < k_; i++) {
                        const uint16_t w = o_[i]; const int rp = i > 0 && w == o_[i - 1], j = rp ? (old_ ? 2 * i - 2 : jp) : 2 * i; jp = j;
                        int lo = (int)lrint((int8_t)(w & 0xff) * fg_) + z[j], hi = (int)lrint((int8_t)(w >> 8) * fg_) + z[j + 1];
                        lo = lo < -128 ? -128 : lo > 127 ? 127 : lo; hi = hi < -128 ? -128 : hi > 127 ? 127 : hi;
                        const int wi = (int8_t)(w & 0xff), wq = (int8_t)(w >> 8);
                        s_[i] = wi * wi + wq * wq >= 64 || (nzoff_ && w) ? (uint16_t)((uint8_t)lo | ((uint16_t)(uint8_t)hi << 8)) : w;
                    }
                }
            }
            if (getenv("RX_QLOG")) { static int qn_; if (!(qn_++ % 4)) { ardsp_stats_t s_; ardsp_stats(d, &s_);
                ardsp_colour_t c_; ardsp_colour_info(d, &c_);
                printf("q %.4f %.3f %d %d %d %d %.1f %.3f narrow %d locked %d fno %d col %d %.3f lev %d\n", tcyc / 400e6, s_.syncq, s_.sync32, s_.solid && s_.lev_ok, s_.fade, s_.stage, s_.cn_db, s_.edgeq, s_.narrow, s_.locked, fno, c_.locked, c_.chroma_gain, s_.lev_ok); } }
            const int m3 = ardsp_frame_dma(d, &tbd, &dh, ds, dm, 16384);
            struct timespec ta, tb_; if (timing) clock_gettime(CLOCK_MONOTONIC, &ta);
            ardsp_push_block(d, dm, m3); total += dh.k;
            if (timing) { clock_gettime(CLOCK_MONOTONIC, &tb_); t_push += (tb_.tv_sec - ta.tv_sec) * 1e9 + (tb_.tv_nsec - ta.tv_nsec); }
            if (fno) { const uint32_t dc = (uint32_t)(dh.mcycle - lastend); tcyc += dc; if (pl_ == 1) tlock += dc; }
            lastend = dh.mcycle;
            if (rxa_on) rxa_post(d, fno, tcyc / 400e6);
            if (locklog && tcyc >= (uint64_t)(secs + 1) * 400000000u) { secs++; secs_lock += pl_ == 1; }
            if (locklog) {
                const double tl = tcyc / (63.556e-6 * 400e6);
                ardsp_stats_t s_; ardsp_stats(d, &s_);
                const int l_ = s_.locked, so_ = s_.solid && s_.lev_ok;
                if (l_ != pl_ || so_ != ps_) printf("lockev frame %d t %.1f lines: locked %d solid %d hlost %llu\n", fno, tl, l_, so_, (unsigned long long)s_.hlost);
                pl_ = l_; ps_ = so_;
            }
            fno++;
            continue;
        }
        if (h[0] == 0x32524141u) {                     // v2 record: magic, seq, nk, n, knots[9], samples
            n = h[3]; nk = (int)h[2];
            if (fread(kn, 4, 9, in) != 9 || n > 8192 || fread(s, 2, n, in) != n || nk < 2 || nk > 9) break;
            for (int k = 0; k < nk - 1; k++) ki[k] = 512 * k;
            ki[nk - 1] = (int)n;
        } else {                                       // v1 record: seq, t0, t1, n, samples
            n = h[3];
            if (n > 8192 || fread(s, 2, n, in) != n) break;
            kn[0] = h[1]; kn[1] = h[2]; ki[0] = 0; ki[1] = (int)n; nk = 2;
        }
        int m = ardsp_frame_knots(d, &tb, s, (int)n, kn, ki, nk, vt, vv, ok, 16384);
        for (int k = 0; k < m; k++) { sm[k].vt = ardsp_qv(vt[k]); sm[k].vv = ardsp_qv(vv[k]); sm[k].cu = sm[k].cv = 0; sm[k].ok = ok[k]; }
        ardsp_push_block(d, sm, m); total += n;
    }
    double cpu = (double)(clock() - c0) / CLOCKS_PER_SEC;
    if (locklog) printf("locksum: %.3f s of stream, locked %.3f s (%.1f %%), status seconds %d, LOCK in %d\n",
                        tcyc / 400e6, tlock / 400e6, tcyc ? 100.0 * (double)tlock / (double)tcyc : 0.0, secs, secs_lock);
    if (timing && tcyc) printf("timing: tracking stage (ardsp_push_block) %.1f ms per second of stream (%.3f s of stream)\n", t_push / 1e6 / (tcyc / 400e6), tcyc / 400e6);
    ardsp_stats_t st; ardsp_stats(d, &st);
    printf("lines %llu (hsync %llu = %.0f%%, coasted %llu), broad %llu, fields %llu (last %d lines), %s line %.3f us, hlost %llu vresync %llu\n",
           (unsigned long long)st.lines, (unsigned long long)st.hsyncs, st.lines ? 100.0 * st.hsyncs / st.lines : 0,
           (unsigned long long)st.coasted, (unsigned long long)st.broad, (unsigned long long)st.fields, st.last_field_lines,
           st.pal ? "PAL" : "NTSC", st.line_us, (unsigned long long)st.hlost, (unsigned long long)st.vresync);
    printf("burst amplitude %.3f MHz\n", st.burst_mhz);
    if (getenv("RX_FADES")) printf("fades %llu, coasting %d, held frames %llu\n", (unsigned long long)st.fades, st.fade, (unsigned long long)st.held_frames);   // (RX_FADES: the fade flywheel's and the fade hold's counts)
    if (getenv("RX_SWITCH")) printf("rxfilter: narrow %d, level moves %llu, pending %d\n", st.narrow, (unsigned long long)st.rf_moves, st.rf_pending);
    if (rxa_on) printf("auto: %d to narrow, %d to wide, %.2f s narrow of %.2f s\n", rxa_n[1], rxa_n[0], rxa_tnar, tcyc / 400e6);
#ifndef RX_NO_PIC
    if (getenv("RX_COLINFO")) {          // (a line of its own, only on request: the regression scripts compare the lines above)
        ardsp_colour_t ci; ardsp_colour_info(d, &ci);
        printf("colour: mode %d, burst locked %d, subcarrier %+.1f Hz against the receiver, chroma gain %.3f, burst window %.2f .. %.2f us, black %.1f IRE\n",
               ci.mode, ci.locked, ci.sc_hz, ci.chroma_gain, ci.win0_us, ci.win1_us, ci.setup_ire);
    }
#endif
    printf("levels: sync %.2f MHz, 40 IRE = %.2f MHz, wrap %.2f MHz, Ct %.2f Cv %.2f, lev_ok %d; cpu %.2f s for %llu samples (%.1f MS/s)\n",
           st.sync_mhz, st.gap_mhz, st.wrap_mhz, st.ct_mhz, st.cv_mhz, st.lev_ok, cpu, (unsigned long long)total, total / cpu / 1e6);
    return 0;
}
