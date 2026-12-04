// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// ---------------------------------------------------------------- stage 1, stream v3: exact timing, hold-aware demod
// The I/Q register holds the latest sample of a 22.4 MS/s stream; a read every 46 CPU cycles (115 ns) therefore
// advances by k = 2 or 3 native samples (4..6 across a line boundary). The step's phase advance is k times the
// per-native advance. The register clock is locked to the CPU clock (7 samples per 125 cycles), so k follows from
// the read time and ONE phase constant c: sample index = floor((7 t + c) / 125). c changes only when the tap
// freezes (one of four positions); it is found per freeze-free stretch by letting the steps that can tell their
// own k from the data vote. Stretches too short to vote fall back to the per-step decision.
// Split in two so several threads can share the work: ardsp_v3_plan() is cheap and must run in frame order (time
// base, level statistics); ardsp_v3_work() does the demodulation and touches nothing shared.
#define V3_READ_CYC 46.0f
#define V3_NATIVE_CYC (125.0f / 7.0f)             // CPU cycles (400 MHz) per native sample: exactly 7 per 125
#define V3_FS_MHZ (400.0f / V3_NATIVE_CYC)        // 22.4 exactly
#define V3_FR_MHZ (400.0f / V3_READ_CYC)          // 8.696: one turn of the mean step angle
#define V3_MAXS (253 * 15 + 16)
#define V3_NONE INT32_MIN
#define V3_SEGS 4

// worker profile (nanoseconds per pass, summed over all workers; ARDSP_PROF)
int64_t v3prof[8]; int v3prof_on = -1; int64_t v3prof_frames;
static int v3dbg_hk, v3_kdata, v3_smoothc, v3_bdbg, v3_adbg, v3_kdbg;
static float v3_holeflat = 0.45f; static int v3_holek = 4, v3_stallk = 6, v3_noacqfill, v3_noc4;
// Reception options (research/reception; active only while the signal is weak: the video SNR below ARDSP_RXCN dB, default
// 15; 99 = always; see v3_rx_weak()):
//   ARDSP_CR=3   (the default) click repair: a step far from the median of the steps around it takes the alias nearest
//                that median, if one is near it (pass 3b); 1: the older rule (a step an alias away from where both
//                neighbours agree; the weak-signal assist's until 2026-12-04), 0: off
//   ARDSP_CI=1   impulse concealment: an isolated outlier step whose carrier was weak takes its neighbours' mean (off)
static int v3_cr = -1, v3_ci; static float v3_cr_near = 0.4f, v3_cr_big = 0.55f, v3_cr_agree = 0.25f, v3_ci_big = 2.0f, v3_ci_w = 0.35f, v3_ci_agree = 1.0f;
// (the menu's Weak signal assist = AUTO, ardsp_set_weak_assist(): L5LOW = 0.5 unless the variables say otherwise;
// the tracker's part, the stronger noise filter, in ardsp.c)
static float v3_l5a, v3_l5b, v3_l5c;                       // luma filter of ARDSP_VSMOOTH=2 (see v3 init)
static void v3_set_l5(double G) {                          // G = its gain at 2 MHz (sharpness)
    const double fsr = 400.0 / V3_READ_CYC, w0 = 2 * M_PI * 3.579545 / fsr, w1 = 2 * M_PI * 2.0 / fsr;
    // c + 2b + 2a = 1;  c + 2b cos w0 + 2a cos 2w0 = 0;  c + 2b cos w1 + 2a cos 2w1 = G
    const double p0 = 2 - 2 * cos(w0), q0 = 2 - 2 * cos(2 * w0), p1 = 2 - 2 * cos(w1), q1 = 2 - 2 * cos(2 * w1);
    const double a = ((1 - G) * p0 - p1) / (q1 * p0 - q0 * p1), b = (1 - q0 * a) / p0;
    v3_l5a = (float)a; v3_l5b = (float)b; v3_l5c = (float)(1 - 2 * a - 2 * b);
}
// (reception experiment) ARDSP_L5LOW = the luma filter's gain at 2 MHz below the C/N threshold (0 = unchanged)
static float v3_l5low[3]; static int v3_l5low_on, v3_l5low_env, v3_rx_done; static float v3_rip_on;
static int v3_rxsnr = 1; static float v3_rip_off, v3_rxg = 1.9f, v3_rxgw = 0.7f;   // the weak test: on video SNR (C/N and deviation), its hysteresis, the nominal deviation and its weight
static float v3_hold_db = 6.0f, v3_hold_rip;             // fade hold: how far below its running level the carrier must fall; ripple above which a frame is unusable
static void v3_calc_l5(double G, float *o) {
    const double fsr = 400.0 / V3_READ_CYC, w0 = 2 * M_PI * 3.579545 / fsr, w1 = 2 * M_PI * 2.0 / fsr;
    const double p0 = 2 - 2 * cos(w0), q0 = 2 - 2 * cos(2 * w0), p1 = 2 - 2 * cos(w1), q1 = 2 - 2 * cos(2 * w1);
    const double a = ((1 - G) * p0 - p1) / (q1 * p0 - q0 * p1), b = (1 - q0 * a) / p0;
    o[0] = (float)a; o[1] = (float)b; o[2] = (float)(1 - 2 * a - 2 * b);
}
static float v3_l5g = 0.85f, v3_l5lowg = 0.5f;            // (the gains the two filters were made with)
// the luma filter's taps for a frame whose read period is rc cycles (the null stays on the subcarrier); cached per rc
static const float *v3_l5_rc(int rc, int low) {
    static float tab[2][16][3]; static uint8_t done[2][16];
    const int k = rc - 40; if (k < 0 || k >= 16) return NULL;
    if (!__atomic_load_n(&done[low][k], __ATOMIC_ACQUIRE)) {
        const double G = low ? v3_l5lowg : v3_l5g, fsr = 400.0 / rc, w0 = 2 * M_PI * 3.579545 / fsr, w1 = 2 * M_PI * 2.0 / fsr;
        const double p0 = 2 - 2 * cos(w0), q0 = 2 - 2 * cos(2 * w0), p1 = 2 - 2 * cos(w1), q1 = 2 - 2 * cos(2 * w1);
        const double a = ((1 - G) * p0 - p1) / (q1 * p0 - q0 * p1), b = (1 - q0 * a) / p0;
        tab[low][k][0] = (float)a; tab[low][k][1] = (float)b; tab[low][k][2] = (float)(1 - 2 * a - 2 * b);
        __atomic_store_n(&done[low][k], 1, __ATOMIC_RELEASE);
    }
    return tab[low][k];
}
static void v3_rx_init(void) {                            // the reception options' variables, once
    if (__atomic_load_n(&v3_rx_done, __ATOMIC_ACQUIRE)) return;
    const double l5 = getenv("ARDSP_L5LOW") ? atof(getenv("ARDSP_L5LOW")) : 0;
    v3_l5low_env = getenv("ARDSP_L5LOW") != NULL; v3_calc_l5(l5 > 0 ? l5 : 0.5, v3_l5low); v3_l5low_on = l5 > 0; v3_l5lowg = (float)(l5 > 0 ? l5 : 0.5);
    if (getenv("ARDSP_CR")) v3_cr = atoi(getenv("ARDSP_CR"));
    if (getenv("ARDSP_CR_BIG")) v3_cr_big = (float)atof(getenv("ARDSP_CR_BIG"));
    if (getenv("ARDSP_CR_AGREE")) v3_cr_agree = (float)atof(getenv("ARDSP_CR_AGREE"));
    if (getenv("ARDSP_CR_NEAR")) v3_cr_near = (float)atof(getenv("ARDSP_CR_NEAR"));
    if (getenv("ARDSP_CI")) v3_ci = atoi(getenv("ARDSP_CI"));
    if (getenv("ARDSP_CI_BIG")) v3_ci_big = (float)atof(getenv("ARDSP_CI_BIG"));
    if (getenv("ARDSP_CI_W")) v3_ci_w = (float)atof(getenv("ARDSP_CI_W"));
    if (getenv("ARDSP_CI_AGREE")) v3_ci_agree = (float)atof(getenv("ARDSP_CI_AGREE"));
    if (getenv("ARDSP_HOLD_DB")) v3_hold_db = (float)atof(getenv("ARDSP_HOLD_DB"));
    v3_hold_rip = (float)pow(10.0, -((getenv("ARDSP_HOLD_CN") ? atof(getenv("ARDSP_HOLD_CN")) : 8.0) + 3.0) / 20.0);
    if (getenv("ARDSP_RXSNR")) v3_rxsnr = atoi(getenv("ARDSP_RXSNR"));
    if (getenv("ARDSP_RXG")) v3_rxg = (float)atof(getenv("ARDSP_RXG"));
    if (getenv("ARDSP_RXGW")) v3_rxgw = (float)atof(getenv("ARDSP_RXGW"));
    v3_rip_on = (float)pow(10.0, -((getenv("ARDSP_RXCN") ? atof(getenv("ARDSP_RXCN")) : v3_rxsnr ? 15.0 : 16.0) + 3.0) / 20.0);
    v3_rip_off = v3_rip_on * (float)pow(10.0, -(getenv("ARDSP_RXHYST") ? atof(getenv("ARDSP_RXHYST")) : 1.0) / 20.0);
    __atomic_store_n(&v3_rx_done, 1, __ATOMIC_RELEASE);
}
// Is the signal weak (the weak-signal assist and the reception experiments act)? Above the FM threshold the picture's
// noise goes with C/N and with the deviation squared: at the same C/N a VTX of 1.19 MHz / 40 IRE (BetaFPV) has
// 20 log(1.9 / 1.19) = 4.1 dB less video SNR than one of 1.9 (the owner's). So the test is on the video SNR,
//   cn + ARDSP_RXGW x 20 log(G / ARDSP_RXG)
// cn: the envelope-ripple estimate (-20 log ripple - 3); G: the measured 40 IRE in MHz once the levels are known
// (ARDSP_RXG, 1.9: the owner's VTX); on below ARDSP_RXCN (15) dB, off again above ARDSP_RXCN + ARDSP_RXHYST (1) dB.
// Measured (make rxbench, deviation scaled x1 / 0.8 / 0.63, assist always on against off): the assist starts to pay at
// 13.75 / 15.5 / 17.45 dB of true C/N, 1.75 and 3.7 dB apart (20 log: 1.9 and 4.0), i.e. at 15.4 / 16.7 / 18.1 dB of
// the estimate, which reads high there (about 0.7 dB per dB): ARDSP_RXGW 0.7 puts all three at 15.3. Above that point
// the assist costs about 0.9 dB of PSNR per dB, hence the narrow hysteresis. ARDSP_RXSNR=0: the C/N test without
// hysteresis, as until 0.1.0-beta4 (estimated C/N below ARDSP_RXCN, then 16). Called once per frame by the plan, in
// frame order.
static int v3_rx_weak(ardsp_t *d) {
    if (!v3_rxsnr) return d->ripple > v3_rip_on;
    float q = 1.0f;
    if (d->lev_init && d->g > 0.8) { q = powf(v3_rxg / (float)d->g, v3_rxgw); q = q < 0.5f ? 0.5f : q > 2.0f ? 2.0f : q; }
    const float r = d->ripple * q;
    if (r > v3_rip_on) d->lowsnr = 1; else if (r < v3_rip_off) d->lowsnr = 0;
    return d->lowsnr;
}
static volatile int v3_clast = -1;      // the phase of the last long stretch (any worker): fixes the four possible values
#define V3P(k) do { if (v3prof_on) { int64_t tn_ = prof_ns(); v3prof[k] += tn_ - tp_; tp_ = tn_; } } while (0)
// This CPU's caches are small (32 KB, then straight to a shared 512 KB), and a whole frame's working data is far
// larger: passes over the whole frame ran at memory speed. So the frame is worked through in chunks of V3_CL lines,
// every stage following right behind the one before it, and the per-step working data lives in small circular
// windows that stay in the first-level cache. Only what the phase vote needs is kept for the whole frame.
#define V3_CL 12                                  // lines per chunk (even); 180 steps
#define V3_WIN 512                                // working window in steps (power of two, > chunk + stage lags)
#define W_(i) ((i) & (V3_WIN - 1))
struct v3step { float fs3, fv, cu, cv; uint32_t ok; };
struct v3pre { float r, i, w, e; };
struct ardsp_v3scratch {
    // whole frame: written in the first sweep, read in the second
    int32_t th[V3_MAXS], A[V3_MAXS];
    float tm[V3_MAXS], dtx[256];
    uint8_t stv[V3_MAXS], ph[V3_MAXS], sg[V3_MAXS], kk[V3_MAXS], zn[V3_MAXS], la[V3_MAXS];
    uint8_t hf[V3_MAXS];                                    // step filled in across a pause (see the hole policy)
    uint16_t sidx[V3_MAXS];                                 // colour notch: table index per step
    float a2s[V3_MAXS];                                     // (ARDSP_CR / ARDSP_CI) |z|^2 of each sample / the mean's
    int hk[V3_SEGS][2][125];
    // working windows
    float pre[V3_CL * 15], pim[V3_CL * 15];
    float f1[V3_WIN];
    struct v3step st[V3_WIN];
    struct v3pre pz[V3_WIN];                                // prefix sums of the chroma products
    float qr[V3_WIN], qi[V3_WIN];                           // PAL: prefix sums of e^(-2j theta) of the same steps (v3_palimg)
};
ardsp_v3scratch_t *ardsp_v3_scratch_new(void) { return calloc(1, sizeof(struct ardsp_v3scratch)); }

int ardsp_v3_plan(ardsp_t *d, ardsp_tb3_t *tb, const uint16_t *lines, int nl, uint32_t endstamp,
                  ardsp_v3plan_t *pl, int cap) {
    if (nl < 2 || nl > 253) return 0;
    v3_rx_init();
    if (tb->perline) {   // per-line antenna selection: each stream line's chain (pl->chl)
        if (tb->plmask & 0x100) {   // from the header: the chain after each line pause (a stamp jump of over 1000 cycles)
            // A line's stamp is taken before its pause and its reads come after it, so the jump shows between the stamp
            // of the line that paused and the next stamp: that line already has the new chain. (Counted from the jump
            // before it, as until 0.1.0-beta4-test1+perlinefix2, every chain change was one line late.)
            int k = 0;
            for (int L = 0; L < nl; L++) {
                if ((uint16_t)((L + 1 < nl ? lines[16 * (L + 1)] : (uint16_t)endstamp) - lines[16 * L]) > 1000) k++;
                pl->chl[L] = (uint8_t)(k == 0 ? tb->ant & 1 : k <= 8 ? (tb->plmask >> (k - 1)) & 1 : (tb->plmask >> 7) & 1);
            }
        } else for (int L = 0; L < nl; L++) pl->chl[L] = (uint8_t)(lines[16 * L] & 1);   // (the first per-line image)
    }
    // 64-bit end stamp, then line stamps backwards: nxt = stamp of the following line (or the end stamp)
    if (tb->have && endstamp < tb->raw_last) tb->hi += 1ull << 32;
    tb->raw_last = endstamp;
    {
        int64_t cur = (int64_t)(tb->hi | endstamp);
        for (int L = nl - 1; L >= 0; L--) { pl->nxt[L] = cur; cur -= (int64_t)((uint32_t)(cur - lines[16 * L]) & 0xffffu); }
    }
    // The register reads run on the 200 MHz bus clock: they complete on every second CPU cycle only, always the
    // same ones, while the time stamps (mcycle) are taken on whatever cycle the instruction lands on. A line whose
    // period is odd therefore changes the distance between the stamp and the reads it refers to by one cycle (7/125
    // of a native sample). Rounding every stamp to the bus clock removes that: nxt[] becomes the reads' reference.
    // (Measured on constant-frequency stretches: with the plain stamps one line in four of the burst firmware, whose
    // loop has an odd period there, had its 2-or-3-sample decisions wrong at 14 of the 125 read phases.)
    {
        static int par = -1;
        if (par < 0) { const char *e = getenv("ARDSP_PAR"); par = e ? atoi(e) : 0; }
        if (par < 2) for (int L = 0; L < nl; L++) pl->nxt[L] -= (pl->nxt[L] ^ par) & 1;
    }
    // This frame's read period in cycles (rc): a line is 15 reads and 7 cycles of its own (696 / 698: 46). Chain B's
    // read (BB+0xe74's high half: load, shift, store, where A's is load, store) may take longer on the bus; whatever it
    // takes, the stamps tell: the most common period of the lines without a pause. Every step of a frame with rc != 46
    // goes through the plain C paths (the vector ones assume 46); with rc = 46 nothing changes. ARDSP_RC: fixed value.
    {
        static int rcf = -1;
        if (rcf < 0) { const char *e = getenv("ARDSP_RC"); rcf = e ? atoi(e) : 0; }
        int rh[16] = {0}, rn = 0;
        for (int L = 1; L < nl; L++) {
            const int64_t dd = pl->nxt[L] - pl->nxt[L - 1];
            if (dd < 600 || dd > 900) continue;
            const int r = (int)lrint((double)(dd - 7) / 15.0) - 40;
            if (r >= 0 && r < 16) { rh[r]++; rn++; }
        }
        int rb = 6; for (int r = 0; r < 16; r++) if (rh[r] > rh[rb]) rb = r;
        pl->rc = rcf >= 40 && rcf <= 55 ? rcf : rn >= 8 ? 40 + rb : (d->rc_last ? d->rc_last : 46);
        d->rc_last = pl->rc;
    }
    const int rc = pl->rc;
    {   // ARDSP_ODDLINE (on by default since the 2026-12-03 box test; =0 for the old timing): the radio reads chain B, and both chains per line, two stream
        // lines a turn of its loop (aa_capture_sync_b, _bl, _pl), and the turn's own instructions (4) come after the
        // second line's reads, before the next stamp: that line is 6 cycles longer (727 / 733 at 48 cycles a read) and
        // its reads end that much earlier before the stamp that follows them. Taken as ending at that stamp (as every
        // line was), every other line of such a frame had its 2-or-3-sample decisions made at a phase ~45 / 125 off:
        // twice the luma noise of chain A's frames (hold B, FRAME's B frames and every PER LINE frame). The difference
        // is measured per frame from the stamps (the commonest period of each line parity); chain A's frames (46
        // cycles, four lines a turn, 696 .. 698) are left as they are.
        static int ol = -1;
        if (ol < 0) { const char *e = getenv("ARDSP_ODDLINE"); ol = e ? atoi(e) : 1; }
        if (ol == 1 && rc != 46) {
            int hc[2][32]; memset(hc, 0, sizeof hc);
            for (int L = 1; L + 1 < nl; L++) {
                const int r = (int)(uint16_t)(lines[16 * (L + 1)] - lines[16 * L]) - 15 * rc;
                if (r >= 0 && r < 32) hc[L & 1][r]++;
            }
            int be = 0, bo = 0;
            for (int r = 1; r < 32; r++) { if (hc[0][r] > hc[0][be]) be = r; if (hc[1][r] > hc[1][bo]) bo = r; }
            if (hc[0][be] >= 8 && hc[1][bo] >= 8 && bo - be >= -12 && bo - be <= 12) d->odd_d = bo - be;
            if (d->odd_d) for (int L = 1; L < nl; L += 2) pl->nxt[L] -= d->odd_d;
        }
    }
    {   // ARDSP_CHDLY: chain B's samples this many cycles later than chain A's (0, the default: the two chains share the
        // receiver's sample clock). For the box test of per-line diversity's colour; a line of chain B is read as
        // having been taken that much earlier.
        static int chd = -99999;
        if (chd == -99999) { const char *e = getenv("ARDSP_CHDLY"); chd = e ? atoi(e) : 0; }
        if (chd) for (int L = 0; L < nl; L++) if (tb->perline ? pl->chl[L] : (tb->ant & 1)) pl->nxt[L] -= chd;
    }
    const int64_t t0 = pl->nxt[0] - 14 * rc;                       // read time of the frame's first sample
    d->unit_mhz = V3_FR_MHZ / 65536.0f; d->wrap_mhz = V3_FR_MHZ;
    float fr_amp = 0, fr_rip = -1;                                 // this frame's carrier level and envelope ripple (fade hold)
    {   // level diagnostics and I/Q DC offset
        int cl = 0, cnt = 0, dn = 0, dnb = 0, cntc[2] = {0, 0}; float am = 0, amc[2] = {0, 0}, si = 0, sq = 0, sib = 0, sqb = 0, thr = 0.4f * d->amp;
        const float off = 0.25f * d->amp;
        for (int L = 0; L < nl; L += 2) {
            int weak = 0; const int chl = tb->perline ? pl->chl[L] : tb->ant & 1;
            for (int j = 3; j < 16; j += 6) {
                uint16_t x = lines[16 * L + j];
                int I = (int8_t)(x & 0xff), Q = (int8_t)(x >> 8), ai = abs(I), aq = abs(Q);
                float a = (ai > aq ? ai + 0.4f * aq : aq + 0.4f * ai);
                cl += (ai >= 126 || aq >= 126); am += a; cnt++; weak += a < off; amc[chl] += a; cntc[chl]++;
                if (x != lines[16 * L + j - 1] && a > thr) { si += I; sq += Q; dn++; if (chl) { sib += I; sqb += Q; dnb++; } }
            }
            // Sweep mode: the receiver switches off for about a line when its measurement step restarts. Six
            // sampled stream lines in a row (22 us) without signal = such a hole; its start time is kept and turned
            // into a place in the field below (for the caller's control of the step length, ardsp_hole()).
            // (A candidate is taken when its run ends, or at nine sampled lines; the place decides below whether it
            // is one: see "broad pulses".)
            if (weak == 3) {
                if (d->hole_run++ == 0) d->hole_t0 = pl->nxt[L];
                if (d->hole_run == 9 && d->hole_qk < 8) { d->hole_qt[d->hole_qk] = d->hole_t0; d->hole_qn[d->hole_qk++] = 9; }
            } else {
                if (d->hole_run >= 6 && d->hole_run < 9 && d->hole_qk < 8) { d->hole_qt[d->hole_qk] = d->hole_t0; d->hole_qn[d->hole_qk++] = d->hole_run; }
                d->hole_run = 0;
            }
        }
        d->amp += 0.05f * (am / cnt - d->amp); d->clip += 0.05f * (100.0f * cl / cnt - d->clip);
        for (int c = 0; c < 2; c++) if (cntc[c] >= 6) d->amp_ch[c] += 0.05f * (amc[c] / cntc[c] - d->amp_ch[c]);   // (each chain on its own lines)
        // (one offset per receive chain: with antenna diversity, stream mode 25, the chain changes from frame to frame)
        if (!tb->perline) { if (dn > 50) { float *o = d->dcx[tb->ant & 1]; o[0] += 0.02f * (si / dn - o[0]); o[1] += 0.02f * (sq / dn - o[1]); } }
        else {   // (per-line chains: each chain's own lines)
            const int dna = dn - dnb;
            if (dna > 25) { float *o = d->dcx[0]; o[0] += 0.02f * ((si - sib) / dna - o[0]); o[1] += 0.02f * ((sq - sqb) / dna - o[1]); }
            if (dnb > 25) { float *o = d->dcx[1]; o[0] += 0.02f * (sib / dnb - o[0]); o[1] += 0.02f * (sqb / dnb - o[1]); }
        }
        fr_amp = cnt ? am / cnt : 0;
    }
    {   // carrier-to-noise estimate: FM has a constant envelope, so the amplitude ripple inside one 15-sample line is
        // additive noise wherever the picture is flat. Take the 20th percentile over every 4th line.
        // I/Q balance. The tap's I is 3.6 % larger than its Q and the two are 4.2 deg short of a right angle (the same
        // on both receive chains, at every gain; measured on raw stream recordings, offsets removed, as the power
        // ratio and the correlation of I and Q, which are 1 and 0 for a clean FM carrier). On an FM carrier that is
        // an image 27.7 dB down: a phase error of +-0.04 rad turning at twice the carrier's own rate, which the
        // 2-or-3-sample steps turn into a fine pattern of several grey levels - the grain that did not depend on the
        // signal level. Q is put right
        // before anything else: Q' = Q + a Q + b I. The two numbers are also measured as it runs (I and Q of a
        // constant-envelope signal must have the same power and no correlation), slowly, and kept close to the
        // measured ones; ARDSP_IQBAL=0: off, 1: the fixed numbers.
        int hist[64] = {0}, tot = 0;
        const float qa = d->iqbal ? d->iq_a : 0, qb = d->iqbal ? d->iq_b : 0;
        double sii = 0, sqq = 0, siq = 0; int sn = 0;
        for (int L = 1; L < nl; L += 4) {
            const uint16_t *p = lines + 16 * L; float s1 = 0, s2 = 0, li = 0, lq = 0, lx = 0; int frozen = 0, clipd = 0;
            const int chr = tb->perline ? pl->chl[L] : tb->ant & 1; const float oi = d->dcx[chr][0], oq = d->dcx[chr][1];
            for (int j = 1; j < 16; j++) {
                const int ri = (int8_t)(p[j] & 0xff), rq = (int8_t)(p[j] >> 8);
                float I = (float)ri - oi, Q0 = (float)rq - oq, Q = Q0 + qa * Q0 + qb * I, a = sqrtf(I * I + Q * Q);
                s1 += a; s2 += a * a; frozen |= (j > 1 && p[j] == p[j - 1]);
                li += I * I; lq += Q0 * Q0; lx += I * Q0; clipd |= (ri >= 126 || ri <= -126 || rq >= 126 || rq <= -126);
            }
            float mean = s1 * (1.0f / 15), var = s2 * (1.0f / 15) - mean * mean;
            if (frozen || mean < 4) continue;
            if (!clipd && mean > 0.6f * d->amp) { sii += li; sqq += lq; siq += lx; sn += 15; }
            int b = (int)(sqrtf(var > 0 ? var : 0) / mean * 200.0f); if (b > 63) b = 63;
            hist[b]++; tot++;
        }
        d->rip_fr = -1;                                                  // (too few groups to tell: see fade_vote)
        if (tot >= 20) {
            int acc = 0, b = 0;
            while (b < 63 && (acc += hist[b]) * 5 < tot) b++;
            d->ripple += 0.02f * (((float)b + 0.5f) / 200.0f - d->ripple); fr_rip = ((float)b + 0.5f) / 200.0f; d->rip_fr = fr_rip;
        }
        if (d->iqbal == 2 && sn >= 300 && sqq > 0 && sii > 0) {
            const double r = sii / sqq, x = siq / sqrt(sii * sqq);          // this frame's power ratio and correlation
            if (r > 0.8 && r < 1.3 && x > -0.2 && x < 0.2) {
                d->iq_r += 0.002 * (r - d->iq_r); d->iq_x += 0.002 * (x - d->iq_x);
                const double g = sqrt(d->iq_r), c = sqrt(1.0 - d->iq_x * d->iq_x);
                d->iq_a = (float)(g / c - 1.0); d->iq_b = (float)(-d->iq_x / c);
            }
        }
    }
    {   // ARDSP_LHOLD=C/N dB (diversity option, 0 = off, the default): a stream line whose own carrier-to-noise estimate
        // (envelope ripple of its 15 samples, the estimate above) is below that, or whose carrier is under a quarter of
        // the running level, gives no samples: the picture keeps the field before there (the pixels without samples
        // do already). With per-line diversity both chains were bad at that moment: the last good picture of that
        // place is shown instead of noise. No delay (the field before is in the field store anyway).
        static float lh = -1; static float lhr;
        if (lh < 0) { const char *e = getenv("ARDSP_LHOLD"); lh = e ? (float)atof(e) : 0; lhr = (float)pow(10.0, -(lh + 3.0) / 20.0); }
        pl->nbad = 0;
        if (lh > 0 && d->lev_init) {
            const float amin = 0.25f * d->amp;
            for (int L = 0; L < nl; L++) {
                const uint16_t *p = lines + 16 * L; const int chr = tb->perline ? pl->chl[L] : tb->ant & 1;
                const float oi = d->dcx[chr][0], oq = d->dcx[chr][1]; float s1 = 0, s2 = 0;
                for (int j = 1; j < 16; j++) {
                    const float I = (float)(int8_t)(p[j] & 0xff) - oi, Q = (float)(int8_t)(p[j] >> 8) - oq, a = sqrtf(I * I + Q * Q);
                    s1 += a; s2 += a * a;
                }
                const float mean = s1 * (1.0f / 15), var = s2 * (1.0f / 15) - mean * mean;
                pl->lbad[L] = (uint8_t)(mean < amin || sqrtf(var > 0 ? var : 0) > lhr * mean);
            }
            // (the sync stays: the lines around each pause, which start 2.2 us after the sync edge, are always kept -
            // the pause line and the three before it (~5 us), and the frame's last three, before its end gap)
            for (int L = 0; L < nl; L++) {
                const int pause = (uint16_t)((L + 1 < nl ? lines[16 * (L + 1)] : (uint16_t)endstamp) - lines[16 * L]) > 1000;
                if (pause || L + 1 >= nl) for (int k = L - 3; k <= L; k++) if (k >= 0) pl->lbad[k] = 0;
            }
            for (int L = 0; L < nl; L++) pl->nbad += pl->lbad[L];
        }
    }
    {   // ARDSP_POSTPAUSE = cycles (9, the default; 0 = off): the first stream lines after a line pause, in frames of chain B's
        // and per-line diversity's loops (48-cycle reads). Field report 2026-12-03: a strip of isolated bright and
        // coloured dots in the picture's first ~25 columns, a row of them every few lines, with PER LINE (worst), hold B
        // and FRAME's B frames, never with chain A. On the radio these loops' first stream lines after a pause are often
        // 20 - 45 cycles longer than their others (727 / 733 -> 753 .. 773; chain A's loop: 3 - 5 at most): the loop is
        // held up for a while after the pause's cache and USB work, and the delays fall inside the line (on hold B at
        // the 32-byte boundaries of the loop's code; not at the same reads in every line or loop). The stamps tell only
        // the total: the reads were taken as evenly spaced up to the next stamp, and some of their 2-or-3-sample
        // decisions came out wrong - one bright or dark dot each (and its colour). Such a line (one of the four after a
        // pause, longer than its parity's commonest period by this many cycles or more) still feeds the line timing
        // (left out, the sync was found on 91 instead of 98 % of the lines), but gives the picture nothing: its pixels
        // keep the field before, brightness and colour (output samples' ok bit 2). Replays of the 2026-12-03 stream recordings, share of
        // speckled pixels in the picture's first 32 columns: hold B 0.57 -> 0.14 %, FRAME 0.59 -> 0.15 %, PER LINE
        // 1.18 -> 0.47 % (chain A alone 0.13 %, the picture's middle 0.7 %). Chain A's frames are left as they are.
        static int pp = -1;
        if (pp < 0) { const char *e = getenv("ARDSP_POSTPAUSE"); pp = e ? atoi(e) : 9; }
        pl->npb = 0;
        if (pp > 0 && rc != 46 && (tb->perline || (tb->ant & 1))) {
            int hc[2][32]; memset(hc, 0, sizeof hc);
            for (int L = 1; L + 1 < nl; L++) {
                const int r = (int)(uint16_t)(lines[16 * (L + 1)] - lines[16 * L]) - 15 * rc;
                if (r >= 0 && r < 32) hc[L & 1][r]++;
            }
            int bm[2] = {0, 0};
            for (int q = 0; q < 2; q++) for (int r = 1; r < 32; r++) if (hc[q][r] > hc[q][bm[q]]) bm[q] = r;
            if (hc[0][bm[0]] >= 8 && hc[1][bm[1]] >= 8) {
                int since = 99;
                for (int L = 0; L < nl; L++) {
                    pl->ppb[L] = 0;
                    if (L + 1 >= nl) continue;
                    const int g = (int)(uint16_t)(lines[16 * (L + 1)] - lines[16 * L]);
                    if (g > 1000) { since = 0; continue; }
                    if (++since <= 4 && g - 15 * rc - bm[L & 1] >= pp) { pl->ppb[L] = 1; pl->npb++; }
                }
            }
        }
    }
    {   // fade hold (ardsp_set_fade_hold): a frame whose own C/N estimate is below ARDSP_HOLD_CN (8 dB) while its carrier
        // is more than ARDSP_HOLD_DB (6) dB below its running level (followed slowly, and not while faded) is a fade:
        // for at most the hold time in a row such frames give no samples at all; the picture keeps the field before
        // there and the line timing coasts. (Both tests: a dip of the carrier alone, with the picture still good, is
        // not held; nor is a signal that is weak all the time.)
        pl->hold = 0;
        if (d->hold_ms > 0) {
            if (d->amp_ref <= 0) d->amp_ref = fr_amp;
            const double us = (double)(pl->nxt[nl - 1] - pl->nxt[0]) / 400.0 + 4.0;   // (the frame's span, us)
            const int bad = fr_rip > v3_hold_rip || (fr_rip < 0 && fr_amp < 0.1f * d->amp_ref);   // (fr_rip < 0: too few lines to tell)
            if (d->lev_init && bad && fr_amp < d->amp_ref * (float)pow(10.0, -v3_hold_db / 20.0)) {
                d->hold_us += us; pl->hold = d->hold_us <= 1000.0 * d->hold_ms; d->held_frames += (uint64_t)pl->hold;
            } else { d->hold_us = 0; if (!bad) d->amp_ref += 0.002f * (fr_amp - d->amp_ref); }
        } else d->amp_ref = 0;
    }
    // The levels and the window centre as one snapshot: the tracker may be moving them for a receive filter / LO change
    // (ardsp_set_rxfilter, rf_apply in ardsp.c). While such a change is pending, its shift (rf_dl) widens the ranges below.
    double Sc_; int32_t Ct_; int rf_pend, nar; double rf_dl;
    for (;;) {
        const int s0 = __atomic_load_n(&d->rf_seq, __ATOMIC_ACQUIRE);
        if (s0 & 1) continue;
        Sc_ = d->Sc; Ct_ = d->Ct; nar = d->narrow;
        rf_pend = __atomic_load_n(&d->rf_gen, __ATOMIC_ACQUIRE) != __atomic_load_n(&d->rf_done, __ATOMIC_ACQUIRE);
        rf_dl = rf_pend ? d->rf_dmhz : 0;
        if (__atomic_load_n(&d->rf_seq, __ATOMIC_ACQUIRE) == s0) break;
    }
    if (rf_pend) Ct_ += (int32_t)lrint(0.5 * rf_dl / d->unit_mhz);       // (the coarse window halfway)
    {   // (ARDSP_NPROFILE=0: the narrow filter's samples decoded as the wide filter's - the prototype's picture, for A/B)
        static int np = -1; if (np < 0) np = getenv("ARDSP_NPROFILE") ? atoi(getenv("ARDSP_NPROFILE")) != 0 : 1;
        nar = nar && np;
    }
    pl->narrow = nar;
    pl->nl = nl; pl->t0 = t0; pl->Ct = rc == 46 ? Ct_ : (int32_t)lrint(Ct_ * (rc / 46.0)); pl->vsmooth = d->vsmooth;   // (Ct: per 46-cycle step)
    pl->g = (float)d->g; pl->edgedir = d->edgedir;
    pl->qa = d->iqbal ? (int)lrintf(4096.0f * d->iq_a) : 0; pl->qb = d->iqbal ? (int)lrintf(4096.0f * d->iq_b) : 0;
    pl->lev_ok = d->lev_init && d->lev_good >= 60 && d->g > 0.8;
    {   // reception experiments: while the signal is weak (v3_rx_weak(): video SNR below ARDSP_RXCN dB)
        v3_rx_init();
        const int wk = d->weak_assist, weak = v3_rx_weak(d);
        d->lowsnr_now = weak;                                      // (the tracker's part, the stronger noise filter, follows it)
        pl->cr = v3_cr >= 0 ? v3_cr : 3;                          // (click repair: on while weak, assist or not)
        if (v3_cr < 0 && d->ws_cr == 0) pl->cr = wk;               // (the menu's Click repair OFF: the older rule, assist only)
        {   // (the narrow filter's picture: from a lower C/N on. make rxbench --recs ntsc-n1,ntsc-n2, 2026-12-04: CR=3 costs
            // 0.5 dB of PSNR at 12 dB of C/N and 0.2 at 10, gains from 8 down: +4 .. +10 points of lines kept at 6 - 4 dB.
            // ARDSP_NCR_CN: below this estimated C/N, 10.5 dB, the plan's envelope-ripple estimate)
            static float ncr_rip = -1;
            if (ncr_rip < 0) ncr_rip = (float)pow(10.0, -((getenv("ARDSP_NCR_CN") ? atof(getenv("ARDSP_NCR_CN")) : 10.5) + 3.0) / 20.0);
            if (nar && v3_cr < 0 && d->ws_cr != 0 && !(d->ripple > ncr_rip)) pl->cr = 0;
        }
        const int l5on = v3_l5low_env ? v3_l5low_on : wk;
        pl->lowcn = (pl->cr || v3_ci || l5on || d->nrauto || wk) && weak; pl->amp2 = d->amp * d->amp;
        pl->l5x = l5on && pl->lowcn; d->weak_active = pl->lowcn;
        {   // narrow filter (ARDSP_NLUMA): its luma filter, 0 = the usual one, 1 = the weak-signal assist's softer one always
            // (default), 2 = that one while weak. make rxbench on the narrow recordings (ntsc-n1, ntsc-n2), 2026-12-03:
            // +0.4 .. +1.2 dB of luma PSNR from 12 down to 3 dB of C/N, lines and lock as with the usual filter; against
            // the wide filter's picture of the same scene the luma error drops 9 - 14 % (clean, 10 and 7 dB).
            static int nl5 = -1; if (nl5 < 0) nl5 = getenv("ARDSP_NLUMA") ? atoi(getenv("ARDSP_NLUMA")) : 1;
            if (nar && (nl5 == 1 || (nl5 == 2 && weak))) pl->l5x = 1;
        }
    }
    { float t = d->ampgate * d->amp * 16.0f; pl->a2thr = (int32_t)(t * t); }
    { float t = d->recgate * d->amp * 16.0f; pl->a2rec = (int32_t)(t * t); }
    pl->f_lo = (float)(Sc_ - d->r_lo * d->g); pl->f_hi = (float)(Sc_ + d->r_hi * d->g);
    {   // colour subcarrier: cycles per native sample as a 32-bit phase step; gain lost by a step that averages
        // k native samples (Dirichlet kernel), compensated when it is not too deep
        double x = (d->pal ? 4.43361875 : 3.579545) / 22.4;
        pl->chroma = d->colour; pl->kn = (uint32_t)(x * 4294967296.0);
        pl->palimg = d->pal && !d->legacy && (d->palcol & 4);      // (v3_palimg; LEGACY keeps 0.1.0's chroma)
        for (int k = 0; k < 8; k++) {
            double dk = k >= 1 ? sin(M_PI * x * k) / (k * sin(M_PI * x)) : 0;
            pl->gk[k] = dk > 0.3 ? (float)(1.0 / dk) : 0;
        }
    }
    {   // unwrap helpers, in angle units: `over` = height of the top band that can be wrapped over-white (from just
        // above the sync tip to the window top), `bright` = distance from the window bottom to mid grey
        double u = d->unit_mhz, g = d->g > 0.5 ? d->g : 1.8;
        double tip_top = d->lev_init ? Sc_ + 0.35 * g : 1e9;                     // no sync levels yet: feature off
        double top = Ct_ * u + V3_FR_MHZ / 2, bot = Ct_ * u - V3_FR_MHZ / 2;
        double mid = d->lev_init ? Sc_ - g - 1.25 * g : -1e9;                    // 50 IRE
        pl->over = top > tip_top ? (int32_t)((top - tip_top) / u) : 0;
        pl->bright = mid > bot ? (int32_t)((mid - bot) / u) : 0;
        if (rc != 46) { pl->over = (int32_t)lrint(pl->over * (rc / 46.0)); pl->bright = (int32_t)lrint(pl->bright * (rc / 46.0)); }
    }
    pl->dI = d->dc_off ? 0 : (int)lrintf(16.0f * d->dcx[tb->ant & 1][0]); pl->dQ = d->dc_off ? 0 : (int)lrintf(16.0f * d->dcx[tb->ant & 1][1]);
    pl->perline = tb->perline;
    for (int c = 0; c < 2; c++) { pl->dIc[c] = d->dc_off ? 0 : (int)lrintf(16.0f * d->dcx[c][0]); pl->dQc[c] = d->dc_off ? 0 : (int)lrintf(16.0f * d->dcx[c][1]); }
    // grid bookkeeping: first step mid time is 23 cycles after t0, the last one 23 before the last sample
    const double step = 400e6 / d->fs, tm1 = 0.5 * rc, tend = (double)(pl->nxt[nl - 1] - t0) - 0.5 * rc;
    // The output grid continues exactly from the frame before. After a hole in the stream (frames lost on the way or
    // dropped because the receiver was behind) the missing stretch is NOT cut out: pl->fill tells the caller how
    // many empty grid samples to put in front of this frame, so that the line and field timing downstream stay
    // right. (Cutting it out shifted every sync pulse by a fraction of a line: lock lost for no reason.) Only after
    // a very long hole (100 ms) the grid starts afresh.
    double tg = tb->have ? tb->t_next : (double)t0;
    pl->fill = 0;
    {
        const double need = ((double)t0 - tg) / step;
        if (need > 840000.0 || need < -64.0) tg = (double)t0;
        else if (need > 1024.0) { pl->fill = (int)need - 32; tg += (double)pl->fill * step; }
    }
    int m_pre = (int)ceil(((double)t0 + tm1 - tg) / step); if (m_pre < 0) m_pre = 0; if (m_pre > cap) m_pre = cap;
    double tr0 = tg + m_pre * step - (double)t0;
    int m_main = (int)ceil((tend - tr0) / step); if (m_main < 0) m_main = 0; if (m_main > cap - m_pre) m_main = cap - m_pre;
    pl->m_pre = m_pre; pl->m_main = m_main; pl->tr0 = (float)tr0; pl->fstep = (float)step;
    pl->dbg_m = -1;
    if (d->stepdbg > 0 && d->stepdbg >= d->w_n && d->stepdbg < d->w_n + m_pre + m_main) pl->dbg_m = (int)(d->stepdbg - d->w_n);
    // The allowed frequency range is 0.2 MHz short of the 11.2 MHz a two-sample step can tell apart, and two things
    // want room outside the nominal sync tip .. white span: the overshoot of the sync's leading edge (above the
    // tip) and the overshoot of white lettering (below white). They never happen in the same place, so the range
    // sits high around the sync pulses and in the vertical interval, and low in the picture. The tracker's
    // flywheel says where the sync pulses are (to a fraction of a sample once it runs on the sync edge).
    pl->nsz = 0;
    {
        const double G = d->g, span = 5.8 * G < 11.0 ? 5.8 * G : 11.0;
        // Reach of the ranges (field report 2026-11-30; ARDSP_OSDWIN: bit 1 the reach, bit 2 the learned white extent;
        // 3 = both, the default; 0 = as before). The ranges were multiples of G, while the aliases they must keep apart
        // are fixed in MHz (11.2 for two samples, 7.47 for three). With a small deviation (G = 1.19 MHz measured on a
        // BetaFPV VTX, 1.9 on the owner's) the picture's ranges then ended at 178 / 144 IRE although the aliases
        // allowed 320 / 210, and that source's OSD white (175 IRE, up to 190 at the strokes) came out black. Now each
        // range reaches from its black end as far white-ward as its alias allows, and never less far than before (for
        // G of about 1.87 and more nothing changes): two samples 11.2 MHz from 0.2 MHz + 18 IRE above the sync tip,
        // three samples 7.47 MHz from the tip; without zones the same from that range's top (1.1 x 40 IRE above it).
        // Where a three-sample step cannot reach that far with one candidate (G above ~1.45 for an OSD white of 150
        // IRE), the source's own white extent decides: the workers note, on every 32nd stream line, whether the whitest
        // two-sample step outside the sync zones lies beyond 145 / 160 / 175 / 190 IRE (those steps are unique over
        // 11.2 MHz); where one of these is passed on 0.4 % of the lines or more (OSD lettering: 2 % on the BetaFPV
        // source; the owner's three recordings, camera white and OSD: 0.07 % at most), the three-sample ranges reach 30
        // IRE beyond it, at most as far as the two-sample ones. What lies beyond the alias there has two candidates,
        // settled by the neighbours in pass 3b as at the range's other end. Taken back after ~2 s without (20 counts
        // of 2000 lines); forgotten with the levels (lock lost, another channel).
        static int osdwin = -1;
        if (osdwin < 0) osdwin = getenv("ARDSP_OSDWIN") ? atoi(getenv("ARDSP_OSDWIN")) : 3;
        const double P3d = V3_FS_MHZ / 3.0;
        double zb = 5.45 * G, yb = d->k3_lo * G;                                       // picture: how far below Sc
        if (osdwin & 1) { if (11.0 - 0.44 * G > zb) zb = 11.0 - 0.44 * G; if (P3d - 0.01 > yb) yb = P3d - 0.01; }
        double wr = 0;                                                                 // learned reach below Sc (MHz)
        static const float wire[4] = {145, 160, 175, 190};
        pl->wl = NULL;
        for (int j = 0; j < 4; j++) pl->wt[j] = (float)(Sc_ - (1.0 + wire[j] / 40.0) * G);
        if (osdwin & 2) {
            uint32_t c[5]; for (int j = 0; j < 5; j++) c[j] = __atomic_load_n(&d->wl[j], __ATOMIC_RELAXED);
            if (!pl->lev_ok) { d->wl_hit = -1; d->wl_hold = 0; memcpy(d->wl_seen, c, sizeof c); }
            else {
                pl->wl = d->wl;
                const uint32_t n = c[4] - d->wl_seen[4];
                if (n >= 2000) {
                    int hit = -1;
                    for (int j = 0; j < 4; j++) if ((uint64_t)(c[j] - d->wl_seen[j]) * 250u >= n) hit = j;
                    const int was = d->wl_hit;
                    if (hit >= d->wl_hit) { d->wl_hit = hit; d->wl_hold = 0; }
                    else if (++d->wl_hold >= 20) { d->wl_hit = hit; d->wl_hold = 0; }
                    if (d->dbg && d->wl_hit != was)
                        fprintf(stderr, "dbg: white extent %d -> %d IRE (lines beyond 145 / 160 / 175 / 190 IRE: %.2f / %.2f / %.2f / %.2f %% of %u)" NL,
                                was >= 0 ? (int)wire[was] : 0, d->wl_hit >= 0 ? (int)wire[d->wl_hit] : 0, 100.0 * (c[0] - d->wl_seen[0]) / n,
                                100.0 * (c[1] - d->wl_seen[1]) / n, 100.0 * (c[2] - d->wl_seen[2]) / n, 100.0 * (c[3] - d->wl_seen[3]) / n, n);
                    memcpy(d->wl_seen, c, sizeof c);
                }
                if (d->wl_hit >= 0) wr = (1.0 + (wire[d->wl_hit] + 30.0) / 40.0) * G;
            }
        }
        if (wr > yb) yb = wr < zb ? wr : zb;
        pl->zlo[0] = (float)(Sc_ - zb); pl->zhi[0] = pl->zlo[0] + (float)span;            // picture
        pl->zlo[1] = (float)(Sc_ + d->ztop * G - span); pl->zhi[1] = (float)(Sc_ + d->ztop * G); // sync, vertical interval
        // Steps over three or more native samples can only tell frequencies 7.47 MHz (157 IRE) or less apart, so
        // for them the range is cut down to what can really occur at that place. Picture: 4 IRE above the sync
        // tip's level .. 44 IRE over white; only the extremes of edge overshoot (deeper than 13 IRE below blanking
        // against more than 21 IRE over white) are then still two-valued. Around the sync pulse and in the
        // vertical interval: 56 IRE below blanking .. 58 IRE above the tip, which is always single-valued. (The
        // picture's white end reaches further with ARDSP_OSDWIN, above.)
        pl->ylo[0] = (float)(Sc_ - yb); pl->yhi[0] = (float)(Sc_ - d->k3_hi * G);
        {   // OSD lettering (field report 2026-11-29, ARDSP_OSDFIX, 1 = on, the default; 0 = as before): levels for the
            // two-candidate rule in pass 3b. 20 IRE below blanking, and 80 IRE (white side). Only above a C/N of
            // ARDSP_OSDFIX_CN dB (12; the plan's envelope-ripple estimate): far below it, noise dips taken for strokes
            // made more white specks (synthetic, 9 dB estimated: 1.3 -> 1.6 % of the pixels).
            static int osdfix = -1; static float rip_max = 0;
            if (osdfix < 0) {
                osdfix = getenv("ARDSP_OSDFIX") ? atoi(getenv("ARDSP_OSDFIX")) != 0 : 1;
                rip_max = (float)pow(10.0, -((getenv("ARDSP_OSDFIX_CN") ? atof(getenv("ARDSP_OSDFIX_CN")) : 12.0) + 3.0) / 20.0);
            }
            pl->osdfix = osdfix && !(d->ripple > rip_max); pl->osd_b20 = (float)(Sc_ - 0.5 * G); pl->osd_w30 = (float)(Sc_ - 3.0 * G);
        }
        pl->ylo[1] = (float)(Sc_ - (2.4 - d->yup) * G); pl->yhi[1] = (float)(Sc_ + (1.45 + d->yup) * G);
        pl->ylo[2] = pl->f_lo; pl->yhi[2] = pl->f_hi;
        if (osdwin & 1) {   // no zones (one range for all): the same from its top, 1.1 x 40 IRE above the tip
            const double top = d->r_hi * G;
            if (10.8 - top > d->r_lo * G) pl->f_lo = (float)(Sc_ + top + 0.4 - 11.2);
            if (P3d - 0.01 - top > d->r_lo * G) pl->ylo[2] = (float)(Sc_ + top + 0.01 - P3d);
        }
        if (wr > 0) {       // (and the learned white extent, at most as far as its two-sample range)
            const double w2 = wr < Sc_ - pl->f_lo ? wr : Sc_ - pl->f_lo;
            if (Sc_ - w2 < pl->ylo[2]) pl->ylo[2] = (float)(Sc_ - w2);
        }
        // Only with a fresh vertical anchor (its pulses were seen in the last ~15 fields): with a stale one the
        // vertical interval would be taken for picture, its pulses cut off by the picture range and never found again.
        if (pl->lev_ok && !d->nozone && d->state == ST_TRACK && d->pll_fast == 0 && d->pll_age > 400 && d->line_len > 100
            && d->vlock && d->mp_age < 4000) {
            // (pub_*: the tracker's last line start, that line's number in its field, and whether that field is the
            // long one; written together at the end of every line)
            const double ns = d->pub_ls, ll = d->line_len, s0 = (double)d->w_n + pl->fill, s1 = s0 + m_pre + m_main;   // (+ fill: the empty samples the caller puts in front of this frame after a hole)
            const int fl0 = d->pub_fl, base = (d->pal ? 312 : 262), len0 = base + (d->pub_tg & 1), len1 = 2 * base + 1 - len0;
            double k = ceil((s0 - 2 * ll - ns) / ll);
            for (double e = ns + k * ll; e < s1 + ll && pl->nsz < 16; e += ll, k += 1) {
                // number of the line that starts at this edge; fields are alternately len0 and len1 lines long
                int fl = fl0 + (int)k;
                if (fl < 0) fl += len1; else if (fl >= len0) fl -= len0;
                if (fl < 0 || fl >= len0 + 1) continue;                                   // more than a field away: no zone
                const int vbi = fl < 19;                                                  // (the picture runs to the field's last line)
                const double t = tr0 + (e - (s0 + m_pre)) * step;                          // cycles from t0
                pl->zt0[pl->nsz] = (float)(t - d->zlead * 400.0);              // (lead-in: most of the front porch)
                pl->zt1[pl->nsz] = (float)(t + (vbi ? ll * step : 5.6e-6 * 400e6));        // the whole sync pulse
                pl->nsz++;
            }
        }
    }
    if (rf_pend) {
        // A receive filter / LO change is on its way (ardsp_set_rxfilter): this frame's samples may be on either side of
        // it, so every range covers both (each level shifted by rf_dl or not). The two-sample ranges (11.2 MHz) hold the
        // signal either way; the three-sample ones become two-valued where they overlap, settled by the neighbours.
        const float lo_ = (float)(rf_dl < 0 ? rf_dl : 0), hi_ = (float)(rf_dl > 0 ? rf_dl : 0);
        for (int z = 0; z < 3; z++) { pl->ylo[z] += lo_; pl->yhi[z] += hi_; }
        pl->f_hi += hi_; pl->osdfix = 0;
    } else if (nar) {
        // (make rxbench, ntsc-n1 / ntsc-n2 with noise, against the same samples decoded as the wide filter's - the
        // prototype: lines kept +12 .. +22 points at 5 - 6 dB of C/N, fields locked +16 .. +60 points at 4 - 5 dB; a
        // band of 5.5 MHz or none was worse in lines kept.)
        // Narrow receive filter (aa_engine.c): nothing reaches the demodulator from beyond the filter's edges, +-4.35 MHz
        // from the LO (-3 dB at +-4.3; vt is measured from the LO). Each three-sample range is cut to that band (and
        // the sync range moved down into it), so that it is single-valued: the plain phase step, no two candidates,
        // no OSD edge rule (its overshoots are not there: the filter took them).
        static float bh = -1;
        if (bh < 0) bh = getenv("ARDSP_NBAND") ? (float)atof(getenv("ARDSP_NBAND")) : 4.75f;   // (the band's half-width for the ranges, MHz)
        const float P3f = V3_FS_MHZ / 3.0f - 0.01f;
        for (int z = 0; z < 3 && bh > 0; z++) {                       // (ARDSP_NBAND=0: the ranges as in the wide filter)
            if (pl->yhi[z] > bh) pl->yhi[z] = bh;
            if (pl->ylo[z] < -bh) pl->ylo[z] = -bh;
            if (pl->yhi[z] - pl->ylo[z] > P3f) pl->ylo[z] = pl->yhi[z] - P3f;
        }
        static int nosd = -1; if (nosd < 0) nosd = getenv("ARDSP_NOSDFIX") ? atoi(getenv("ARDSP_NOSDFIX")) : 0;   // (1: keep the OSD edge rule)
        if (!nosd) pl->osdfix = 0;
    }
    // Where in the field did the receiver switch off? Broad pulses: with a dark picture the FM transmitter's carrier
    // (AC-coupled: the picture's mean moves it, here 0.78 MHz between the owner's scene and a covered lens) puts the
    // sync tip right on the receiver's notch at its LO (0 MHz; the sync tip is otherwise 0.5 - 0.6 MHz from it). The
    // 27 us broad pulses of the vertical interval then come out at 5 - 7 % of the carrier level, as weak as the
    // hole, 6 - 7 sampled lines each (22 us), and the first of them was taken for the hole: reported at field line 4
    // - 6 (8.6 - 9.6 lines before the parked place) and the real one, 10 lines later, not seen (one hole per 2 ms).
    // The step-length control then walked the real hole through the picture (box 2026-12-03, block_log2.txt: 74 length
    // writes in 53 s with the lens covered against 5 in 80 s open, the picture lost 5 times). So a run inside the broad pulses' lines (2 .. 7 after the start of
    // the pulses, NTSC and PAL) counts only if it lasts nine sampled lines (29 us; holes are 9 - 13 as a rule, broad
    // pulses never more than 7); elsewhere six, as before.
    for (int k = 0; k < d->hole_qk; k++) {
        const int64_t ht = d->hole_qt[k];
        if (ht - d->hole_last <= 800000) continue;
        int valid = 0; float pos = 0;
        const double e = ((double)(ht - t0) - tr0) / step + (double)d->w_n + pl->fill + m_pre;   // grid sample
        if (d->state == ST_TRACK && d->vlock && d->line_len > 100) {
            const double ll = d->line_len;
            const int base = (d->pal ? 312 : 262); int len0 = base + (d->pub_tg & 1), len1 = 2 * base + 1 - len0;
            double p = (e - d->pub_ls) / ll + d->pub_fl;                             // lines from the start of the tracker's field
            for (int it = 0; it < 4 && p >= len0; it++) { p -= len0; const int t = len0; len0 = len1; len1 = t; }
            if (p < 0) p += len1;
            if (p >= 0 && p < base + 1) { pos = (float)p; valid = 1; }
        }
        if (valid && pos >= 2.0f && pos < 7.0f && d->hole_qn[k] < 9) continue;     // broad pulses
        d->hole_last = ht; d->hole_pos = e;
        d->hole_fl = pos; d->hole_valid = valid; d->hole_cnt++;
        if (d->rf_hole_want > 0 && d->hole_cnt == d->rf_hole_want) d->rf_hole_at = (int64_t)e;   // (a filter / LO change taken there)
    }
    d->hole_qk = 0;
    // For line-synchronous capture (stream mode 27): the tracker's last line start as a time on the radio's cycle
    // counter, the line period in cycles and that line's number in its field.
    // (Given as soon as lines are being tracked at all, also while the loop still runs on the template: the radio's
    // pauses sit wherever its last timing left them - after another channel, or a restart, possibly right on the
    // sync edge. Then no edge can be measured, the loop never becomes steady, and with timing only from a steady
    // loop the pauses stayed there for good: "no sync edge" for ever, one start in ten. The template finds the
    // line with the edge missing, to a few tenths of a microsecond: enough to move the pauses off it.)
    if (d->state == ST_TRACK && d->line_len > 100) {
        const int steady = d->pll_fast == 0 && d->pll_age > 400;
        d->lt_t = (double)t0 + tr0 + (d->pub_ls - ((double)d->w_n + pl->fill + m_pre)) * step;
        d->lt_per = d->line_len * step; d->lt_fl = steady && d->vlock ? d->pub_fl : -1; d->lt_n++;
    } else d->lt_fl = -2;
    tb->t_next = tg + (m_pre + m_main) * step; tb->have = 1;
    return m_pre + m_main;
}

// NEON paths of the worker's regular passes (aarch64). Each NEON loop has the plain C it replaces next to it, and
// -DARDSP_SCALAR builds that C instead (also what every other machine builds). The NEON loops do the same operations
// per element in the same order as the C, including the multiply-adds gcc fuses there (-ffast-math, aarch64), so the
// two builds give the same bits; tests: AnalogAscention/docs/LATENCY.md, "NEON in the worker".
#if defined(__aarch64__) && !defined(ARDSP_SCALAR)
#define V3_NEON 1
#include <arm_neon.h>
// (-ffast-math lets gcc regroup a chain of multiplications or of additions, also when written with NEON intrinsics -
// vmulq_f32 is a plain `*` to it; only the fused multiply-adds are left alone. V3_KEEP(x) makes x be computed as
// written, so such a chain is evaluated in the order the plain C is compiled to.)
#define V3_KEEP(x) __asm__("" : "+w"(x))
#elif defined(__SSE2__) && !defined(ARDSP_SCALAR)
#include <emmintrin.h>
#endif
#include <stddef.h>

// One grid sample's values into the ring's units (ardsp_smp_t: vt, vv x ARDSP_KV, cu, cv x ARDSP_KC, rounded to nearest
// even, held at the int16 ends), the four at once where the machine has it (NEON: vcvtnq + vqmovn; SSE2: cvtps2dq under
// the default rounding + packssdw), else ardsp_qv / ardsp_qc: the same values (the ring's are never near 2^31 units).
static inline void smp_put4(ardsp_smp_t *restrict o, const float vt, const float vv, const float cu, const float cv) {
#ifdef V3_NEON
    const float32x4_t x = {vt * ARDSP_KV, vv * ARDSP_KV, cu * ARDSP_KC, cv * ARDSP_KC};
    vst1_s16(&o->vt, vqmovn_s32(vcvtnq_s32_f32(x)));
#elif defined(__SSE2__) && !defined(ARDSP_SCALAR)
    const __m128i q = _mm_cvtps_epi32(_mm_setr_ps(vt * ARDSP_KV, vv * ARDSP_KV, cu * ARDSP_KC, cv * ARDSP_KC));
    _mm_storel_epi64((__m128i *)(void *)&o->vt, _mm_packs_epi32(q, q));
#else
    o->vt = ardsp_qv(vt); o->vv = ardsp_qv(vv); o->cu = ardsp_qc(cu); o->cv = ardsp_qc(cv);
#endif
}
// n grid samples from arrays (MHz; flags, counts) into the ring, as smp_put4 each: four samples a time where the machine
// has it (one dependency chain per sample stalls the in-order A55: the values are made first, then put in one pass)
static inline void smp_pack(ardsp_smp_t *restrict o, const float *restrict t, const float *restrict v, const float *restrict u,
                            const float *restrict c, const uint16_t *restrict ok, const uint16_t *restrict pc, const int n) {
    int k = 0;
#ifdef V3_NEON
    for (; k + 4 <= n; k += 4) {
        const int16x4_t T = vqmovn_s32(vcvtnq_s32_f32(vmulq_n_f32(vld1q_f32(t + k), ARDSP_KV))), V = vqmovn_s32(vcvtnq_s32_f32(vmulq_n_f32(vld1q_f32(v + k), ARDSP_KV)));
        const int16x4_t U = vqmovn_s32(vcvtnq_s32_f32(vmulq_n_f32(vld1q_f32(u + k), ARDSP_KC))), C = vqmovn_s32(vcvtnq_s32_f32(vmulq_n_f32(vld1q_f32(c + k), ARDSP_KC)));
        const uint16x4_t O = vld1_u16(ok + k), P = vld1_u16(pc + k);
        uint32x4x3_t w;                                                // ((vt | vv << 16), (cu | cv << 16), (ok | pc << 16)) of four
        w.val[0] = vreinterpretq_u32_s16(vcombine_s16(vzip1_s16(T, V), vzip2_s16(T, V)));
        w.val[1] = vreinterpretq_u32_s16(vcombine_s16(vzip1_s16(U, C), vzip2_s16(U, C)));
        w.val[2] = vreinterpretq_u32_u16(vcombine_u16(vzip1_u16(O, P), vzip2_u16(O, P)));
        vst3q_u32((uint32_t *)(void *)(o + k), w);
    }
#endif
    for (; k < n; k++) { smp_put4(o + k, t[k], v[k], u[k], c[k]); o[k].ok = ok[k]; o[k].pc = pc[k]; }
}

// angle of (x, y) for whole arrays, 1/65536 turn units (the same polynomial as atan2_u), four at a time on ARM
#ifdef V3_NEON
static void v3_angles(const float *restrict y, const float *restrict x, int32_t *restrict out, int n) {
    const float32x4_t c1 = vdupq_n_f32(-0.0464964749f), c2 = vdupq_n_f32(0.15931422f), c3 = vdupq_n_f32(-0.327622764f);
    const float32x4_t hp = vdupq_n_f32(1.57079637f), pi = vdupq_n_f32(3.14159274f), sc = vdupq_n_f32(32768.0f / 3.14159274f);
    const float32x4_t tiny = vdupq_n_f32(1e-30f), zero = vdupq_n_f32(0);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const float32x4_t xx = vld1q_f32(x + i), yy = vld1q_f32(y + i), ax = vabsq_f32(xx), ay = vabsq_f32(yy);
        const float32x4_t q = vdivq_f32(vminq_f32(ax, ay), vaddq_f32(vmaxq_f32(ax, ay), tiny)), s = vmulq_f32(q, q);
        float32x4_t r = vmlaq_f32(c2, c1, s);
        r = vmlaq_f32(c3, r, s);
        r = vmlaq_f32(q, vmulq_f32(r, s), q);
        r = vbslq_f32(vcgtq_f32(ay, ax), vsubq_f32(hp, r), r);
        r = vbslq_f32(vcltq_f32(xx, zero), vsubq_f32(pi, r), r);
        r = vbslq_f32(vcltq_f32(yy, zero), vnegq_f32(r), r);
        vst1q_s32(out + i, vcvtq_s32_f32(vmulq_f32(r, sc)));
    }
    for (; i < n; i++) {
        float xx = x[i], yy = y[i], ax = fabsf(xx), ay = fabsf(yy);
        float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
        float q = mn / (mx + 1e-30f), s = q * q;
        float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * q + q;
        r = ay > ax ? 1.57079637f - r : r;
        r = xx < 0 ? 3.14159274f - r : r;
        r = yy < 0 ? -r : r;
        out[i] = (int32_t)(r * (32768.0f / 3.14159274f));
    }
}
#else
// (the plain C. On aarch64 it gives the NEON function's bits: vmlaq_f32 is a multiply and a separate add, so the groups
// of four are computed without fused multiply-adds here too - the empty asm keeps gcc from fusing or reordering -
// and the last n % 4 as the NEON function's own tail loop. Elsewhere the expression below evaluates in the same order.)
#if defined(__aarch64__)
static inline float v3_nofuse(float x) { __asm__("" : "+w"(x)); return x; }
#endif
static void v3_angles(const float *restrict y, const float *restrict x, int32_t *restrict out, int n) {
    int i = 0;
#if defined(__aarch64__)
    for (const int n4 = n & ~3; i < n4; i++) {
        const float xx = x[i], yy = y[i], ax = fabsf(xx), ay = fabsf(yy);
        const float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
        const float q = mn / (mx + 1e-30f), s = q * q;
        float r = 0.15931422f + v3_nofuse(-0.0464964749f * s);
        r = -0.327622764f + v3_nofuse(r * s);
        r = q + v3_nofuse(v3_nofuse(r * s) * q);
        r = ay > ax ? 1.57079637f - r : r;
        r = xx < 0 ? 3.14159274f - r : r;
        r = yy < 0 ? -r : r;
        out[i] = (int32_t)(r * (32768.0f / 3.14159274f));
    }
#endif
    for (; i < n; i++) {
        float xx = x[i], yy = y[i], ax = fabsf(xx), ay = fabsf(yy);
        float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
        float q = mn / (mx + 1e-30f), s = q * q;
        float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * q + q;
        r = ay > ax ? 1.57079637f - r : r;
        r = xx < 0 ? 3.14159274f - r : r;
        r = yy < 0 ? -r : r;
        out[i] = (int32_t)(r * (32768.0f / 3.14159274f));
    }
}
#endif

#ifdef V3_NEON
// pass 1, one stream line p[1..15] (steps i .. i+14) in the usual case, all fifteen samples at once: the receiver is
// not recovering (rec = 0, the caller checks), no sample repeats the one before it (no frozen tap) and none is below
// the off-time level a2off. The scalar loop's state machine then changes nothing but frun = lowrun = 0 (the caller
// sets those), and per sample it stores what this does: ph = 7 t mod 125, sg, la (weak at either end), stv (1; the
// first as the scalar loop: also by the gap dx), tm, and the phasor products with the sample before (I/Q with the DC
// offsets and the balance, integer arithmetic, exact). Returns 0, having written nothing, when the line is not like that.
// *pi, *pq, *plow: the last sample's I, Q, weak flag, as the scalar loop leaves them (it leaves pv = 1, last = p[15]).
static inline int v3p1_line(const uint16_t *restrict p, const uint16_t last, const int i, float *restrict pre, float *restrict pim,
                            uint8_t *restrict ph, uint8_t *restrict sg, uint8_t *restrict la, uint8_t *restrict stv, float *restrict tm,
                            const int p7, const int segid, const float tl, const float dx, const int pv, const int dI, const int dQ,
                            const int qa, const int qb, const int32_t a2thr, const int32_t a2off, int *pi, int *pq, int *plow,
                            const uint8_t *restrict dinc, const float *restrict tj) {   // (per read period: see the work)
    static const uint16_t first15[8] = {0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0};
    const uint16x8_t x0 = vld1q_u16(p), x1 = vld1q_u16(p + 8);                       // p[0]: the line's stamp
    const uint16x8_t X0 = vextq_u16(x0, x1, 1), X1 = vextq_u16(x1, vdupq_n_u16(0), 1); // lane k: sample k+1 (X1 lane 7: none)
    // a repeat of the sample before (lane 0: of the previous line's last)?
    const uint16x8_t rep = vorrq_u16(vceqq_u16(X0, vextq_u16(vdupq_n_u16(last), X0, 7)),
                                     vandq_u16(vceqq_u16(X1, vextq_u16(X0, X1, 7)), vld1q_u16(first15)));
    if (vmaxvq_u16(rep)) return 0;
    // I and Q: the low and the high byte, times 16, less the offsets; then Q += (qa Q + qb I) >> 12
    const int8x16_t bI = vuzp1q_s8(vreinterpretq_s8_u16(X0), vreinterpretq_s8_u16(X1));
    const int8x16_t bQ = vuzp2q_s8(vreinterpretq_s8_u16(X0), vreinterpretq_s8_u16(X1));
    const int16x8_t hI0 = vmovl_s8(vget_low_s8(bI)), hI1 = vmovl_high_s8(bI), hQ0 = vmovl_s8(vget_low_s8(bQ)), hQ1 = vmovl_high_s8(bQ);
    const int16x4_t hI[4] = {vget_low_s16(hI0), vget_high_s16(hI0), vget_low_s16(hI1), vget_high_s16(hI1)};
    const int16x4_t hQ[4] = {vget_low_s16(hQ0), vget_high_s16(hQ0), vget_low_s16(hQ1), vget_high_s16(hQ1)};
    int32x4_t I[4], Q[4], a2[4];
    uint32x4_t weak = vdupq_n_u32(0), low[4];
    for (int g = 0; g < 4; g++) {
        I[g] = vsubq_s32(vshll_n_s16(hI[g], 4), vdupq_n_s32(dI));
        const int32x4_t q0 = vsubq_s32(vshll_n_s16(hQ[g], 4), vdupq_n_s32(dQ));
        Q[g] = vaddq_s32(q0, vshrq_n_s32(vmlaq_n_s32(vmulq_n_s32(q0, qa), I[g], qb), 12));
        a2[g] = vmlaq_s32(vmulq_s32(I[g], I[g]), Q[g], Q[g]);
        uint32x4_t wk = vcltq_s32(a2[g], vdupq_n_s32(a2off));
        if (g == 3) wk = vsetq_lane_u32(0, wk, 3);                    // (k = 15: not a sample)
        weak = vorrq_u32(weak, wk);
        low[g] = vcltq_s32(a2[g], vdupq_n_s32(a2thr));
    }
    if (vmaxvq_u32(weak)) return 0;
    // the products with the sample before (lane 0: the previous line's last, pi / pq)
    int32x4_t pI = vdupq_n_s32(*pi), pQ = vdupq_n_s32(*pq);
    for (int g = 0; g < 4; g++) {
        const int32x4_t bi = vextq_s32(pI, I[g], 3), bq = vextq_s32(pQ, Q[g], 3);        // the sample before each
        const float32x4_t re = vcvtq_f32_s32(vmlaq_s32(vmulq_s32(Q[g], bq), I[g], bi));   // Q pq + I pi
        const float32x4_t im = vcvtq_f32_s32(vmlsq_s32(vmulq_s32(Q[g], bi), I[g], bq));   // Q pi - I pq
        if (g < 3) { vst1q_f32(pre + 4 * g, re); vst1q_f32(pim + 4 * g, im); }
        else { vst1_f32(pre + 12, vget_low_f32(re)); vst1q_lane_f32(pre + 14, re, 2); vst1_f32(pim + 12, vget_low_f32(im)); vst1q_lane_f32(pim + 14, im, 2); }
        pI = I[g]; pQ = Q[g];
    }
    *pi = vgetq_lane_s32(I[3], 2); *pq = vgetq_lane_s32(Q[3], 2);
    // weak flags as bytes (lane k: sample k+1), at either end of each step
    const uint8x16_t lw = vcombine_u8(vmovn_u16(vcombine_u16(vmovn_u32(low[0]), vmovn_u32(low[1]))),
                                      vmovn_u16(vcombine_u16(vmovn_u32(low[2]), vmovn_u32(low[3]))));
    const uint8x16_t lo1 = vandq_u8(lw, vdupq_n_u8(1));
    uint8_t lt[16]; vst1q_u8(lt, vorrq_u8(lo1, vextq_u8(vdupq_n_u8((uint8_t)*plow), lo1, 15)));
    memcpy(la + i, lt, 15); *plow = vgetq_lane_u8(lo1, 14);
    // read phase of each sample: 7 t mod 125 advances by 7 rc mod 125 a read (46: 7 * 46 = 2 * 125 + 72; dinc[k] = 72 k mod 125)
    const uint8x16_t q = vaddq_u8(vdupq_n_u8((uint8_t)p7), vld1q_u8(dinc));
    uint8_t pt[16]; vst1q_u8(pt, vminq_u8(q, vsubq_u8(q, vdupq_n_u8(125))));               // (mod 125: below 125 it wraps high)
    memcpy(ph + i, pt, 15);
    memset(sg + i, segid, 15);
    stv[i] = (uint8_t)(i > 0 && pv && dx < 260.0f); memset(stv + i + 1, 1, 14);
    // step mid times: the first across the line gap, then (j - 1.5) rc after tl (tj[k]; exact products: as the scalar's fma)
    const float32x4_t vtl = vdupq_n_f32(tl);
    float tt[16];
    for (int g = 0; g < 4; g++) vst1q_f32(tt + 4 * g, vaddq_f32(vtl, vld1q_f32(tj + 4 * g)));
    tt[0] = tl - 0.5f * dx;
    memcpy(tm + i, tt, 15 * sizeof(float));
    return 1;
}
#endif

// pass 5 of ardsp_v3_work, the chroma products of steps [i5, i4); returns i4. Kept out of line on purpose: inside
// that large function its running sums lived on the stack (a reload and a store per step on each, one waiting for
// the other); here they stay in registers.
// PAL: a chroma box with the subcarrier's image taken out. A step's high-passed value is h = Re(C e^(j theta)) for
// the colour C (theta: the reference's phase at the step), so the products of a box of w steps are S = sum h e^(-j theta)
// = (w C + Q C*) / 2, Q = sum e^(-2j theta): besides the colour, its mirror image. NTSC's Q is small (|Q| / w 0.2 -
// 0.3: 2 fsc = 7.16 MHz lands 1.5 MHz from the 8.7 MHz read rate, and the box averages it out); PAL's is not: 2 fsc =
// 8.87 MHz lands 0.17 MHz from the reads (46 cycles: |Q| / w 0.89; 48 cycles 0.5 - 0.66). Each box then measures
// one direction of the colour only, which turns with the reads' phase against the subcarrier: hue and saturation
// beat across the picture and from field to field, the burst's length swung 0.1 .. 0.8 down a field (XL1, X1), and
// the burst loop and the V switch went wrong with it. Solved: C / 2 = (w S - Q S*) / (w^2 - |Q|^2), with |Q| / w
// capped at 0.8 (the noise of the weak direction grows as 1 / (1 - |Q| / w): at C/N 13 dB 0.8 costs 20 % more
// chroma noise than without the correction, 0.9 75 %). Gate as before: the share of the box's energy that the fitted
// tone explains, Re(C S*) / (2 en), 0.5 for a pure tone (= |S|^2 / (w en) without an image).
static inline void v3_palimg(const ardsp_v3scratch_t *sc, const int lo, const int hi, const int w, const float sr, const float si,
                             const float en, float *u, float *v) {
    float qr = sc->qr[W_(hi)] - sc->qr[W_(lo)], qi = sc->qi[W_(hi)] - sc->qi[W_(lo)];
    const float fw = (float)w, q2 = qr * qr + qi * qi, qm = 0.8f * fw;
    if (q2 > qm * qm) { const float k = qm / sqrtf(q2); qr *= k; qi *= k; }
    const float den = fw * fw - (qr * qr + qi * qi);
    const float cr = (fw * sr - (qr * sr + qi * si)) / den, ci = (fw * si - (qi * sr - qr * si)) / den;
    float gate = ((cr * sr + ci * si) / (en + 1e-9f) - 0.2f) * 6.67f;
    gate = gate < 0 ? 0 : gate > 1 ? 1 : gate;
    *u = cr * gate; *v = ci * gate;
}
struct v3cstate { float ar, ai, aw, ae; uint32_t s, sprev; int L5, j5, cprev; int64_t t1; float qr, qi; };
static __attribute__((noinline)) int v3_chroma_products(ardsp_v3scratch_t *sc, const ardsp_v3plan_t *pl, const int *segc,
                                                        struct v3cstate *cs, int i5, const int i4, const int notch, const uint32_t kread) {
    const int rc = pl->rc, thr = 125 - (7 * rc) % 125;             // (read period; k = 3 from this phase on: 53 at 46)
    const float *const f1 = sc->f1; const struct v3step *const st = sc->st; struct v3pre *const pz = sc->pz;
    const uint8_t *const stv = sc->stv, *const ph = sc->ph, *const sg = sc->sg, *const kk = sc->kk;
    uint16_t *const sidx = sc->sidx; const int64_t *const nxt = pl->nxt; const uint32_t kn = pl->kn;
    float ar = cs->ar, ai = cs->ai, aw = cs->aw, ae = cs->ae; uint32_t s = cs->s, sprev = cs->sprev;
    int L5 = cs->L5, j5 = cs->j5, cprev = cs->cprev; int64_t t1 = cs->t1;
    float qr = cs->qr, qi = cs->qi; const int img = pl->palimg; float *const pqr = sc->qr, *const pqi = sc->qi;
    for (; i5 < i4; i5++) {
        const int i = i5, j = j5;
        if (j == 1) t1 = nxt[L5] - 14 * rc;
        const int c = segc[sg[i]];
        if (j == 1 || c != cprev) {
            const int64_t ti = t1 + (int64_t)(j - 1) * rc;
            // native n is taken at t = (125 n - c) / 7: subtract c/125 of a native step
            if (c >= 0) s = (uint32_t)((uint64_t)((7 * ti + c) / 125) * kn) - (uint32_t)((uint64_t)c * kn / 125);
            else s = (uint32_t)(uint64_t)((double)ti * (7.0 / 125.0) * (double)kn);
            cprev = c;
        } else if (c >= 0) { int q = ph[i - 1] + c; if (q >= 125) q -= 125; s += (q >= thr ? 3u : 2u) * kn; }
        else s += kread;
        float g;
        if (stv[i] && (g = pl->gk[kk[i] & 7]) != 0) {
            unsigned ix = (sprev + ((s - sprev) >> 1)) >> 22;
            float hp = (f1[W_(i)] - st[W_(i)].fs3) * g;
            ar += hp * CL[ix]; ai -= hp * CL[(ix - 256) & 1023]; aw += 1; ae += hp * hp;
            if (img) { const unsigned i2 = (2u * ix) & 1023u; qr += CL[i2]; qi -= CL[(i2 - 256u) & 1023u]; }
            if (notch) sidx[i] = (uint16_t)ix;
        } else if (notch) sidx[i] = 0xffff;
        struct v3pre *const z = &pz[W_(i + 1)];
        z->r = ar; z->i = ai; z->w = aw; z->e = ae;
        if (img) { pqr[W_(i + 1)] = qr; pqi[W_(i + 1)] = qi; }
        sprev = s;
        if (++j5 == 16) { j5 = 1; L5++; }
    }
    cs->ar = ar; cs->ai = ai; cs->aw = aw; cs->ae = ae; cs->s = s; cs->sprev = sprev; cs->L5 = L5; cs->j5 = j5; cs->cprev = cprev; cs->t1 = t1; cs->qr = qr; cs->qi = qi;
    return i5;
}

// (the NEON loops below load struct v3step's fs3 fv cu cv as four floats and store ardsp_smp_t's vt vv cu cv as four int16)
_Static_assert(offsetof(struct v3step, fv) == 4 && offsetof(struct v3step, cu) == 8 && offsetof(struct v3step, cv) == 12
               && offsetof(struct v3step, ok) == 16 && sizeof(struct v3step) == 20, "struct v3step layout");
_Static_assert(offsetof(ardsp_smp_t, vv) == 2 && offsetof(ardsp_smp_t, cu) == 4 && offsetof(ardsp_smp_t, cv) == 6 && sizeof(ardsp_smp_t) == 12, "ardsp_smp_t layout");

#ifdef V3_NEON
// pass 3b, the fourteen in-line steps i = b0+1 .. b0+14 of a line in the usual case (the caller checks it): all valid,
// one clock phase c >= 0 for the line, levels known, no ARDSP_KDATA, one zone z for the whole line, and no wrap of
// the f1 ring inside it. Then per step, as the scalar loop: k = 3 exactly when (ph[i-1] + c) mod 125 >= 53,
// kk[i] = k, zn[i] = z and the frequency x - P floor((x - lo) / P) with x = th[i] TOMHZ / k and (P, lo) = (P2, zlo[z])
// or (P3, ylo[z]). gcc computes that as  fl = floor(fma(th, ck, -lo) * iP),  fq = fma(th, ck, -(fl * P))  (x never
// rounded on its own), and so does this. Marks the k = 3 steps with fq + P3 <= yhi[z] + 0.01 in `two` (bit j-1 for
// step j of the line) and returns it.
static inline uint32_t v3p3_inline14(uint8_t *restrict kk, uint8_t *restrict zn, float *restrict f1, const uint8_t *restrict ph,
                                     const int32_t *restrict th, const int b0, const int c, const int z, const float flo,
                                     const float ylo, const float yhi, const float c2, const float c3, const float P2,
                                     const float P3, const float iP2, const float iP3, uint32_t two, const int thr) {
    // k = 3 masks of the fourteen steps (lane k: step b0+1+k, whose earlier read is ph[b0+k]; lanes 14, 15 unused)
    const uint8x16_t q0 = vaddq_u8(vld1q_u8(ph + b0), vdupq_n_u8((uint8_t)c));          // < 250
    const uint8x16_t q = vminq_u8(q0, vsubq_u8(q0, vdupq_n_u8(125)));                    // mod 125 (below 125 the subtraction wraps high)
    const uint8x16_t k3 = vcgeq_u8(q, vdupq_n_u8((uint8_t)thr));   // (53 at 46 cycles a read)
    uint8_t m[16], kt[16];
    vst1q_u8(m, k3); vst1q_u8(kt, vsubq_u8(vdupq_n_u8(2), k3));                          // 2, or 2 - (-1)
    memcpy(kk + b0 + 1, kt, 14); memset(zn + b0 + 1, z, 14);
    const float32x4_t vc2 = vdupq_n_f32(c2), vc3 = vdupq_n_f32(c3), vP2 = vdupq_n_f32(P2), vP3 = vdupq_n_f32(P3);
    const float32x4_t viP2 = vdupq_n_f32(iP2), viP3 = vdupq_n_f32(iP3), vflo = vdupq_n_f32(flo), vylo = vdupq_n_f32(ylo);
    const float32x4_t vtop = vdupq_n_f32(yhi + 0.01f);
    const uint32x4_t bit = {1, 2, 4, 8};
    for (int g = 0; g < 4; g++) {                                     // steps k0 .. k0+3 (the last group overlaps: 10 .. 13)
        const int k0 = g < 3 ? 4 * g : 10;
        uint32_t w; memcpy(&w, m + k0, 4);
        const uint32x4_t k3m = vreinterpretq_u32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vreinterpret_s8_u32(vdup_n_u32(w))))));
        const float32x4_t t = vcvtq_f32_s32(vld1q_s32(th + b0 + 1 + k0));
        const float32x4_t ck = vbslq_f32(k3m, vc3, vc2), P = vbslq_f32(k3m, vP3, vP2), iP = vbslq_f32(k3m, viP3, viP2);
        const float32x4_t lo = vbslq_f32(k3m, vylo, vflo);
        const float32x4_t fl = vrndmq_f32(vmulq_f32(vfmaq_f32(vnegq_f32(lo), t, ck), iP));
        const float32x4_t fq = vfmaq_f32(vnegq_f32(vmulq_f32(fl, P)), t, ck);
        vst1q_f32(f1 + W_(b0 + 1 + k0), fq);
        const uint32x4_t tw = vandq_u32(k3m, vcleq_f32(vaddq_f32(fq, vP3), vtop));
        two |= vaddvq_u32(vandq_u32(tw, bit)) << (k0 + 1);
    }
    return two;
}
// are the fourteen steps from p on all valid?
static inline int v3p3_valid14(const uint8_t *p) {
    static const uint8_t pad[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1};
    return vminvq_u8(vorrq_u8(vld1q_u8(p), vld1q_u8(pad))) != 0;      // (lanes 14, 15: not part of it)
}
#endif

#ifdef V3_NEON
// pass 5, the colour box (ARDSP_VSMOOTH != 0: evaluated at every fourth step and held for four), four evaluations at
// once: those at steps i, i+4, i+8, i+12, each over the box pz[ctr+5] - pz[ctr-4] around ctr = its step + 2. The
// caller makes sure they are all inside the frame (i >= 2, i + 19 <= n) and that st[W_(i)] .. st[W_(i + 15)] do not
// wrap round the ring. The float operations are those gcc makes of the scalar loop's (aarch64, -ffast-math):
//   w = (int)dw,  gate = (fma(sr, sr, si * si) / fma((float)w, en, 1e-9) - 0.2) * 6.67 clamped to [0, 1],
//   u = (inv[w] sr) gate,  v = (inv[w] si) gate   (inv[w] is 1/w rounded, as the division here)   where w >= 4, else 0
static inline void v3p5_box4(struct v3step *restrict st, const struct v3pre *restrict pz, const int i) {
    float32x4_t d[4];                                                 // sr si dw en of each evaluation
    for (int g = 0; g < 4; g++) d[g] = vsubq_f32(vld1q_f32(&pz[W_(i + 4 * g + 7)].r), vld1q_f32(&pz[W_(i + 4 * g - 2)].r));
    const float32x4x2_t t01 = vtrnq_f32(d[0], d[1]), t23 = vtrnq_f32(d[2], d[3]);   // {r0 r1 w0 w1} {i0 i1 e0 e1}, ...
    const float32x4_t sr = vcombine_f32(vget_low_f32(t01.val[0]), vget_low_f32(t23.val[0]));
    const float32x4_t dw = vcombine_f32(vget_high_f32(t01.val[0]), vget_high_f32(t23.val[0]));
    const float32x4_t si = vcombine_f32(vget_low_f32(t01.val[1]), vget_low_f32(t23.val[1]));
    const float32x4_t en = vcombine_f32(vget_high_f32(t01.val[1]), vget_high_f32(t23.val[1]));
    const int32x4_t w = vcvtq_s32_f32(dw);
    const float32x4_t wf = vcvtq_f32_s32(w);
    const uint32x4_t use = vcgeq_s32(w, vdupq_n_s32(4));
    const float32x4_t num = vfmaq_f32(vmulq_f32(si, si), sr, sr), den = vfmaq_f32(vdupq_n_f32(1e-9f), wf, en);
    float32x4_t gate = vmulq_n_f32(vsubq_f32(vdivq_f32(num, den), vdupq_n_f32(0.2f)), 6.67f);
    gate = vmaxnmq_f32(vminnmq_f32(gate, vdupq_n_f32(1.0f)), vdupq_n_f32(0.0f));
    const float32x4_t iw = vdivq_f32(vdupq_n_f32(1.0f), wf);
    float32x4_t ur = vmulq_f32(iw, sr), vr = vmulq_f32(iw, si);
    V3_KEEP(ur); V3_KEEP(vr);                                         // (inv[w] sr first, then the gate)
    const float32x4_t u = vreinterpretq_f32_u32(vandq_u32(use, vreinterpretq_u32_f32(vmulq_f32(ur, gate))));
    const float32x4_t v = vreinterpretq_f32_u32(vandq_u32(use, vreinterpretq_u32_f32(vmulq_f32(vr, gate))));
    // hold: steps i+4g .. i+4g+3 get evaluation g's (u, v)
    const float32x4_t uv01 = vzip1q_f32(u, v), uv23 = vzip2q_f32(u, v);                  // u0 v0 u1 v1 | u2 v2 u3 v3
    const float32x2_t h[4] = {vget_low_f32(uv01), vget_high_f32(uv01), vget_low_f32(uv23), vget_high_f32(uv23)};
    struct v3step *const p = st + W_(i);
    for (int k = 0; k < 16; k++) vst1_f32(&p[k].cu, h[k >> 2]);
}
#endif

// pass 4, one step (the loop body of ardsp_v3_work): tracking path fs3 = mean of three valid steps, video path fv
// (sm: 0 the step itself, 1 [1 2 1] / 4, 2 the five-tap luma filter [a b c b a] where all five are valid).
static inline void v3p4_smooth1(struct v3step *restrict st, const float *restrict f1, const uint8_t *restrict stv, const int i,
                                const int n, const int sm, const float l5a, const float l5b, const float l5c) {
    struct v3step *const p = &st[W_(i)];
    const float fc = f1[W_(i)];
    p->ok = stv[i]; p->cu = p->cv = 0;
    if (stv[i - 1] & stv[i] & stv[i + 1]) {
        float sum = f1[W_(i - 1)] + f1[W_(i + 1)];
        p->fs3 = (sum + fc) * (1.0f / 3.0f);
        if (sm == 2 && i >= 2 && i + 2 < n && (stv[i - 2] & stv[i + 2])) p->fv = l5c * fc + l5b * sum + l5a * (f1[W_(i - 2)] + f1[W_(i + 2)]);
        else p->fv = sm ? 0.25f * sum + 0.5f * fc : fc;
    } else p->fs3 = p->fv = fc;
}
#ifdef V3_NEON
// pass 4 with the five-tap luma filter (sm = 2), steps i .. i+3 at once: v3p4_smooth1 for each. The caller makes sure
// that i >= 2, i + 5 < n and that the window f1[W_(i - 2)] .. f1[W_(i + 5)] does not wrap round the ring. The float
// operations are those gcc makes of v3p4_smooth1's expressions (aarch64, -ffast-math):
//   fs3 = (fc + (f[-1] + f[1])) * (1/3)
//   fv  = fma(l5c, fc, fma(l5b, sum, l5a * (f[-2] + f[2])))     with sum = f[-1] + f[1]   (all five valid)
//   fv  = fma(0.25, sum, 0.5 * fc)                                                       (only the three)
static inline void v3p4_smooth4(struct v3step *restrict st, const float *restrict f1, const uint8_t *restrict stv, const int i,
                                const float l5a, const float l5b, const float l5c) {
    const float *const f = f1 + W_(i - 2);
    const float32x4_t A = vld1q_f32(f), B = vld1q_f32(f + 4);                     // f1[i-2 .. i+1], f1[i+2 .. i+5]
    const float32x4_t fm1 = vextq_f32(A, B, 1), fc = vextq_f32(A, B, 2), fp1 = vextq_f32(A, B, 3);
    float32x4_t sum = vaddq_f32(fm1, fp1);
    V3_KEEP(sum);                                                     // (fc + (f[-1] + f[1]), not regrouped)
    const float32x4_t fs3 = vmulq_n_f32(vaddq_f32(fc, sum), 1.0f / 3.0f);
    const float32x4_t fv5 = vfmaq_n_f32(vfmaq_n_f32(vmulq_n_f32(vaddq_f32(A, B), l5a), sum, l5b), fc, l5c);
    const float32x4_t fv3 = vfmaq_n_f32(vmulq_n_f32(fc, 0.5f), sum, 0.25f);
    // validity, lane k = step i+k: three = stv[i+k-1] & stv[i+k] & stv[i+k+1], five = three & stv[i+k-2] & stv[i+k+2]
    const uint8x8_t b = vld1_u8(stv + i - 2);                                     // stv[i-2 .. i+5]
    const uint8x8_t b3 = vand_u8(vand_u8(vext_u8(b, b, 1), vext_u8(b, b, 2)), vext_u8(b, b, 3));
    const uint8x8_t b5 = vand_u8(vand_u8(b3, b), vext_u8(b, b, 4));
    const uint32x4_t w3 = vmovl_u16(vget_low_u16(vmovl_u8(b3))), w5 = vmovl_u16(vget_low_u16(vmovl_u8(b5)));
    const uint32x4_t m3 = vtstq_u32(w3, w3), m5 = vtstq_u32(w5, w5);
    const float32x4_t ts = vbslq_f32(m3, fs3, fc), tv = vbslq_f32(m5, fv5, vbslq_f32(m3, fv3, fc));
    // store as four struct v3step {fs3, fv, cu = 0, cv = 0, ok = stv}
    const uint64x2_t lo = vreinterpretq_u64_f32(vzip1q_f32(ts, tv)), hi = vreinterpretq_u64_f32(vzip2q_f32(ts, tv)), z = vdupq_n_u64(0);
    struct v3step *const p = st + W_(i);
    vst1q_f32(&p[0].fs3, vreinterpretq_f32_u64(vzip1q_u64(lo, z))); p[0].ok = stv[i];
    vst1q_f32(&p[1].fs3, vreinterpretq_f32_u64(vzip2q_u64(lo, z))); p[1].ok = stv[i + 1];
    vst1q_f32(&p[2].fs3, vreinterpretq_f32_u64(vzip1q_u64(hi, z))); p[2].ok = stv[i + 2];
    vst1q_f32(&p[3].fs3, vreinterpretq_f32_u64(vzip2q_u64(hi, z))); p[3].ok = stv[i + 3];
}
#endif

// pass 6 of ardsp_v3_work: resample the step values (at their mid times tm[]) onto the fixed output grid. Kept out of
// line like the chroma products: inside the large function its cursors and running sums lived on the stack.
struct v3rstate { int m, rk, ri; unsigned pc; };   // output index, grid index, step cursor; count of valid samples
// (ARDSP_STEPDBG: the steps around one output sample)
static __attribute__((noinline, cold)) void v3_stepdump(const ardsp_v3scratch_t *sc, const ardsp_v3plan_t *pl, const int *segc,
                                                         const uint16_t *lines, const int m, const int ri, const int n, const int i4) {
    const uint8_t *const stv = sc->stv, *const ph = sc->ph, *const sg = sc->sg, *const kk = sc->kk, *const zn = sc->zn;
    const int32_t *const th = sc->th; const float *const f1 = sc->f1; const struct v3step *const st = sc->st;
    fprintf(stderr, "step dump around output sample %d (step %d of %d; line %d, sample %d in line); ranges pic %.2f..%.2f k3 %.2f..%.2f" NL, m, ri, n, ri / 15, ri % 15 + 1, pl->zlo[0], pl->zhi[0], pl->ylo[0], pl->yhi[0]);
    for (int q = ri - 12; q <= ri + 6; q++) {
        if (q < 1 || q >= n) continue;
        int qq = ph[q - 1] + (segc[sg[q]] >= 0 ? segc[sg[q]] : 0); if (qq >= 125) qq -= 125;
        const uint16_t x0 = lines[16 * (q / 15) + q % 15 + 1];
        fprintf(stderr, "  step %4d j%2d ok %d k %d q %3d c %3d zone %d la %d | I %4d Q %4d | angle %6d (%.2f turn) | f1 %7.2f%s | fs3 %7.2f fv %7.2f" NL, q, q % 15 + 1, stv[q], kk[q], qq, segc[sg[q]], zn[q], sc->la[q],
                (int8_t)(x0 & 0xff), (int8_t)(x0 >> 8), th[q], th[q] / 65536.0, q > ri - 400 && q <= i4 ? f1[W_(q)] : 0.0f, q == ri ? " <" : "", st[W_(q)].fs3, st[W_(q)].fv);
    }
}
// vt vv cu cv of an output sample: struct v3step's fs3 fv cu cv, each p0 + (p1 - p0) f (gcc fuses that multiply-add
// in the plain C, so the NEON loop does too), then in the ring's units (ardsp_qv, ardsp_qc: x 1024 or 2048, rounded
// to nearest even, held at the int16 ends; vcvtnq + vqmovn the same)
static inline void v3p6_lerp4(ardsp_smp_t *restrict o, const struct v3step *p0, const struct v3step *p1, const float f) {
#ifdef V3_NEON
    const float32x4_t a = vld1q_f32(&p0->fs3), b = vld1q_f32(&p1->fs3), r = vfmaq_n_f32(a, vsubq_f32(b, a), f);
    const float32x4_t kq = {ARDSP_KV, ARDSP_KV, ARDSP_KC, ARDSP_KC};
    vst1_s16(&o->vt, vqmovn_s32(vcvtnq_s32_f32(vmulq_f32(r, kq))));
#else
    smp_put4(o, p0->fs3 + (p1->fs3 - p0->fs3) * f, p0->fv + (p1->fv - p0->fv) * f, p0->cu + (p1->cu - p0->cu) * f, p0->cv + (p1->cv - p0->cv) * f);
#endif
}
// is one of the steps ri-1 .. ri+2 (those inside the frame) filled in across a pause? (hf[] holds 0 or 1)
static inline int v3p6_nearfill(const uint8_t *hf, const int ri, const int n) {
    if (ri >= 1 && ri + 2 < n) { uint32_t w; memcpy(&w, hf + ri - 1, 4); return w != 0; }     // (the usual case: one load)
    return (hf[ri] | hf[ri + 1] | (ri > 0 ? hf[ri - 1] : 0) | (ri + 2 < n ? hf[ri + 2] : 0)) != 0;
}
// output samples from rs->rk on, while step ri + 1 is below lim (lim: the first step not complete yet; INT_MAX
// once the frame is done)
static __attribute__((noinline)) void v3p6_resample(const ardsp_v3scratch_t *sc, const ardsp_v3plan_t *pl, struct v3rstate *rs,
                                                    const int n, const int lim, const int i4, const int *segc, const uint16_t *lines,
                                                    ardsp_smp_t *restrict out) {
    static const ardsp_smp_t none = {0};
    const float *const tm = sc->tm; const struct v3step *const st = sc->st; const uint8_t *const hf = sc->hf;
    const float tr0 = pl->tr0, fstep = pl->fstep; const int m_main = pl->m_main, dbg_m = pl->dbg_m;
    int m = rs->m, rk = rs->rk, ri = rs->ri; unsigned pc = rs->pc;
#ifdef V3_NEON
    // Four output samples at a time, as the scalar loop below does them one by one: grid times, step search,
    // interpolation weights and the time checks for the four at once (1 / dtm by a division only where a step is not
    // the usual 46 cycles: the same value either way), then each sample is stored. Where one of the four would stop
    // the loop, is the debug sample or needs a longer search, the scalar loop takes over from the first of them.
    const float rcy = (float)pl->rc;                               // (the usual step: one read period, 46 cycles or chain B's)
    const float32x4_t v46 = vdupq_n_f32(rcy), vinv46 = vdupq_n_f32(1.0f / rcy), v160 = vdupq_n_f32(160.0f);
    const int32x4_t k0123 = {0, 1, 2, 3};
    while (rk + 4 <= m_main && (dbg_m < m || dbg_m >= m + 4) && ri + 10 < n) {
        const float32x4_t tr = vfmaq_n_f32(vdupq_n_f32(tr0), vcvtq_f32_s32(vaddq_s32(vdupq_n_s32(rk), k0123)), fstep);
        // step search. The scalar `while (tm[ri + 1] <= tr) ri++`, run from one sample to the next (tr increases),
        // ends at ri + the number of steps ri+1, ri+2, ... that pass in a row: counted here over eight (ri + 10 < n:
        // its bound ri + 2 < n cannot stop it inside them)
        const float32x4_t w0 = vld1q_f32(tm + ri + 1), w1 = vld1q_f32(tm + ri + 5);
        uint32x4_t run = vdupq_n_u32(~0u), cnt = vdupq_n_u32(0);
#define V3_PASS(w, l) run = vandq_u32(run, vcleq_f32(vdupq_laneq_f32(w, l), tr)); cnt = vsubq_u32(cnt, run)
        V3_PASS(w0, 0); V3_PASS(w0, 1); V3_PASS(w0, 2); V3_PASS(w0, 3); V3_PASS(w1, 0); V3_PASS(w1, 1); V3_PASS(w1, 2); V3_PASS(w1, 3);
#undef V3_PASS
        if (vmaxvq_u32(cnt) >= 8) break;                           // (eight in a row: maybe more)
        int r[4]; vst1q_s32(r, vaddq_s32(vdupq_n_s32(ri), vreinterpretq_s32_u32(cnt)));
        if (r[3] + 1 >= lim) break;                                // (r[] never decreases)
        const float32x4_t ab01 = vcombine_f32(vld1_f32(tm + r[0]), vld1_f32(tm + r[1]));   // tm[r], tm[r + 1] of each
        const float32x4_t ab23 = vcombine_f32(vld1_f32(tm + r[2]), vld1_f32(tm + r[3]));
        const float32x4_t tm0 = vuzp1q_f32(ab01, ab23), dtm = vsubq_f32(vuzp2q_f32(ab01, ab23), tm0);
        const uint32x4_t is46 = vceqq_f32(dtm, v46);
        const float32x4_t inv = vminvq_u32(is46) ? vinv46 : vbslq_f32(is46, vinv46, vdivq_f32(vdupq_n_f32(1.0f), dtm));
        float f[4]; uint32_t tok[4];
        vst1q_f32(f, vmulq_f32(vsubq_f32(tr, tm0), inv));
        vst1q_u32(tok, vandq_u32(vcltq_f32(dtm, v160), vcgeq_f32(tr, tm0)));
        for (int k = 0; k < 4; k++) {
            const struct v3step *const p0 = &st[W_(r[k])], *const p1 = &st[W_(r[k] + 1)];
            ardsp_smp_t *const o = &out[m + k];
            if (p0->ok & p1->ok && tok[k]) {
                v3p6_lerp4(o, p0, p1, f[k]); pc++;
                o->pc = (uint16_t)pc;
                o->ok = (uint16_t)(v3p6_nearfill(hf, r[k], n) ? 3 : 1);
                if (pl->npb && (pl->ppb[r[k] / 15] | pl->ppb[(r[k] + 1) / 15])) o->ok |= 4;   // (ARDSP_POSTPAUSE)
            } else { *o = none; o->pc = (uint16_t)pc; }
        }
        ri = r[3]; rk += 4; m += 4;
    }
#endif
    for (; rk < m_main; rk++, m++) {
        const float tr = tr0 + (float)rk * fstep;
        while (ri + 2 < n && tm[ri + 1] <= tr) ri++;
        if (ri + 1 >= lim) break;                                  // the step after is not ready yet
        if (m == dbg_m) v3_stepdump(sc, pl, segc, lines, m, ri, n, i4);
        const struct v3step *const p0 = &st[W_(ri)], *const p1 = &st[W_(ri + 1)];
        const float tm0 = tm[ri], dtm = tm[ri + 1] - tm0;
        ardsp_smp_t *const o = &out[m];
        if (p0->ok & p1->ok && dtm < 160.0f && tr >= tm0) {
            const float f = (tr - tm0) * (dtm == (float)pl->rc ? 1.0f / (float)pl->rc : 1.0f / dtm);
            v3p6_lerp4(o, p0, p1, f); pc++;
            o->pc = (uint16_t)pc;
            o->ok = (uint16_t)(v3p6_nearfill(hf, ri, n) ? 3 : 1);   // bit 1: next to a filled-in step
            if (pl->npb && (pl->ppb[ri / 15] | pl->ppb[(ri + 1) / 15])) o->ok |= 4;   // bit 2: a stream line of uncertain timing (ARDSP_POSTPAUSE)
        } else { *o = none; o->pc = (uint16_t)pc; }
    }
    rs->m = m; rs->rk = rk; rs->ri = ri; rs->pc = pc;
}

int ardsp_v3_work(ardsp_v3scratch_t *sc, const ardsp_v3plan_t *pl, const uint16_t *lines, ardsp_smp_t *restrict out) {
    float *const f1 = sc->f1, *const dtx = sc->dtx, *const tm = sc->tm;
    int32_t *const th = sc->th, *const A = sc->A;
    uint8_t *const stv = sc->stv, *const ph = sc->ph, *const sg = sc->sg, *const kk = sc->kk;
    struct v3step *const st = sc->st;
    struct v3pre *const pz = sc->pz;
    const int nl = pl->nl, n = nl * 15;
    const int64_t *nxt = pl->nxt, t0 = pl->t0;
    const int32_t Ct = pl->Ct;
    const int qa = pl->qa, qb = pl->qb; int dI = pl->dI, dQ = pl->dQ;
    if (pl->hold) {                                                // (fade hold: no samples from this frame)
        static const ardsp_smp_t none0 = {0};
        for (int k = 0; k < pl->m_pre + pl->m_main; k++) out[k] = none0;
        return pl->m_pre + pl->m_main;
    }
    if (v3prof_on < 0) v3prof_on = getenv("ARDSP_PROF") != NULL;
    static int env_done;                                           // (the options are read once, not for every frame)
    if (!__atomic_load_n(&env_done, __ATOMIC_ACQUIRE)) {
    if (getenv("ARDSP_HKDBG") && !v3dbg_hk) v3dbg_hk = atoi(getenv("ARDSP_HKDBG"));
    if (getenv("ARDSP_KDATA")) v3_kdata = 1;
    if (getenv("ARDSP_BDBG") && !v3_bdbg) v3_bdbg = atoi(getenv("ARDSP_BDBG"));
    if (getenv("ARDSP_ADBG") && !v3_adbg) v3_adbg = atoi(getenv("ARDSP_ADBG"));
    if (getenv("ARDSP_KDBG")) v3_kdbg = 1;
    if (getenv("ARDSP_HOLEFLAT")) v3_holeflat = (float)atof(getenv("ARDSP_HOLEFLAT"));
    if (getenv("ARDSP_HOLEK")) v3_holek = atoi(getenv("ARDSP_HOLEK"));
    if (getenv("ARDSP_STALLK")) v3_stallk = atoi(getenv("ARDSP_STALLK"));     // 0: a stalled step is a hole (as before)
    if (getenv("ARDSP_NOACQFILL")) v3_noacqfill = 1;
    {   // Luma filter, five taps [a b c b a] over the read steps (8.7 MS/s): unity at DC, a null on the colour
        // subcarrier, and a given gain at 2 MHz (ARDSP_L5, default 0.85). The three-tap [1 2 1] it replaces
        // also nulls the subcarrier region but is 5 dB down at 2 MHz already (-3 dB at 1.6 MHz): lettering and
        // fine detail came out soft. This one is -3 dB at about 2.5 MHz.
        v3_set_l5(getenv("ARDSP_L5") ? atof(getenv("ARDSP_L5")) : 0.85); v3_l5g = (float)(getenv("ARDSP_L5") ? atof(getenv("ARDSP_L5")) : 0.85);
    }
    if (getenv("ARDSP_NOC4")) v3_noc4 = 1;
    if (getenv("ARDSP_SMOOTHC")) v3_smoothc = 1;
    __atomic_store_n(&env_done, 1, __ATOMIC_RELEASE);
    }
    int64_t tp_ = v3prof_on ? prof_ns() : 0;
    const int rc = pl->rc, inc7 = (7 * rc) % 125, thr = 125 - inc7;   // read period; 7 t mod 125 per read; k = 3 from thr (46: 72, 53)
    const float RCY = (float)rc;
#ifdef V3_NEON
    uint8_t dinc[16]; float tjr[16];                               // (pass 1's vector tables for this read period)
    for (int k = 0; k < 16; k++) { dinc[k] = (uint8_t)(k < 15 ? (inc7 * k) % 125 : 0); tjr[k] = k >= 1 && k < 15 ? ((float)k - 0.5f) * RCY : 0; }
#endif
    const float RN = V3_NATIVE_CYC / RCY, TOMHZ = V3_FS_MHZ / 65536.0f;
    const float c2 = TOMHZ / 2.0f, c3 = TOMHZ / 3.0f, cn = TOMHZ * RN, half = 2.5f * RN;
    const int32_t near0 = (int32_t)(0.8f / (400.0f / RCY) * 65536.0f);
    int (*hk)[2][125] = sc->hk;
    memset(sc->hk, 0, sizeof sc->hk);

    // ================================================================ first sweep
    // pass 1: phasor products of consecutive samples (flipped domain: sync tip highest), validity, step mid times
    //   (cycles from t0), read phase 7 t mod 125 and freeze-free stretch of every sample; then the chunk's angles
    // pass 2: coarse mean step angle from three in-line steps, in the absolute window around Ct.
    //   The window [Ct - half turn, Ct + half turn) holds sync tip .. white with ~25 IRE to spare at each end. Edge
    //   overshoot on bright content (OSD strokes) goes below it and would wrap to "above the sync tip": a value in
    //   the top band of the window that follows bright picture is taken one turn lower instead.
    // pass 3a: phase vote. Every in-line step far enough from the LO tells its own k (2 or 3); with the phase of
    //   its earlier read p = 7 t mod 125, k is 3 exactly when (p + c) mod 125 >= 53.
    {
        float *const pre = sc->pre, *const pim = sc->pim;
        int pi = 0, pq = 0, pv = 0, plow = 0; uint16_t last = 0; int havelast = 0, segid = 0, frun = 0;
        const int32_t a2rec = pl->a2rec; int rec = 0, good = 0;
        const int32_t a2off = a2rec / 2; int lowrun = 0;           // (0.2 x the mean amplitude) squared
        if (a2rec > 0) {                                           // the frame may begin inside such a recovery
            int strong = 0;
            for (int j = 1; j <= 12; j++) { const uint16_t x = lines[j]; const int I = 16 * (int8_t)(x & 0xff) - dI; int Q = 16 * (int8_t)(x >> 8) - dQ; Q += (qa * Q + qb * I) >> 12; strong += I * I + Q * Q > a2rec; }
            rec = strong < 5;
        }
        const int32_t a2thr = pl->a2thr; uint8_t *const la = sc->la;
        const int32_t top_band = Ct + 32768 - pl->over, bright = Ct - 32768 + pl->bright;
        int32_t prev = Ct;
        for (int L0 = 0; L0 < nl; L0 += V3_CL) {
            const int L1 = L0 + V3_CL < nl ? L0 + V3_CL : nl, i0 = 15 * L0;
            int i = i0;
            for (int L = L0; L < L1; L++) {
                const uint16_t *p = lines + 16 * L;
                const float tl = (float)(nxt[L] - t0) - 14 * RCY;                      // read time of this line's sample 1
                const float dx = L ? (float)(nxt[L] - nxt[L - 1]) - 14 * RCY : 0;          // from the previous line's last sample
                dtx[L] = dx;
                int p7 = (int)((7 * (nxt[L] - 14 * rc)) % 125); if (p7 < 0) p7 += 125;     // 7 t mod 125 of sample 1
                if (pl->perline) {                                      // per-line chains: this line's chain, its offsets;
                    const int ch = pl->chl[L];                            // the step across a chain change says nothing
                    dI = pl->dIc[ch]; dQ = pl->dQc[ch];
                    if (L > 0 && ch != pl->chl[L - 1]) pv = 0;
                }
#ifdef V3_NEON
                if (!rec && havelast && !(pl->nbad && pl->lbad[L]) && v3p1_line(p, last, i, pre + (i - i0), pim + (i - i0), ph, sg, la, stv, tm, p7, segid, tl, dx, pv,
                                                  dI, dQ, qa, qb, a2thr, a2off, &pi, &pq, &plow, dinc, tjr)) {
                    last = p[15]; pv = 1; frun = 0; lowrun = 0; i += 15; continue;   // (the usual line, at once)
                }
#endif
                for (int j = 1; j < 16; j++, i++) {
                    uint16_t x = p[j];
                    int v = !(havelast && x == last); last = x; havelast = 1;          // an unchanged value = frozen tap
                    ph[i] = (uint8_t)p7; p7 += inc7; if (p7 >= 125) p7 -= 125;         // 7 * 46 = 2 * 125 + 72
                    if (v) frun = 0; else if (++frun == 8 && segid < V3_SEGS - 1) segid++;  // a freeze starts a new stretch
                    sg[i] = (uint8_t)segid;
                    int I = 16 * (int8_t)(x & 0xff) - dI, Q = 16 * (int8_t)(x >> 8) - dQ;
                    Q += (qa * Q + qb * I) >> 12;                                      // I/Q balance (see the plan)
                    pre[i - i0] = (float)(Q * pq + I * pi); pim[i - i0] = (float)(Q * pi - I * pq);
                    {
                        const int32_t a2 = I * I + Q * Q;
                        { const int low = a2 < a2thr; la[i] = (uint8_t)(low | plow); plow = low; }   // a weak sample at either end
                        // After a freeze the receiver comes back with next to no signal for about a line (its gain
                        // ramps up again: amplitude 2-15 against 40-80, for ~600 samples). Those samples change, so
                        // they do not look frozen, but they are noise: one line of garbage in the picture after every
                        // freeze. They count as missing until the amplitude has been back for 16 samples in a row.
                        if (frun >= 8) { rec = 1; good = 0; }
                        // The measurement-step program (the engine's sweep mode) has no freezes: every 42 ms the receiver
                        // switches off for about a line instead (amplitude ~2 for ~350 samples, with a short dip
                        // ~70 samples before and another ~430 after). Six weak samples in a row start the same
                        // recovery, a new stretch for the phase vote, and take back the samples just before.
                        if (a2 < a2off) {
                            if (++lowrun == 6) {
                                rec = 1; good = 0; if (segid < V3_SEGS - 1) segid++;
                                for (int bk = 1; bk <= 8 && i - bk >= 0; bk++) stv[i - bk] = 0;
                            }
                        } else lowrun = 0;
                        if (rec) { if (v && a2 > a2rec) { if (++good >= 16) rec = 0; } else good = 0; v = 0; }
                    }
                    if (j > 1) { stv[i] = (uint8_t)(v & pv); tm[i] = tl + ((float)j - 1.5f) * RCY; }
                    else { stv[i] = (uint8_t)(i > 0 && v && pv && dx < 260.0f); tm[i] = tl - 0.5f * dx; }
                    pi = I; pq = Q; pv = v;
                    if (pl->nbad && pl->lbad[L]) { stv[i] = 0; pv = 0; }               // (ARDSP_LHOLD: a line left out)
                }
            }
            v3_angles(pim, pre, th + i0, i - i0);
            if (v3_ci && pl->lowcn && !pl->perline) {              // (reception experiment: each sample's |z|^2 / the mean's)
                const float ia = pl->amp2 > 1 ? 1.0f / pl->amp2 : 1.0f, oi = dI * (1.0f / 16), oq = dQ * (1.0f / 16);
                for (int L = L0; L < L1; L++) for (int j = 1; j < 16; j++) {
                    const uint16_t x = lines[16 * L + j]; const float I = (float)(int8_t)(x & 0xff) - oi, Q = (float)(int8_t)(x >> 8) - oq;
                    sc->a2s[15 * L + j - 1] = (I * I + Q * Q) * ia;
                }
            }
            V3P(0);
            for (int L = L0; L < L1; L++) {
                int b = 15 * L;
                A[b] = A[b + 1] = A[b + 14] = V3_NONE;                                  // cross-line step and line edges
                for (int k = b + 2; k < b + 14; k++) {
                    if (stv[k - 1] & stv[k] & stv[k + 1]) {
                        int32_t c = th[k] + ((int16_t)(th[k - 1] - th[k]) + (int16_t)(th[k + 1] - th[k])) / 3;
                        c = (int16_t)(c - Ct) + Ct;
                        if (c > top_band && prev < bright) c -= 65536;
                        A[k] = prev = c;
                    } else A[k] = V3_NONE;
                }
            }
            V3P(1);
            for (int L = L0; L < L1; L += 2) {                                          // every other line is plenty
                int b = 15 * L;
                for (int k = b + 2; k < b + 14; k++) {
                    int32_t a = A[k];
                    if (a == V3_NONE || (a <= near0 && a >= -near0)) continue;
                    float t = (float)(a + (int16_t)(th[k] - a));
                    hk[sg[k]][(a > 0) == (t > half * (float)a)][ph[k - 1]]++;
                }
            }
            V3P(2);
        }
    }
    int segc[V3_SEGS];
    for (int s = 0; s < V3_SEGS; s++) {
        int tot = 0, score[125];
        for (int p = 0; p < 125; p++) tot += hk[s][0][p] + hk[s][1][p];
        segc[s] = -1;
        if (tot < 40 && v3_clast >= 0 && !v3_noc4) {
            // Too short a stretch for a free vote (a tap freeze near the end of the frame). But the phase can only be
            // one of four values a quarter of a native sample apart (the receiver restarts its sample clock on a 4x
            // clock), and a long stretch has told which four: the odd lines' steps vote as well, and the best of
            // the four is taken if it is clearly the best. (Otherwise the rest of the frame, two to four picture
            // lines, went through the per-step fallback: a streak of garbage, at the top of nearly every field.)
            for (int L = 1; L < nl; L += 2) {
                const int b = 15 * L;
                if (sg[b + 2] != s && sg[b + 13] != s) continue;
                for (int k = b + 2; k < b + 14; k++) {
                    const int32_t a = A[k];
                    if (sg[k] != s || a == V3_NONE || (a <= near0 && a >= -near0)) continue;
                    const float t = (float)(a + (int16_t)(th[k] - a));
                    hk[s][(a > 0) == (t > half * (float)a)][ph[k - 1]]++; tot++;
                }
            }
            if (tot >= 6) {
                int bc = -1, bs = -1, s2 = -1;
                for (int k4 = 0; k4 < 4; k4++) for (int e = 0; e < 2; e++) {
                    const int c = (v3_clast + (125 * k4) / 4 + e) % 125;
                    int sc_ = 0;
                    for (int p = 0; p < 125; p++) { int q = p + c; if (q >= 125) q -= 125; sc_ += q >= thr ? hk[s][1][p] : hk[s][0][p]; }
                    if (sc_ > bs) { if (bc >= 0 && (c - bc + 125) % 125 > 2 && (bc - c + 125) % 125 > 2) s2 = bs; bs = sc_; bc = c; }
                    else if (sc_ > s2 && (c - bc + 125) % 125 > 2 && (bc - c + 125) % 125 > 2) s2 = sc_;
                }
                if (bs * 100 >= tot * 70 && bs - s2 >= 2 && (bs - s2) * 8 >= tot) segc[s] = bc;
            }
            continue;
        }
        if (tot < 40) continue;
        int sc0 = 0;
        for (int p = 0; p < 125; p++) sc0 += p >= thr ? hk[s][1][p] : hk[s][0][p];
        score[0] = sc0;
        for (int c = 1; c < 125; c++) {
            int pin = (thr - c + 125) % 125, pout = (125 - c) % 125;               // bin entering / leaving the k = 3 zone
            sc0 += hk[s][1][pin] - hk[s][0][pin] + hk[s][0][pout] - hk[s][1][pout];
            score[c] = sc0;
        }
        int best = 0, bv = -1;
        for (int c = 0; c < 125; c++) {
            int v = score[(c + 124) % 125] + score[c] + score[(c + 1) % 125];
            if (v > bv) { bv = v; best = c; }
        }
        // The boundary is exact to one phase unit (measured: the share of k = 3 jumps from 10% to 85% between two
        // neighbouring phases; the remainder is the per-step decision's own error rate). So take the best single
        // value around the smoothed maximum.
        if (!v3_smoothc) {
            const int cm = (best + 124) % 125, cp = (best + 1) % 125;
            if (score[cm] > score[best] && score[cm] >= score[cp]) best = cm;
            else if (score[cp] > score[best]) best = cp;
        }
        if (score[best] * 100 >= tot * 62) { segc[s] = best; if (tot >= 300 && score[best] * 100 >= tot * 75) v3_clast = best; }
        if (v3dbg_hk && segc[s] >= 0 && tot > 800) {                                  // boundary sharpness: k3 share per phase
            static long acc[2][125]; static int nacc; static long accj[15][4][2][125];
            // bright, flat picture only: there the 2-or-3 decision from the data cannot be wrong
            for (int k = 2; k + 1 < n; k++) {
                if (sg[k] != s || k % 15 < 2 || k % 15 > 12) continue;
                const int32_t a = A[k];
                if (a == V3_NONE || A[k - 1] == V3_NONE || A[k + 1] == V3_NONE) continue;
                if (abs(a) < 26000 || abs(A[k - 1] - a) > 1200 || abs(A[k + 1] - a) > 1200) continue;
                const float t = (float)(a + (int16_t)(th[k] - a));
                const int q = (ph[k - 1] + best) % 125;
                acc[(a > 0) == (t > half * (float)a)][q]++;
                accj[k % 15][(k / 15) & 3][(a > 0) == (t > half * (float)a)][q]++;
            }
            if (nacc + 1 == v3dbg_hk && getenv("ARDSP_HKJ")) {
                // per position in the stream line (step ending at sample j+1) and line index mod 4: the phases q at
                // which the step starts to span 3 samples, and where it stops
                for (int lm = 0; lm < 4; lm++) for (int jj = 2; jj <= 12; jj++) for (int q = 0; q < 125; q++)
                    fprintf(stderr, "hkj %d %d %d %ld %ld" NL, lm, jj, q, accj[jj][lm][0][q], accj[jj][lm][1][q]);
            }
            if (++nacc == v3dbg_hk) {
                fprintf(stderr, "hk: share of k=3 decisions by phase q (after %d stretches)" NL, nacc);
                for (int q = 40; q < 66; q++) fprintf(stderr, " q%d:%ld/%ld", q, acc[1][q], acc[0][q] + acc[1][q]);
                fprintf(stderr, NL);
                for (int q = 115; q < 135; q++) fprintf(stderr, " q%d:%ld/%ld", q % 125, acc[1][q % 125], acc[0][q % 125] + acc[1][q % 125]);
                fprintf(stderr, NL);
            }
        }
    }
    V3P(2);

    // ================================================================ second sweep
    // pass 3b: per-step frequency (MHz) = step angle / k.
    //   With the clock phase and the signal levels known, each step is placed directly inside the physically
    //   possible range [lo, hi] = [white - 60 IRE, sync tip + 28 IRE] (10.7 MHz). A step over k native samples is
    //   ambiguous by 22.4 / k MHz: a k = 2 step (11.2 MHz) is therefore unique; a k = 3 step (7.47 MHz) can have
    //   two candidates, settled by the nearest k = 2 neighbour; boundary steps (k = 4..6) follow the step before
    //   them. This follows jumps of any size (white lettering on black), which unwrapping around a local average
    //   cannot. Without phase or levels: the older path, around the coarse value.
    // pass 4: tracking path (mean of three exact steps) and video path (optionally lightly smoothed)
    // pass 5: colour. Subcarrier phase of every sample from its native index (exact when the clock phase is known,
    //   from the read time otherwise); each step's high-passed value times e^(-j phase) at the step's middle; a
    //   9-step box (about 1 us) gives the complex chroma. Its phase reference is absolute time, so the tracker only
    //   has to measure the burst. With no luma smoothing the subcarrier is also subtracted from the video path.
    // pass 6: resample the step values (at their mid times) onto the fixed grid; ps / pc = this block's running sum
    //   and count of the valid vt (the tracker's window means are differences of these)
    uint8_t *const zn = sc->zn;
    const int nsz = pl->nsz; int zc = 0;                           // sync zones (see the plan), cursor
    const float Gp = pl->g; const int edgedir = pl->edgedir;       // 40 IRE in MHz; edge-direction rule for two-valued steps
    const float zlo[3] = {pl->zlo[0], pl->zlo[1], pl->f_lo};
    // (plan values read for every step, as locals: to the compiler a store into one of the byte arrays could change
    // anything behind a pointer, so it read them again after each)
    const float ylo3[3] = {pl->ylo[0], pl->ylo[1], pl->ylo[2]}, yhi3[3] = {pl->yhi[0], pl->yhi[1], pl->yhi[2]};
    float zt0[16], zt1[16]; memcpy(zt0, pl->zt0, sizeof zt0); memcpy(zt1, pl->zt1, sizeof zt1);
    const int lev_ok = pl->lev_ok, kdata = v3_kdata;
    const float P2 = V3_FS_MHZ / 2.0f, P3 = V3_FS_MHZ / 3.0f, iP2 = 2.0f / V3_FS_MHZ, iP3 = 3.0f / V3_FS_MHZ;
    const int sm = pl->vsmooth, chroma = pl->chroma, notch = chroma && sm == 0;
    uint16_t *const sidx = sc->sidx;
    const uint32_t kn = pl->kn, kread = (uint32_t)((double)kn * (7.0 * rc / 125.0));
    static const float inv[10] = {0, 1, 1.0f / 2, 1.0f / 3, 1.0f / 4, 1.0f / 5, 1.0f / 6, 1.0f / 7, 1.0f / 8, 1.0f / 9};
    static const ardsp_smp_t none = {0};
    // progress of the stages (steps below the cursor are done)
    int i4 = 2, i5 = 0, i5b = 0;
    struct v3cstate cs = {0, 0, 0, 0, 0, 0, 0, 1, -2, 0, 0, 0};    // chroma products (pass 5)
    pz[0].r = pz[0].i = pz[0].w = pz[0].e = 0; sc->qr[0] = sc->qi[0] = 0;
    struct v3rstate rs = {0, 0, 1, 0};                          // resampler (pass 6)
    const int l5x = pl->l5x;                                       // (weak-signal assist: softer below the C/N threshold)
    const float *const l5r = pl->rc != 46 ? v3_l5_rc(pl->rc, l5x) : NULL;                       // (another read rate: its own taps)
    const float l5a = l5r ? l5r[0] : l5x ? v3_l5low[0] : v3_l5a, l5b = l5r ? l5r[1] : l5x ? v3_l5low[1] : v3_l5b, l5c = l5r ? l5r[2] : l5x ? v3_l5low[2] : v3_l5c;          // luma filter (pass 4)
    uint32_t *const wl = pl->wl, wlc[4] = {0, 0, 0, 0}; uint32_t wln = 0;   // white-extent statistic (see the plan)
    const float wt0 = pl->wt[0], wt1 = pl->wt[1], wt2 = pl->wt[2], wt3 = pl->wt[3];
    for (; rs.m < pl->m_pre; rs.m++) out[rs.m] = none;
    for (int L0 = 0; L0 < nl; L0 += V3_CL) {
        const int L1 = L0 + V3_CL < nl ? L0 + V3_CL : nl, e = 15 * L1, fin = L1 == nl;
        // ---- pass 3b
        for (int L = L0, i = 15 * L0; L < L1; L++) {
            const int b0 = i; int hole = 0; float hole_x = 0, hole_P = 0; uint32_t two = 0;           // two: steps that may have two candidates (below)
            sc->hf[b0] = 0;
            for (int j = 1; j < 16; j++, i++) {
#ifdef V3_NEON
                // the in-line steps of the line at once (v3p3_inline14), when they all are valid, have one clock phase
                // (sg[] never decreases) and lie in one zone (zone and cursor the same at the first and the last)
                if (j == 2 && lev_ok && !kdata && sg[i] == sg[i + 13] && segc[sg[i]] >= 0 && W_(i) <= V3_WIN - 14 && v3p3_valid14(stv + i)) {
                    int zf = 2, zl = 2, zcl = zc;
                    if (nsz) {
                        const float t = tm[i], tl_ = tm[i + 13];
                        while (zc < nsz && t > zt1[zc]) zc++;           // (what the scalar loop does for step i)
                        zf = zc < nsz && t >= zt0[zc];
                        zcl = zc; while (zcl < nsz && tl_ > zt1[zcl]) zcl++;
                        zl = zcl < nsz && tl_ >= zt0[zcl];
                    }
                    if (zcl == zc && zl == zf) {
                        two = v3p3_inline14(kk, zn, f1, ph, th, b0, segc[sg[i]], zf, zlo[zf], ylo3[zf], yhi3[zf], c2, c3, P2, P3, iP2, iP3, two, thr);
                        i += 14; break;
                    }
                }
#endif
                if (!stv[i]) { kk[i] = 0; f1[W_(i)] = 0; continue; }
                int z = 2;                                             // 0 picture, 1 sync, 2 unknown (one range for all)
                if (nsz) { const float t = tm[i]; while (zc < nsz && t > zt1[zc]) zc++; z = zc < nsz && t >= zt0[zc]; }
                zn[i] = (uint8_t)z;
                const float flo = zlo[z], ylo = ylo3[z];
                int32_t a = A[i];
                if (a == V3_NONE) {                                    // line edge or boundary step: borrow a neighbour's
                    int32_t a1 = i + 1 < n ? A[i + 1] : V3_NONE, a0 = A[i - 1];
                    if (a1 == V3_NONE && i + 2 < n) a1 = A[i + 2];
                    if (a0 == V3_NONE && i >= 2) a0 = A[i - 2];
                    a = a0 != V3_NONE && a1 != V3_NONE ? (a0 + a1) / 2 : a0 != V3_NONE ? a0 : a1;
                }
                const int c = segc[sg[i]];
                const int direct = c >= 0 && lev_ok;
                if (!direct && a == V3_NONE) { stv[i] = 0; kk[i] = 0; f1[W_(i)] = 0; continue; }
#define far (a != V3_NONE && (a > near0 || a < -near0))           /* (only where needed: the usual path does not) */
                float fq;
                if (j > 1) {                                           // in-line step: 46 cycles, k = 2 or 3
                    if (c >= 0) {
                        int q = ph[i - 1] + c; if (q >= 125) q -= 125;
                        int k3 = q >= thr;
                        // (The read timing is exact, see the vote: no read is ever "in between". The data used to
                        // decide for reads within 2/125 of a register update; that decision is wrong for 10-15% of
                        // the steps in detailed picture and made specks. Kept for comparison: ARDSP_KDATA.)
                        if (kdata && far && ((q >= thr - 2 && q <= thr + 2) || q <= 2 || q >= 123)) {
                            float t = (float)(a + (int16_t)(th[i] - a));
                            k3 = (a > 0) == (t > half * (float)a);
                        }
                        kk[i] = (uint8_t)(2 + k3);
                        if (direct) {
                            float x = (float)th[i] * (k3 ? c3 : c2);                          // within +-11.2/k of zero
                            fq = k3 ? x - P3 * floorf((x - ylo) * iP3) : x - P2 * floorf((x - flo) * iP2);
                        } else fq = (float)(a + (int16_t)(th[i] - a)) * (k3 ? c3 : c2);
                    } else {
                        float t = (float)(a + (int16_t)(th[i] - a));
                        if (!far) { fq = t * cn; kk[i] = 0; }
                        else { int k3 = (a > 0) == (t > half * (float)a); fq = t * (k3 ? c3 : c2); kk[i] = (uint8_t)(2 + k3); }
                    }
                } else {                                               // across a line boundary: 51 cycles (k = 2..3) when the
                                                                       // line was in the cache, 78..96 (k = 4..6) when not,
                                                                       // 129+ when the firmware wrote lines back there (hole)
                    float dx = dtx[L], kf0 = dx * (1.0f / V3_NATIVE_CYC), klo = floorf(kf0);
                    if (c >= 0) {
                        int q = ph[i - 1] + c; if (q >= 125) q -= 125;
                        int k = (7 * (int)dx + q) / 125; if (k < 1) k = 1;
                        kk[i] = (uint8_t)(k < 8 ? k : 0);
                        if (k >= v3_holek) { kk[i] = 0; hole = 1; fq = 0; if (direct && k <= v3_stallk) { hole_P = V3_FS_MHZ / (float)k; hole_x = (float)th[i] * (TOMHZ / (float)k); } }                    // too long to tell anything in detailed
                                                                                        // picture (4+ samples): filled below
                        else if (direct) {
                            float P = V3_FS_MHZ / (float)k, x = (float)th[i] * (TOMHZ / (float)k);
                            fq = x - P * floorf((x - (k == 2 ? flo : ylo)) / P);         // (two samples: the full range)
                        } else {
                            int32_t ex = (int32_t)((float)a * dx * (1.0f / RCY));
                            fq = (float)(ex + (int16_t)(th[i] - ex)) / (float)k * TOMHZ;
                        }
                    } else {
                        int32_t ex = (int32_t)((float)a * dx * (1.0f / RCY));
                        float t = (float)(ex + (int16_t)(th[i] - ex));
                        float kf = !far ? kf0 : ((a > 0) == (t > (klo + 0.5f) * RN * (float)a)) ? klo + 1 : klo;
                        fq = t / kf * TOMHZ; kk[i] = 0;
                        if (dx > 105.0f) { hole = 1; fq = 0; }
                    }
                }
                f1[W_(i)] = fq;
                if (kk[i] == 3 && c >= 0 && fq + P3 <= yhi3[z] + 0.01f) two |= 1u << (j - 1);   // (a superset: tested again)
#undef far
            }
            if (!pl->lev_ok) {
                if (v3_noacqfill) continue;
            // A step too long to use (the firmware's write-back pause, or a line that missed the cache): where the
                // picture is flat on both sides, the line between its neighbours; in detail nothing can be said about
                // what was in between, so the samples there are left out and the picture keeps what the field before
                // showed at that spot (a few pixels, at a different place every time).
                if (hole && stv[b0]) {
                    const int hp = b0 > 0 && stv[b0 - 1], hn = b0 + 1 < i && stv[b0 + 1];
                    if (hp && hn && fabsf(f1[W_(b0 - 1)] - f1[W_(b0 + 1)]) < v3_holeflat) { f1[W_(b0)] = 0.5f * (f1[W_(b0 - 1)] + f1[W_(b0 + 1)]); sc->hf[b0] = 1; }
                    else if (hp && hn && !pl->lev_ok) { f1[W_(b0)] = 0.5f * (f1[W_(b0 - 1)] + f1[W_(b0 + 1)]); sc->hf[b0] = 1; }   // (while acquiring: always)
                    else stv[b0] = 0;
                }
                continue;
            }
            // second look at this line: steps with more than one candidate in range. A step's true value lies
            // between its neighbours' values or just outside (an edge, with some overshoot), so the candidate is
            // judged by its distance to the interval [step before, next unambiguous (k = 2) step after]. Judged
            // against the step before alone, a jump of more than half the spacing (3.7 MHz = 80 IRE: black to
            // white lettering) took the wrong one: a black dash at the start of a white stroke.
            for (uint32_t mk = two; mk; mk &= mk - 1) {                                     // (b0: the boundary step, when short)
                const int q = b0 + __builtin_ctz(mk);                                       // (only the steps marked above)
                if (!stv[q] || segc[sg[q]] < 0 || kk[q] != 3) continue;
                const float c0 = f1[W_(q)], alt = c0 + P3;
                if (alt > pl->yhi[zn[q]]) continue;                                         // only one candidate
                float r0 = 0, r1 = 0; int h0 = 0, h1 = 0;
                if (q > b0 && stv[q - 1] && (q > b0 + 1 || (kk[b0] >= 2 && kk[b0] <= 3))) { r0 = f1[W_(q - 1)]; h0 = 1; }   // final: k = 2, or settled
                else if (b0 > 0 && stv[b0 - 1]) { r0 = f1[W_(b0 - 1)]; h0 = 1; }            // the line before's last step
                if (q + 1 < i && stv[q + 1] && kk[q + 1] == 2) { r1 = f1[W_(q + 1)]; h1 = 1; }
                else if (q + 2 < i && stv[q + 1] && stv[q + 2] && kk[q + 2] == 2) { r1 = f1[W_(q + 2)]; h1 = 1; }
                if (!h0 && !h1) continue;
                if (!h0) r0 = r1; else if (!h1) r1 = r0;
                const float lo = r0 < r1 ? r0 : r1, hi = r0 < r1 ? r1 : r0;
                const float d0 = c0 < lo ? lo - c0 : c0 > hi ? c0 - hi : 0, d1 = alt < lo ? lo - alt : alt > hi ? alt - hi : 0;
                // Both outside the interval, on an edge (the step before and the next sure one lie far apart): this is
                // the edge's overshoot, and an overshoot lies beyond the level the edge goes TO. Going by distance
                // alone, the black outline -> white stroke edges of OSD lettering came out even (over white by 31 IRE
                // against beyond black by 23) and noise decided: pieces of the strokes went black ("chopped" digits).
                // OSDFIX (field report 2026-11-29; synthetic OSD at 125 - 160 IRE, deviation 2.0 - 2.2 MHz / 40 IRE:
                // the thin strokes of a high OSD white flickered black): in the picture zone, a candidate 20+ IRE
                // below blanking is only an overshoot next to white; with neither neighbour whiter than 80 IRE nor
                // itself 20+ IRE below blanking, and not on a porch (3.2 us after / 0.8 us before a sync zone, where
                // the sync's own edge strays in), the whiter candidate is kept.
                const int ofx = pl->osdfix && zn[q] == 0;
                if (ofx && alt > pl->osd_b20 && lo > pl->osd_w30 && hi < pl->osd_b20) {
                    const float tq = tm[q]; int porch = 0;
                    for (int k = 0; k < nsz && !porch; k++) porch = (tq >= zt1[k] && tq - zt1[k] < 1280.0f) || (tq <= zt0[k] && zt0[k] - tq < 320.0f);
                    if (!porch) continue;
                }
                if (edgedir && h0 && h1 && d0 > 0 && d1 > 0) {
                    const float dir = r1 - r0;
                    // (OSDFIX, picture zone: the overshoot candidate only when it is at most twice as far as the other)
                    if (dir < -0.8f * Gp && d0 < 1.6f * Gp && (!ofx || d0 <= 2.0f * d1)) continue;                       // towards white: beyond white
                    if (dir > 0.8f * Gp && d1 < 1.6f * Gp && (!ofx || d1 <= 2.0f * d0)) { f1[W_(q)] = alt; continue; }   // towards black: beyond black
                }
                if (d1 < d0) f1[W_(q)] = alt;
            }
            if (v3_adbg) {                                          // carrier amplitude against demodulated frequency
                static double sa[40], sa2[40]; static long na[40], nl_;
                for (int q = b0 + 1; q < i; q++) {
                    if (!stv[q]) continue;
                    const uint16_t x1 = lines[16 * L + (q - b0) + 1];
                    const float I = (float)(int8_t)(x1 & 0xff), Q = (float)(int8_t)(x1 >> 8), am = sqrtf(I * I + Q * Q);
                    int bin = (int)floorf((f1[W_(q)] + 10.0f) * 2.0f); if (bin < 0) bin = 0; if (bin > 39) bin = 39;
                    sa[bin] += am; sa2[bin] += am * am; na[bin]++;
                }
                if (++nl_ == v3_adbg) {
                    fprintf(stderr, "amplitude by frequency (MHz: mean amplitude / sd / share):" NL);
                    long tot = 0; for (int bq = 0; bq < 40; bq++) tot += na[bq];
                    for (int bq = 0; bq < 40; bq++) if (na[bq] > tot / 2000) fprintf(stderr, "  %+5.1f: %5.1f / %4.1f / %4.1f%%" NL, bq * 0.5 - 10.0 + 0.25, sa[bq] / na[bq], sqrt(sa2[bq] / na[bq] - (sa[bq] / na[bq]) * (sa[bq] / na[bq])), 100.0 * na[bq] / tot);
                }
            }
            if (v3_kdbg && segc[sg[b0]] >= 0 && pl->lev_ok) {
                // Constant-frequency stretches (blanking level in the vertical-interval lines): the raw step angle
                // divided by the known frequency is the true number of native samples of each step, whatever the
                // timing model says. "blk line%4 j phase modelk gap turns*1e4 fblank*1e3 linelen"
                const float fb = pl->zhi[1] - 1.45f * (pl->zhi[1] - pl->ylo[1]) / 3.85f - (pl->zhi[1] - pl->ylo[1]) / 3.85f;   // Sc - G
                int run = 0;
                for (int q = b0; q < i; q++) {
                    const float tu = (float)th[q] / 65536.0f, ke = tu * V3_FS_MHZ / fb;
                    if (stv[q] && zn[q] == 1 && ke > 1.6f && ke < 6.6f) run++; else run = 0;
                }
                if (run >= 12) for (int q = b0; q < i; q++) {
                    int qq = (q > 0 ? ph[q - 1] : 0) + segc[sg[q]]; if (qq >= 125) qq -= 125;
                    fprintf(stderr, "blk %d %d %d %d %d %d %d %d" NL, L & 3, q - b0 + 1, qq, kk[q], (int)dtx[L], (int)lrintf((float)th[q] / 65536.0f * 1e4f), (int)lrintf(fb * 1e3f),
                            L + 1 < nl ? (int)(nxt[L + 1] - nxt[L]) : 0);
                }
            }
            if (v3_bdbg && segc[sg[b0]] >= 0) {
                // true number of native samples per step, from flat mid-grey picture (the frequency is known from
                // both neighbours, and small enough that 3 samples do not wrap): "kst line%4 j phase model true"
                for (int q = b0; q + 1 < i; q++) {
                    if (q < 1 || !stv[q] || !stv[q - 1] || !stv[q + 1] || segc[sg[q]] != segc[sg[b0]]) continue;
                    const float fa = f1[W_(q - 1)], fb = f1[W_(q + 1)], fn = 0.5f * (fa + fb);
                    if (fabsf(fa - fb) > 0.2f || fn > -1.8f || fn < -3.6f) continue;
                    const float kt = (float)th[q] / 65536.0f * V3_FS_MHZ / fn;
                    int qq = ph[q - 1] + segc[sg[q]]; if (qq >= 125) qq -= 125;
                    if (kt > 1.5f && kt < 6.6f && fabsf(kt - floorf(kt + 0.5f)) < 0.2f)
                        fprintf(stderr, "kst %d %d %d %d %d %d" NL, L & 3, q - b0 + 1, qq, kk[q], (int)floorf(kt + 0.5f), (int)dtx[L]);
                }
            }
            // then the step across the line boundary. It is long (k = 4..6: candidates only 3.7..5.6 MHz apart);
            // same rule, between the last step of the line before and the first in-line step.
            if (stv[b0] && segc[sg[b0]] >= 0 && kk[b0] >= 4) {
                const int hp = b0 > 0 && stv[b0 - 1], hn = b0 + 1 < i && stv[b0 + 1];
                if (hp || hn) {
                    const float r0 = hp ? f1[W_(b0 - 1)] : f1[W_(b0 + 1)], r1 = hn ? f1[W_(b0 + 1)] : r0;
                    const float lo = r0 < r1 ? r0 : r1, hi = r0 < r1 ? r1 : r0, mid = 0.5f * (lo + hi);
                    const float P = V3_FS_MHZ / (float)kk[b0];
                    float best = f1[W_(b0)], bd = 1e9f;
                    for (float cnd = f1[W_(b0)]; cnd <= pl->yhi[zn[b0]]; cnd += P) {
                        // distance to the interval, then (inside it or equally far) to its middle
                        const float dd = (cnd < lo ? lo - cnd : cnd > hi ? cnd - hi : 0) + 0.01f * fabsf(cnd - mid);
                        if (dd < bd) { bd = dd; best = cnd; }
                    }
                    f1[W_(b0)] = best;
                }
            }
            // A step too long to use (the firmware's write-back pause, or a line that missed the cache): where the
            // picture is flat on both sides, the line between its neighbours; in detail nothing can be said about
            // what was in between, so the samples there are left out and the picture keeps what the field before
            // showed at that spot (a few pixels, at a different place every time).
            // (A filled-in step is marked: what was in the pause is not known - a letter's stroke, 0.3 us wide, fits
            // inside it and both sides then look flat. The picture stage takes the filled value only where it agrees
            // with what the field before showed there; otherwise that pixel keeps the field before.)
            if (hole && stv[b0]) {
                const int hp = b0 > 0 && stv[b0 - 1], hn = b0 + 1 < i && stv[b0 + 1];
                // A short stall (a line that missed the cache: the step spans 4 - 6 native samples instead of 2 - 3) is
                // still a measurement, only with more candidates (22.4 / k MHz apart): the one nearest to the middle of
                // its two neighbours is taken. Marked as filled in when the neighbours are far apart (an edge: the
                // choice is then not safe).
                if (hole_P > 0 && hp && hn) {
                    const float lo_ = f1[W_(b0 - 1)], hi_ = f1[W_(b0 + 1)], mid_ = 0.5f * (lo_ + hi_);
                    f1[W_(b0)] = hole_x + hole_P * floorf((mid_ - hole_x) / hole_P + 0.5f);
                    if (fabsf(lo_ - hi_) > 0.4f * hole_P) sc->hf[b0] = 1;
                } else
                if (hp && hn && fabsf(f1[W_(b0 - 1)] - f1[W_(b0 + 1)]) < v3_holeflat) { f1[W_(b0)] = 0.5f * (f1[W_(b0 - 1)] + f1[W_(b0 + 1)]); sc->hf[b0] = 1; }
                else if (hp && hn && !pl->lev_ok) { f1[W_(b0)] = 0.5f * (f1[W_(b0 - 1)] + f1[W_(b0 + 1)]); sc->hf[b0] = 1; }   // (while acquiring: always)
                else stv[b0] = 0;
            }
            // Carrier dips. The FM signal is wider than the channel filter, so at fast, large picture transitions
            // the filtered carrier's amplitude collapses for a sample and its phase there means nothing (the classic
            // sparkles of an FM receiver with too narrow an IF). A step with such a sample at either end is replaced
            // by the line between its nearest good neighbours.
            if (pl->a2thr > 0) {
                const uint8_t *const la = sc->la;
                for (int q = b0; q < i; q++) {
                    if (!la[q] || !stv[q]) continue;
                    int p = q - 1, nx = q + 1;
                    while (p >= b0 - 1 && p >= 0 && p > q - 4 && (la[p] || !stv[p])) p--;
                    while (nx < i && nx < q + 4 && (la[nx] || !stv[nx])) nx++;
                    const int hp = p >= 0 && p >= b0 - 1 && p > q - 4 && stv[p] && !(la[p] && p >= b0), hn = nx < i && nx < q + 4;
                    if (hp && hn) f1[W_(q)] = f1[W_(p)] + (f1[W_(nx)] - f1[W_(p)]) * (float)(q - p) / (float)(nx - p);
                    else if (hp) f1[W_(q)] = f1[W_(p)];
                    else if (hn) f1[W_(q)] = f1[W_(nx)];
                }
            }
            // Reception experiments (research/reception), only below the C/N threshold. Near the FM threshold a noise
            // spike turns a step's phase by more than the range allows and the step lands one alias (22.4 / k MHz) away:
            // the discrete form of the FM "click" (a 2 pi phase slip). Where both neighbours agree and the step's alias
            // towards them is much closer than the step itself, the alias is taken (ARDSP_CR). An outlier that is not an
            // alias but whose carrier was weak (both samples' harmonic |z|^2 below ARDSP_CI_W of the mean) takes the
            // neighbours' mean (ARDSP_CI). Neither changes a step whose neighbours disagree (an edge, a stroke).
            if (pl->lowcn && pl->cr >= 3) {
                // ARDSP_CR=3: the alias nearest to what the neighbours say. The click of an FM discriminator near its
                // threshold: one sample's noise turns its phase by about a turn against the next, and the step lands one
                // alias (22.4 / k MHz) away - anywhere in the range, not only near its ends (rxbench at 6 dB of C/N: 1.4 % of
                // the three-sample steps, 0.4 % of the two-sample ones; their neighbours agree within a quarter alias for
                // only 37 % of them, so CR=1 repairs few). Here a step more than ARDSP_CR_BIG of an alias from the median
                // of the up to four steps around it (two before, already repaired, two after in this line) takes the alias
                // nearest that median when it lies within ARDSP_CR_NEAR (0.4) of an alias of it. An edge has the median
                // between its two sides, a stroke of lettering the median of its outline: neither is an alias away.
                // (Cost: a step within ARDSP_CR_BIG of every one of those steps is within it of their median too and is
                // passed without the sort - nearly all of them: the rest about 2 ns a step on the host.)
                const float bg2 = v3_cr_big * P2, bg3 = v3_cr_big * P3;
                for (int q = b0 + 1; q < i; q++) {
                    if (!stv[q] || kk[q] < 2 || kk[q] > 3) continue;
                    float v[4]; int nv = 0;
                    if (q - 2 >= 0 && stv[q - 2]) v[nv++] = f1[W_(q - 2)];
                    if (stv[q - 1]) v[nv++] = f1[W_(q - 1)];
                    if (q + 1 < i && stv[q + 1]) v[nv++] = f1[W_(q + 1)];
                    if (q + 2 < i && stv[q + 2]) v[nv++] = f1[W_(q + 2)];
                    if (nv < 2) continue;
                    {   const float x = f1[W_(q)], bg = kk[q] == 2 ? bg2 : bg3; int far = 0;
                        for (int a_ = 0; a_ < nv; a_++) far |= fabsf(x - v[a_]) > bg;
                        if (!far) continue; }
                    for (int a_ = 1; a_ < nv; a_++) { const float t = v[a_]; int b_ = a_ - 1; while (b_ >= 0 && v[b_] > t) { v[b_ + 1] = v[b_]; b_--; } v[b_ + 1] = t; }
                    const float pr = nv & 1 ? v[nv >> 1] : 0.5f * (v[(nv >> 1) - 1] + v[nv >> 1]);
                    const float P = kk[q] == 2 ? P2 : P3, dv = f1[W_(q)] - pr;
                    if (fabsf(dv) <= v3_cr_big * P) continue;
                    const float alt = f1[W_(q)] - P * floorf(dv / P + 0.5f);
                    if (fabsf(alt - pr) < v3_cr_near * P) f1[W_(q)] = alt;
                }
            }
            if (pl->lowcn && ((pl->cr && pl->cr < 3) || v3_ci)) {
                const float Gq = pl->g > 0.5f ? pl->g : 1.8f;
                for (int q = b0 + 1; q + 1 < i; q++) {
                    if (!(stv[q - 1] & stv[q] & stv[q + 1]) || kk[q] < 2 || kk[q] > 3) continue;
                    const float a = f1[W_(q - 1)], b = f1[W_(q + 1)], r = 0.5f * (a + b), dv = f1[W_(q)] - r, ad = fabsf(dv);
                    const float P = kk[q] == 2 ? P2 : P3, ab = fabsf(a - b);
                    if (pl->cr && pl->cr < 3 && ab < v3_cr_agree * P && ad > v3_cr_big * P) {
                        const float alt = f1[W_(q)] - P * floorf(dv / P + 0.5f);
                        if (fabsf(alt - r) < 0.5f * ad) { f1[W_(q)] = alt; continue; }
                    }
                    // (ARDSP_CR=2: also a pair of steps, both an alias away from the agreeing steps on either side)
                    if (pl->cr == 2 && q + 2 < i && stv[q + 2] && kk[q + 1] >= 2 && kk[q + 1] <= 3) {
                        const float b2 = f1[W_(q + 2)], r2 = 0.5f * (a + b2), P1 = kk[q + 1] == 2 ? P2 : P3;
                        const float d0 = f1[W_(q)] - r2, d1 = f1[W_(q + 1)] - r2;
                        if (fabsf(a - b2) < v3_cr_agree * P && fabsf(d0) > v3_cr_big * P && fabsf(d1) > v3_cr_big * P1 && (d0 > 0) == (d1 > 0)) {
                            const float x0 = f1[W_(q)] - P * floorf(d0 / P + 0.5f), x1 = f1[W_(q + 1)] - P1 * floorf(d1 / P1 + 0.5f);
                            if (fabsf(x0 - r2) < 0.5f * fabsf(d0) && fabsf(x1 - r2) < 0.5f * fabsf(d1)) { f1[W_(q)] = x0; f1[W_(q + 1)] = x1; q++; continue; }
                        }
                    }
                    if (v3_ci && ab < v3_ci_agree * Gq && ad > v3_ci_big * Gq) {
                        const float u0 = sc->a2s[q - 1], u1 = sc->a2s[q], h = 2.0f * u0 * u1 / (u0 + u1 + 1e-6f);
                        if (h < v3_ci_w) f1[W_(q)] = r;
                    }
                }
            }
        }
        if (wl)                                                    // white-extent statistic (see the plan): every 32nd line's
            for (int L = (L0 + 31) & ~31; L < L1; L += 32) {       // whitest two-sample step outside the sync zones
                float mn = 1e30f;
                for (int q = 15 * L + 1; q < 15 * L + 15; q++) if (kk[q] == 2 && zn[q] != 1 && f1[W_(q)] < mn) mn = f1[W_(q)];
                if (mn < 1e29f) { wln++; wlc[0] += mn < wt0; wlc[1] += mn < wt1; wlc[2] += mn < wt2; wlc[3] += mn < wt3; }
            }
        V3P(3);
        // ---- pass 4 (needs the step after)
        if (L0 == 0) {
            st[0].ok = 0; st[0].fs3 = st[0].fv = 0; st[0].cu = st[0].cv = 0;
            st[1].fs3 = st[1].fv = f1[1]; st[1].ok = stv[1]; st[1].cu = st[1].cv = 0;
        }
        for (const int lim = fin ? n - 1 : sm == 2 ? e - 2 : e - 1; i4 < lim; ) {
#ifdef V3_NEON
            if (sm == 2 && i4 >= 2 && i4 + 4 <= lim && i4 + 5 < n && W_(i4 - 2) <= V3_WIN - 8) {   // four at a time
                v3p4_smooth4(st, f1, stv, i4, l5a, l5b, l5c); i4 += 4; continue;
            }
#endif
            v3p4_smooth1(st, f1, stv, i4, n, sm, l5a, l5b, l5c); i4++;
        }
        if (fin) {
            struct v3step *const p = &st[W_(n - 1)];
            p->fs3 = p->fv = f1[W_(n - 1)]; p->ok = stv[n - 1]; p->cu = p->cv = 0;
            i4 = n;
        }
        V3P(4);
        // ---- pass 5
        if (chroma) {
            i5 = v3_chroma_products(sc, pl, segc, &cs, i5, i4, notch, kread);
            const int all = i5 == n;
            if (notch) {
                for (; i5b < n && (all || i5b + 5 <= i5); i5b++) {
                    const int i = i5b;
                    int lo = i - 4 < 0 ? 0 : i - 4, hi = i + 5 > n ? n : i + 5;
                    const struct v3pre *const zl = &pz[W_(lo)], *const zh = &pz[W_(hi)];
                    int w = (int)(zh->w - zl->w);
                    float u = 0, v = 0;
                    if (w >= 4) {
                        float sr = zh->r - zl->r, si = zh->i - zl->i, en = zh->e - zl->e;
                        if (pl->palimg) v3_palimg(sc, lo, hi, w, sr, si, en, &u, &v);   // (PAL: the image taken out)
                        else {
                            float gate = ((sr * sr + si * si) / ((float)w * en + 1e-9f) - 0.2f) * 6.67f;
                            gate = gate < 0 ? 0 : gate > 1 ? 1 : gate;
                            u = sr * inv[w] * gate; v = si * inv[w] * gate;
                        }
                    }
                    st[W_(i)].cu = u; st[W_(i)].cv = v;
                    if (sidx[i] != 0xffff) {
                        unsigned ix = sidx[i];
                        st[W_(i)].fv -= (2.0f / 1.23f) / pl->gk[kk[i] & 7] * (u * CL[ix] - v * CL[(ix - 256) & 1023]);
                    }
                }
            } else {
                // chroma is slow (the box is ~1 us wide): evaluate it at every fourth step and hold
                for (; i5b < n && (all || i5b + 7 <= i5); i5b += 4) {
#ifdef V3_NEON
                    if (!pl->palimg && i5b >= 2 && i5b + 19 <= n && (all || i5b + 19 <= i5) && W_(i5b) <= V3_WIN - 16) {   // four at once (PAL: the plain loop)
                        v3p5_box4(st, pz, i5b); i5b += 12; continue;
                    }
#endif
                    const int i = i5b;
                    int ctr = i + 2 < n ? i + 2 : n - 1;
                    int lo = ctr - 4 < 0 ? 0 : ctr - 4, hi = ctr + 5 > n ? n : ctr + 5;
                    const struct v3pre *const zl = &pz[W_(lo)], *const zh = &pz[W_(hi)];
                    int w = (int)(zh->w - zl->w);
                    float u = 0, v = 0;
                    if (w >= 4) {
                        // Colour only where the high-passed signal really is a subcarrier: |sum|^2 / (w * energy) is
                        // 0.5 for a pure tone at the subcarrier and ~1/w for edges (lettering) and noise.
                        float sr = zh->r - zl->r, si = zh->i - zl->i, en = zh->e - zl->e;
                        if (pl->palimg) v3_palimg(sc, lo, hi, w, sr, si, en, &u, &v);   // (PAL: the image taken out)
                        else {
                            float gate = ((sr * sr + si * si) / ((float)w * en + 1e-9f) - 0.2f) * 6.67f;
                            gate = gate < 0 ? 0 : gate > 1 ? 1 : gate;
                            u = sr * inv[w] * gate; v = si * inv[w] * gate;
                        }
                    }
                    for (int k = i; k < i + 4 && k < n; k++) { st[W_(k)].cu = u; st[W_(k)].cv = v; }
                }
            }
        }
        V3P(5);
        // ---- pass 6
        {
            const int avail = !chroma ? i4 : i5b < n ? i5b : n;        // steps below this are complete
            v3p6_resample(sc, pl, &rs, n, fin && avail == n ? INT_MAX : avail, i4, segc, lines, out);
        }
        V3P(6);
    }
    if (wln) {                                                     // the white-extent statistic, to the plan
        __atomic_fetch_add(&wl[4], wln, __ATOMIC_RELAXED);
        for (int j = 0; j < 4; j++) if (wlc[j]) __atomic_fetch_add(&wl[j], wlc[j], __ATOMIC_RELAXED);
    }
    if (v3prof_on) v3prof_frames++;
    return rs.m;
}

// single-threaded convenience wrapper (file replay)
int ardsp_frame_v3(ardsp_t *d, ardsp_tb3_t *tb, const uint16_t *lines, int nl, uint32_t endstamp, ardsp_smp_t *out, int cap) {
    static ardsp_v3scratch_t *sc; static ardsp_v3plan_t pl;
    if (!sc) sc = ardsp_v3_scratch_new();
    if (!sc || !ardsp_v3_plan(d, tb, lines, nl, endstamp, &pl, cap)) return 0;
    for (int left = pl.fill; left > 0; ) {                         // a hole in the stream: empty samples first
        static ardsp_smp_t empty[4096];
        const int k = left > 4096 ? 4096 : left;
        ardsp_push_block(d, empty, k); left -= k;
    }
    return ardsp_v3_work(sc, &pl, lines, out);
}

