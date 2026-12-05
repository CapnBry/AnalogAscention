// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// ---------------------------------------------------------------- stage 1, DMA wide (filter code 4) on a sample timeline
// Included by frame_dma.inc (the plan and work there call it; nothing of the other paths changes). ARDSP_DMAW=1 selects
// it for the wide DMA stream (the old k vote stays the default until this one is proven); it needs a timeline of the
// reads (the code-4 layer, or the oracle below for tests). Design, measurements: sessions/2026-12-04/dma16/dec/NOTES.md.
//
// The tap at code 4 is a complex stream of exactly 22.4 MS/s (125/7 radio cycles a native sample) behind a +-8.85 MHz
// channel filter. The DMA reads it every 24 cycles (32-44 now and then), so consecutive reads are 1 or 2 native samples
// apart (3 rarely; 8-25 at a block reload); 72 % of the native samples are read. The timeline gives each read its native
// index (records: value, nat, conf; docs/DECODER_INTERFACE.md). Here, per frame:
//   1. each step between two records: its phase advance (atan, turns) and native samples k; the step's frequency on its
//      own alias 22.4 / k MHz, inside the window [wtop - 22.4 / k, wtop) under the sync tip, as v3 and the old DMA-W
//      place theirs (k = 1: 22.4 MHz wide, never wrong; k = 2: 11.2 MHz, the whole picture range at the owner's
//      deviation; k = 3: 7.47 MHz, too narrow, so placed at the alias nearest its neighbours' median); click repair
//      (v3's median rule) at low C/N; a step of 4 or more native samples (a reload) is not used;
//   2. the uniform 22.4 MS/s frequency: each native sample the frequency of the step it lies in (the phase between two
//      reads is a straight line, or with ARDSP_DMAW_CURV a parabola through the neighbouring steps' frequencies); short
//      stretches without a valid step (a reload's 8-25 samples, a click) bridged by a straight line between the
//      frequencies either side and marked filled in: the picture may use them, no measurement does (ok 0 at their
//      grid samples, ok bit 1 near them: the tracker keeps the field before's pixel where the two disagree);
//   3. the output grid (any rate: the tracker's; each grid sample at its fractional native position): luma by a
//      polyphase FIR on the native samples (the standard path's response, NTSC null on 3.58 MHz; PAL the same shape
//      stretched to its 4.43 MHz null), the tracking value a 357 ns box (as v3's three steps), chroma as v3 / DMA: the
//      high pass (native value less its 357 ns box) times the subcarrier on the native time axis, summed over 1 us,
//      with the coherence gate.
// Output: ardsp_smp_t on the grid (int16 in the ring's units), the tracker (stage 2) unchanged.
#define DMAW_NN 8192                                // native samples a frame (4032 reads + pre tail: ~5800), at most
#define DMAW_L 12                                   // luma FIR: taps -L+1 .. L around the native sample below the grid point
#define DMAW_NP 32                                  // its phases (1/32 native sample = 0.56 ns)
#define DMAW_FILL 40                                // longest stretch of native samples bridged
#define DMAW_BR 8                                   // ... and given to the picture (the block change's 5 - 6: dmaw_br)
#define DMAW_NB 256                                 // such stretches listed a frame, at most
#define DMAW_CB 11                                  // chroma box: 2 DMAW_CB + 1 native samples (1.03 us)
#define DMAW_CH 256                                 // native samples a chunk of the output pass
#define DMAW_MG 16                                  // and its margin either side (chroma box, [1 2 1])
#define DMAW_AC 256                                 // records a chunk for the angles (their products stay in L1)
// (working set, the box's A55 has 32 KB of L1 and pays dearly for the rest: per record the frequency (f, 2 bytes), its
// native samples and validity (2 bytes); per native sample the frequency (g, 2) and the run of read samples it ends (rl,
// 2). Frequencies from the step values on are int16 units about the window's centre (wtop - 11.2 MHz; a unit is
// 22.4 / 32768 MHz). Everything else is made where it is used: the tracking box and the chroma products in the output
// pass, per chunk of DMAW_CH native samples. g has 16 zeros in front (the box reaches 4 back from native 0).)
struct dmaw_scratch {
    int16_t f[DMA_MAXS]; uint8_t k[DMA_MAXS], stv[DMA_MAXS], cz[DMA_MAXS]; int16_t k3[DMA_MAXS], an[DMA_MAXS];
    int16_t g[16 + DMAW_NN + 64] __attribute__((aligned(16))); uint16_t rl[16 + DMAW_NN + 64] __attribute__((aligned(16)));
    int32_t bs[DMAW_NB + 1], be[DMAW_NB + 1];
};
static int dmaw_on(void) { static int v = -1; if (v < 0) v = getenv("ARDSP_DMAW") && atoi(getenv("ARDSP_DMAW")) != 0; return v; }
// (ARDSP_DMAW_BR=0: no picture-only grid samples at the block change (dmaw_work), as before)
static int dmaw_br(void) { static int v = -1; if (v < 0) v = !getenv("ARDSP_DMAW_BR") || atoi(getenv("ARDSP_DMAW_BR")) != 0; return v; }
static int dmaw_curv(void) { static int v = -1; if (v < 0) v = getenv("ARDSP_DMAW_CURV") ? atoi(getenv("ARDSP_DMAW_CURV")) : 0; return v; }
// (ARDSP_DMAW_FUSE=0: the work's first passes over the whole frame, as before (dmaw_work); the fused chunks need the steps from
// the gaps (ARDSP_DMAW_KKGAP, the default))
static int dmaw_fuse(void) { static int v = -1; if (v < 0) v = (!getenv("ARDSP_DMAW_FUSE") || atoi(getenv("ARDSP_DMAW_FUSE")) != 0) && (!getenv("ARDSP_DMAW_KKGAP") || atoi(getenv("ARDSP_DMAW_KKGAP")) != 0); return v; }

// ---- the luma filter: polyphase taps h[p][j], j = 0 .. 2L-1 for native samples i0 - L + 1 + j, the grid point at
// i0 + p / NP. The prototype is the target response T(f) (v3's five-tap filter a5, b5, c5 at 8.696 MS/s, its null on the
// subcarrier, to 0.95 of the null's mirror; then down to 0 by a raised cosine over 0.9 MHz; PAL: the same frequency axis
// x 4.434 / 3.580, except on a weak signal (v3's low-C/N taps: pal = 0 here)), as a continuous impulse response (the inverse transform on 2048 points to 11.2 MHz), a Hann window of
// +-L native samples, each phase scaled to 1 at DC. The per-native-sample value is the mean frequency over its 44.6 ns,
// so T is divided by that box's response.
// The work uses the taps in Q14 (hq), each phase's sum exactly 16384 (the rounding's rest on its largest tap).
struct dmaw_fir { float a5, b5, c5; int pal, lm; float cg; float h[DMAW_NP][2 * DMAW_L]; int16_t hq[DMAW_NP][2 * DMAW_L] __attribute__((aligned(16))); };
// (The inner sum's cosine: tn = K / 32 with K = 32 (j - L + 1) - p an integer, so the angle is 2 pi q K / 131072 and
// every cosine is an entry of one quarter-wave table, made once: no trigonometry a tap. The taps are bit-identical to
// the cos() a term of before (tools/firdes_test.c: hq and h for sharpness 0.5 .. 1.2, NTSC and PAL), 8x faster on x86,
// 16x under qemu-aarch64: the first frame's 0.25 s on the A55 was a third of the start-up drops.)
enum { DMAW_CN = 131072 };
static double dmaw_cq[DMAW_CN / 4 + 1];
static void dmaw_cos_init(void) {
    static int done; if (__atomic_load_n(&done, __ATOMIC_ACQUIRE)) return;
    for (int i = 0; i <= DMAW_CN / 4; i++) dmaw_cq[i] = cos(2 * M_PI * i / DMAW_CN);
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
}
static inline double dmaw_cos_i(int64_t i) {               // cos(2 pi i / 131072)
    i %= DMAW_CN; if (i < 0) i += DMAW_CN;
    if (i <= DMAW_CN / 4) return dmaw_cq[i];
    if (i <= DMAW_CN / 2) return -dmaw_cq[DMAW_CN / 2 - i];
    if (i <= 3 * DMAW_CN / 4) return -dmaw_cq[i - DMAW_CN / 2];
    return dmaw_cq[DMAW_CN - i];
}
// ---- picture detail on DMA wide (ardsp_set_dma_detail, first value ARDSP_DMAW_LCOMP; 0 = the design above, unchanged).
// Two limits of mode 0, measured on rxbench's test pattern (sessions/2026-12-05/plans/picture-quality.md):
// - the Hann window of +-12 natives smooths the target by +-1.9 MHz: the subcarrier's null comes out at 0.107 (chroma
//   left in the luma: dot crawl on flat colour), and the band below it falls early;
// - the tracker draws its 720 pixels from the 8.4 MS/s grid by linear interpolation, which loses sinc^2(f / 8.4) on
//   average (0.83 at 2 MHz, 0.64 at 3 MHz): the screen shows less than the Sharpness setting's response.
// Modes (taps only: the same work and CPU):
//   1  least-squares taps (dmaw_design) for the same target, with an exact null at the subcarrier: dot crawl -38 %,
//      2 MHz +8 %, luma noise +0.6 dB;
//   2  as 1, the target divided by sinc^2(f / 8.4) below the null (gain capped at 2) and 0 above it (the five-tap
//      response's inverted lobe at 3.6 - 4.9 MHz, luma detail with its sign turned, left out): the Sharpness setting's
//      response on the screen; 2 MHz +38 %, edge 10-90 % 225 -> 189 ns, luma noise +2 dB; on a weak signal (the
//      plan's v3_rx_weak) mode 1's taps;
//   3  (test) proto-pix's LCOMP: the window design, the target divided by sinc^2 up to 4 MHz, the lobe kept;
//   4  (test) as 2 with the band held at the 2 MHz gain up to ARDSP_DMAW_NF1 (2.3 MHz) before a raised-cosine fall
//      to the null.
// The low-C/N taps (the weak-signal filter) always take mode 0. PAL: frequencies x 4.434 / 3.580.
static double dmaw_l5t(double a5, double b5, double c5, double f) { const double x = 2 * M_PI * f / (400.0 / V3_READ_CYC); return c5 + 2 * b5 * cos(x) + 2 * a5 * cos(2 * x); }
static double dmaw_lshape(int lm, double t, double f, double sc, double fnull, double a5, double b5, double c5) {
    const double fx = f / sc, fg = 8.4;                     // (fg: the tracker's grid, MS/s: FS_OUT, rxfile's 8.4e6)
    if (lm == 3) { const double gx = M_PI * (f < 4.0 ? f : 4.0) / fg, sg = f > 0 ? sin(gx) / gx : 1; return t / (sg * sg); }
    if (fx >= fnull) return 0;
    if (lm == 2) {
        static double f1 = -1; if (f1 < 0) f1 = getenv("ARDSP_DMAW_NF1") ? atof(getenv("ARDSP_DMAW_NF1")) : 2.3;
        const double bx = M_PI * f / 22.4, box = f > 0 ? sin(bx) / bx : 1;   // (t carries 1 / box: keep it)
        const double g2 = dmaw_l5t(a5, b5, c5, 2.0), tl = t * box;
        const double n = fx <= f1 ? 1 : 0.5 * (1 + cos(M_PI * (fx - f1) / (fnull - f1)));
        const double hold = fx >= 2.0 ? g2 * n : tl;
        t = (tl > hold ? tl : hold) / box;
    }
    const double gx = M_PI * f / fg, sg = f > 0 ? sin(gx) / gx : 1, k = 1 / (sg * sg);
    return t * (k < 2 ? k : 2);
}
// (detail modes 1, 2, 4: least squares instead of the window (above). Per phase the taps minimise sum W(f) |box(f) (H(f) - T(f))|^2 over the 2049 points (W 4 in the
// notch region 3.2 - 4.4 MHz x sc) with H(0) = 1 and H(fsc) = 0 exactly (cos and sin parts): a 27 x 27 system, the
// normal matrix Toeplitz in the tap distance, the same for all phases (taps at integer native steps).)
static int dmaw_ls_solve(double *A, double *b, int n) {     // A n x n row-major, b n: A x = b in place (b <- x); partial pivoting
    for (int c = 0; c < n; c++) {
        int pr = c; for (int r = c + 1; r < n; r++) if (fabs(A[r * n + c]) > fabs(A[pr * n + c])) pr = r;
        if (fabs(A[pr * n + c]) < 1e-300) return -1;
        if (pr != c) { for (int k = 0; k < n; k++) { const double t = A[c * n + k]; A[c * n + k] = A[pr * n + k]; A[pr * n + k] = t; } const double t = b[c]; b[c] = b[pr]; b[pr] = t; }
        for (int r = c + 1; r < n; r++) { const double m = A[r * n + c] / A[c * n + c]; if (m == 0) continue; for (int k = c; k < n; k++) A[r * n + k] -= m * A[c * n + k]; b[r] -= m * b[c]; }
    }
    for (int c = n - 1; c >= 0; c--) { double t = b[c]; for (int k = c + 1; k < n; k++) t -= A[c * n + k] * b[k]; b[c] = t / A[c * n + c]; }
    return 0;
}
// ---- detail mode 5: the line comb (ardsp.c trk_luma_comb). Besides the luma, the work puts on the grid (in the comb's
// ring, dmaw_work) the subcarrier band's complex envelope D: the chroma pass's products summed over two blocks
// (8 natives, 357 ns), between the windows linearly; the tracker takes, per pixel, the half difference of D on this
// line and on the comb line before it (NTSC one line, PAL two), where the chroma (the same colour gives the same D against
// the absolute-time reference) cancels and the luma detail around the subcarrier (whose D turns by w H = pi a line,
// 2 pi x 283.75 x 2 for PAL's two) remains, and puts it back on the subcarrier: luma at 2.4 - 5 MHz that the notch
// takes out. The luma taps leave that band to it: their target is the screen's target less what the comb path gives
// (dmaw_cmb_g), so on a still picture both together give the Sharpness setting's response up to the subcarrier and the comb
// path's roll-off above it; where the lines differ the tracker falls back to the notch alone (the taps' exact null and
// little around it: also less chroma left in the luma than modes 0 - 2).
// the comb path's response at f (MHz; fs: the subcarrier) relative to the chroma pass's at fs (gcomp takes out the
// native box and the [1 2 1] there; norm 1: the high pass's gain at fs alone): the native box, the high pass (native less
// the 9-native trapezoid), the [1 2 1], the two-block window, the linear interpolations between the windows (5.6 MS/s)
// and in the tracker (8.4 MS/s)
static double dmaw_cmb_g(double f, double fs, int norm) {
    const double w = 2 * M_PI * f / 22.4, B8 = (2 * (1 + 2 * cos(w) + 2 * cos(2 * w) + 2 * cos(3 * w)) + 2 * cos(4 * w)) / 16, hp = 1 - B8;
    if (norm) return hp;
    const double bx = M_PI * f / 22.4, box = f > 0 ? sin(bx) / bx : 1, c2 = cos(0.5 * w) * cos(0.5 * w);
    const double bs = M_PI * fs / 22.4, boxs = sin(bs) / bs, c2s = cos(M_PI * fs / 22.4) * cos(M_PI * fs / 22.4);
    const double dl = f - fs, ww = fabs(dl) < 1e-9 ? 1 : sin(8 * M_PI * dl / 22.4) / (8 * sin(M_PI * dl / 22.4));
    const double x1 = M_PI * dl / 5.6, s1 = fabs(x1) < 1e-9 ? 1 : sin(x1) / x1, x2 = M_PI * dl / 8.4, s2 = fabs(x2) < 1e-9 ? 1 : sin(x2) / x2;
    return box / boxs * hp * c2 / c2s * ww * s1 * s1 * s2 * s2;
}
// mode 5's tap target at f (the design's units: divided by the native box): the screen's target Q (the five-tap response
// up to 2 MHz, then its 2 MHz gain g2 held to the subcarrier) less g2 times the comb path's (dmaw_cmb_g, 1 at the
// subcarrier), divided by the tracker's interpolation loss sinc^2(f / 8.4) (at most x 2.5); 0 from the subcarrier up
static double dmaw_cmb_t(double f, double sc, double fnull, double box, double a5, double b5, double c5) {
    const double fx = f / sc, fs = fnull * sc;
    if (fx >= fnull) return 0;
    const double g2 = dmaw_l5t(a5, b5, c5, 2.0), Q = fx < 2.0 ? dmaw_l5t(a5, b5, c5, fx) : g2;
    const double Gn = dmaw_cmb_g(f, fs, 0) / dmaw_cmb_g(fs, fs, 1);
    const double gx = M_PI * f / 8.4, sg = f > 0 ? sin(gx) / gx : 1, k = 1 / (sg * sg);
    return (Q - g2 * Gn) / box * (k < 2.5 ? k : 2.5);
}
static void dmaw_design(dmaw_fir_t *F) {
    dmaw_cos_init();
    const double fsr = 400.0 / V3_READ_CYC, sc = F->pal ? 4.43361875 / 3.579545 : 1.0, fnull = 3.579545;
    // (the v3 response is symmetric about fsr / 2 = 4.348; up to 4.0 as the old DMA design, then a taper to 4.9 MHz)
    const double fa = 4.0 * sc, fb = 4.9 * sc;
    const int ls = F->lm == 1 || F->lm == 2 || F->lm == 4 || F->lm == 5, tg = F->lm == 2 ? 1 : F->lm == 3 ? 3 : F->lm == 4 ? 2 : 0;
    F->cg = 0;
    if (F->lm == 5) F->cg = (float)(2.0 * dmaw_l5t(F->a5, F->b5, F->c5, 2.0) / dmaw_cmb_g(fnull * sc, fnull * sc, 1));
    enum { NFq = 2048, N2 = 2 * DMAW_L, NS = 2 * DMAW_L + 3 }; double T[NFq + 1], Wq[NFq + 1];   // (on the stack: two threads may design at once)
    for (int q = 0; q <= NFq; q++) {
        const double f = 11.2 * q / NFq, fx = f / sc, x = 2 * M_PI * fx / fsr;
        double t = F->c5 + 2 * F->b5 * cos(x) + 2 * F->a5 * cos(2 * x);
        if (f > fa) t *= f >= fb ? 0 : 0.5 * (1 + cos(M_PI * (f - fa) / (fb - fa)));
        const double bx = M_PI * f / 22.4, box = f > 0 ? sin(bx) / bx : 1; t /= box;
        if (tg) t = dmaw_lshape(tg, t, f, sc, fnull, F->a5, F->b5, F->c5);
        if (F->lm == 5) t = dmaw_cmb_t(f, sc, fnull, box, F->a5, F->b5, F->c5);
        T[q] = (q == 0 || q == NFq ? 0.5 : 1.0) * t;           // (the trapezoid's end weights in T)
        Wq[q] = (q == 0 || q == NFq ? 0.5 : 1.0) * box * box * (fx >= 3.2 && fx <= 4.4 ? 4.0 : 1.0);
    }
    double R[N2]; if (ls) for (int d_ = 0; d_ < N2; d_++) { double a = 0; int64_t idx = 0; for (int q = 0; q <= NFq; q++, idx += 32 * d_) a += Wq[q] * dmaw_cos_i(idx); R[d_] = a; }
    for (int p = 0; p < DMAW_NP; p++) {
        double s = 0, hh[2 * DMAW_L];
        if (ls) {
            double A[NS * NS], b[NS]; const double wn = 2 * M_PI * fnull * sc / 22.4;
            for (int j = 0; j < N2; j++) {
                const int64_t K = 32 * (j - DMAW_L + 1) - p; const double tn = (double)K / 32;
                double a = 0; int64_t idx = 0;
                for (int q = 0; q <= NFq; q++, idx += K) a += Wq[q] * (q == 0 || q == NFq ? 2.0 : 1.0) * T[q] * dmaw_cos_i(idx);
                b[j] = a;
                for (int k = 0; k < N2; k++) A[j * NS + k] = R[j > k ? j - k : k - j] + (j == k ? 1e-9 * R[0] : 0);
                A[j * NS + N2] = A[N2 * NS + j] = 1; A[j * NS + N2 + 1] = A[(N2 + 1) * NS + j] = cos(wn * tn); A[j * NS + N2 + 2] = A[(N2 + 2) * NS + j] = sin(wn * tn);
            }
            for (int r = N2; r < NS; r++) for (int k = N2; k < NS; k++) A[r * NS + k] = 0;
            b[N2] = 1; b[N2 + 1] = b[N2 + 2] = 0;
            if (dmaw_ls_solve(A, b, NS) == 0) { for (int j = 0; j < N2; j++) { hh[j] = b[j]; s += hh[j]; } }
            else { for (int j = 0; j < N2; j++) hh[j] = j == DMAW_L - 1; s = 1; }
        } else
        for (int j = 0; j < 2 * DMAW_L; j++) {
            const double tn = (double)(j - DMAW_L + 1) - (double)p / DMAW_NP;      // (native samples from the grid point)
            const int64_t K = 32 * (j - DMAW_L + 1) - p;
            double a = 0; int64_t idx = 0;
            for (int q = 0; q <= NFq; q++, idx += K) a += T[q] * dmaw_cos_i(idx);
            const double w = fabs(tn) < DMAW_L ? 0.5 * (1 + cos(M_PI * tn / DMAW_L)) : 0;
            hh[j] = a * w; s += hh[j];
        }
        for (int j = 0; j < 2 * DMAW_L; j++) F->h[p][j] = (float)(hh[j] / s);
        int32_t sq = 0; int jm = 0;
        for (int j = 0; j < 2 * DMAW_L; j++) { F->hq[p][j] = (int16_t)lrint(hh[j] / s * 16384.0); sq += F->hq[p][j]; if (fabs(hh[j]) > fabs(hh[jm])) jm = j; }
        F->hq[p][jm] = (int16_t)(F->hq[p][jm] + 16384 - sq);
    }
}
// (PAL's wide band (to 6.1 MHz) costs luma noise on a weak signal: FM noise grows with f^2; 0.5 dB of PSNR against the
// CPU path at 8 - 15 dB C/N. Below ARDSP_DMAW_PALCN (18 dB, estimated: the ripple) PAL takes NTSC's band, back from
// 2 dB more.)
static int dmaw_weak(const ardsp_t *d) {
    static double on = -1; static int w; if (on < 0) on = getenv("ARDSP_DMAW_PALCN") ? atof(getenv("ARDSP_DMAW_PALCN")) : 18;
    const double cn = d->ripple > 0.002f ? -20.0 * log10((double)d->ripple) - 3.0 : 0;
    if (!w && cn > 0 && cn < on) w = 1; else if (w && cn > on + 2) w = 0;
    return w;
}
// The designed filters, by taps and band. Each is designed into its own memory and then published (a pointer appended
// with release), never changed or freed after: the plan reads them without a lock, and a thread that is not the plan's
// (ardsp_set_sharpness, ardsp_dma_prewarm) may design one at the same time. Two threads designing the same one at
// once both publish it; the first is found. DMAW_FT entries (eight sharpness levels and the low-C/N taps, both bands,
// take 18); past that a design is kept in dmaw_fir_x, the last one only.
enum { DMAW_FT = 48 };
static dmaw_fir_t *dmaw_fir_p[DMAW_FT], *dmaw_fir_x; static int dmaw_fir_n;
static const dmaw_fir_t *dmaw_fir_find(float a5, float b5, float c5, int pal, int lm) {
    const int n = __atomic_load_n(&dmaw_fir_n, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n && i < DMAW_FT; i++) {
        const dmaw_fir_t *F = __atomic_load_n(&dmaw_fir_p[i], __ATOMIC_ACQUIRE);
        if (F && F->a5 == a5 && F->b5 == b5 && F->c5 == c5 && F->pal == pal && F->lm == lm) return F;
    }
    const dmaw_fir_t *X = __atomic_load_n(&dmaw_fir_x, __ATOMIC_ACQUIRE);
    return X && X->a5 == a5 && X->b5 == b5 && X->c5 == c5 && X->pal == pal && X->lm == lm ? X : NULL;
}
static dmaw_fir_t *dmaw_fir_new(float a5, float b5, float c5, int pal, int lm) {
    static dmaw_fir_t oom; dmaw_fir_t *F = aligned_alloc(16, sizeof *F);
    if (!F) { oom.a5 = a5; oom.b5 = b5; oom.c5 = c5; oom.pal = pal; oom.lm = lm; dmaw_design(&oom); return &oom; }   // (no memory: as before 2026-12-05, one static filter)
    F->a5 = a5; F->b5 = b5; F->c5 = c5; F->pal = pal; F->lm = lm; dmaw_design(F);
    const int i = __atomic_fetch_add(&dmaw_fir_n, 1, __ATOMIC_ACQ_REL);
    if (i < DMAW_FT) __atomic_store_n(&dmaw_fir_p[i], F, __ATOMIC_RELEASE);
    else { __atomic_store_n(&dmaw_fir_n, DMAW_FT, __ATOMIC_RELEASE); __atomic_store_n(&dmaw_fir_x, F, __ATOMIC_RELEASE); }   // (the one before stays allocated: a worker may still use it)
    return F;
}
static const dmaw_fir_t *dmaw_fir_get(float a5, float b5, float c5, int pal, int lm, int prof) {
    const dmaw_fir_t *F = dmaw_fir_find(a5, b5, c5, pal, lm); if (F) return F;
    // (a miss designs both bands: PAL's switch to the narrow one on a weak signal then costs nothing in the plan)
#ifdef ARDSP_DMA_PROF
    const double td0 = dprof_now();
#endif
    F = dmaw_fir_new(a5, b5, c5, pal, lm);
    if (!dmaw_fir_find(a5, b5, c5, !pal, lm)) dmaw_fir_new(a5, b5, c5, !pal, lm);
#ifdef ARDSP_DMA_PROF
    // (one-off: its own slot, 31, and out of the plan's slots; dmaperf takes it out of the plan's time)
    if (prof) { const double dt_ = dprof_now() - td0; ardsp_dma_prof[31] += dt_; ardsp_dma_prof_name[31] = "w4 FIR design"; dprof_t += dt_; }
#endif
    (void)prof;
    return F;
}
static const dmaw_fir_t *dmaw_fir(float a5, float b5, float c5, int pal, int lm) { return dmaw_fir_get(a5, b5, c5, pal, lm, 1); }
static int dmaw_fir_cmb(const dmaw_fir_t *F, float *cg) { if (!F || F->lm != 5) return 0; *cg = F->cg; return 1; }   // (mode 5's taps: the comb path's gain)
// the detail mode in force (ardsp_set_dma_detail; its first value ARDSP_DMAW_LCOMP, default 0)
static int dmaw_lmode_v = -1;
static int dmaw_lmode(void) {
    int v = __atomic_load_n(&dmaw_lmode_v, __ATOMIC_ACQUIRE);
    if (v < 0) { v = getenv("ARDSP_DMAW_LCOMP") ? atoi(getenv("ARDSP_DMAW_LCOMP")) : 0; v = v < 0 || v > 5 ? 0 : v; int e = -1; __atomic_compare_exchange_n(&dmaw_lmode_v, &e, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); v = __atomic_load_n(&dmaw_lmode_v, __ATOMIC_ACQUIRE); }
    return v;
}

// ---- records: the timeline of this frame's reads (native index, confidence)
// ARDSP_DMAW_TRUTH=file (rxbench syn ... dma4 with RXB_TRUTH): the oracle, each read's native step from the synthetic
// stream's truth. ARDSP_DMAW_ERR="pw,pr[,seed]": errors put in as the code-4 timeline makes them: a read's index one off
// (isolated, the next ones right; conf 255) with probability pw a read; a reload's decision one off with probability pr,
// everything after it shifted by one native sample until the next reload, its conf low more often than a right one's
// (DECODER_INTERFACE.md's table, roughly).
typedef struct {
    FILE *tf; int64_t nat; int have; uint64_t rng; double pw, pr; int off;
    uint64_t nrel, nrel_bad, nidx_bad;
} dmaw_oracle_t;
static double dmaw_rand(uint64_t *s) { *s ^= *s >> 12; *s ^= *s << 25; *s ^= *s >> 27; return (double)((*s * 2685821657736338717ull) >> 11) * (1.0 / 9007199254740992.0); }
static int dmaw_oracle(const ardsp_dmahdr_t *h, const uint16_t *s, int64_t s0, dtl4_out_t *o4) {
    static dmaw_oracle_t O; static int init; static dtl_out_t ob; dtl_out_t *o = &ob; static int64_t nat_last;
    if (!init) {
        init = 1; O.tf = getenv("ARDSP_DMAW_TRUTH") ? fopen(getenv("ARDSP_DMAW_TRUTH"), "rb") : NULL;
        if (O.tf) setvbuf(O.tf, NULL, _IOFBF, 1 << 20);              // (whole megabytes: the scratch disks are network mounts)
        int seed = 1; if (getenv("ARDSP_DMAW_ERR")) sscanf(getenv("ARDSP_DMAW_ERR"), "%lf,%lf,%d", &O.pw, &O.pr, &seed);
        O.rng = 0x9E3779B97F4A7C15ull ^ (uint64_t)seed * 0xD1B54A32D192ED03ull;
    }
    o->n = 0; o4->n = 0;
    if (!O.tf) return -1;
    const int k = (int)h->k;
    for (int i = 0; i < k && o->n < DTL_MAXOUT; i++) {
        const int c = fgetc(O.tf); if (c == EOF) break;
        uint8_t conf = 255;
        if (!O.have || c == 0) { O.have = 1; conf = 0; O.nat += 64; }
        else {
            O.nat += c;
            if (c >= 4) {                                              // (a reload: the decision)
                const int bad = dmaw_rand(&O.rng) < O.pr;
                O.off = bad ? (dmaw_rand(&O.rng) < 0.5 ? -1 : 1) : 0; O.nrel++; O.nrel_bad += (uint64_t)bad;
                const double u = dmaw_rand(&O.rng);
                conf = (uint8_t)(bad ? (u < 0.6 ? 1 + 62 * dmaw_rand(&O.rng) : 64 + 126 * dmaw_rand(&O.rng)) : (u < 0.85 ? 64 + 190 * dmaw_rand(&O.rng) : 1 + 62 * dmaw_rand(&O.rng)));   // (0 is a restart)
            }
        }
        o->x[o->n] = s[i]; o->nat[o->n] = O.nat + O.off; o->gap[o->n] = (uint8_t)(c > 1 ? (c - 1 > 255 ? 255 : c - 1) : 0); o->conf[o->n] = conf; o->src[o->n] = s0 + i;
        o->n++;
    }
    if (O.pw > 0)                                                      // (isolated index errors, where the order allows)
        for (int q = 1; q + 1 < o->n; q++) {
            if (o->conf[q] != 255 || o->conf[q + 1] != 255 || dmaw_rand(&O.rng) >= O.pw) continue;
            const int64_t a = o->nat[q - 1], b = o->nat[q + 1], x = o->nat[q], y = dmaw_rand(&O.rng) < 0.5 ? x - 1 : x + 1;
            const int64_t z = y > a && y < b ? y : (x - 1 > a ? x - 1 : x + 1 < b ? x + 1 : x);
            if (z != x) { o->nat[q] = z; O.nidx_bad++; }
        }
    static int dbg = -1, cnt; if (dbg < 0) dbg = getenv("ARDSP_DMADBG") ? atoi(getenv("ARDSP_DMADBG")) : 0;
    if (dbg && ++cnt % 500 == 0) fprintf(stderr, "dmaw oracle: reloads %llu (%llu wrong), index errors %llu\n", (unsigned long long)O.nrel, (unsigned long long)O.nrel_bad, (unsigned long long)O.nidx_bad);
    // (as the timeline's record: nat0 / src0, gaps; ang not filled, the stage makes its own)
    o4->n = o->n;
    if (o->n) { o4->nat0 = o->nat[0]; o4->src0 = o->src[0]; }
    for (int i = 0; i < o->n; i++) {
        const int64_t d = o->nat[i] - (i ? o->nat[i - 1] : nat_last) - 1;
        o4->x[i] = o->x[i]; o4->ang[i] = 0; o4->conf[i] = o->conf[i]; o4->gap[i] = (uint8_t)(d < 0 ? 0 : d > 255 ? 255 : d);
        if (d > 255 || d < 0) o4->conf[i] = 0;
    }
    if (o->n) nat_last = o->nat[o->n - 1];
    return o->n;
}

// ---- plan: the frame's records into buf / tt. tt: the native sample's time, t(nat) = W.t0 + (nat - W.nat0) W.Tn cycles,
// started from the frame stamps' read time. The native clock is the radio's, and the picture's time axis must not move
// with the stamps: they wander by +-2000 cycles over tens of frames (synthetic streams; following them at 1/256 a frame
// moved the picture by samples). But the read-time model and the native count also drift apart slowly (real zn clip:
// 1000 cycles in 550 frames, ~7 ppm), and the frame times, sweep holes and float times need the two near each other. So
// a slow type-2 loop on the native period (time constant ~4000 frames, critically damped): the drift is taken out as a
// rate change of 7 ppm (the tracker learns line lengths), the wander hardly reaches the picture (g1 = 1/16384: under
// 1 ns; 1/2048 put 8.7 ns of line jitter into the test pattern). The difference while the loop settles (up to ~15000
// cycles) goes to the sweep holes' times (pl->w4e). More than 100000 cycles apart (a timeline that lost count without
// saying so): a fresh start from the reads.
typedef struct { int have; int64_t nat0, nat_last; double t0, Tn, e; } dmaw_tb_t;
// The count against the frame stamps. mcycle is exact for the read `items` - 1 (radio image zi: to the 100 MHz
// counter's 4 cycles over 8000 frames, with a stamp 28 - 40 cycles late in about one frame in thirty), so the native
// time of that read less the stamp stays the same along a right count. The timeline loses count where the radio's CPU
// takes bus slots for long (the sweep step, once a field: ~17 long spacings of 48 cycles in a row, read as 34 where the
// picture is flat): zi43_w4, 1.7 - 9.8 native samples short at each sweep step, i.e. the picture 0.1 - 0.5 us early
// from there on, the tracker's sync edge 1 - 4 grid samples off (live: the picture jumped sideways once a field and the
// loop fell back to the template about once a second). So: that difference (r) against its mean (ref); off by 0.7 native
// samples or more in two stamps in a row (one late stamp is not enough), the count is put right in whole native samples
// from the next records on (dt.t0). The sweep step sits in the vertical interval (the engine steers it there), and so
// do the frame or two before the correction. ARDSP_DMAW_STC=0: off.
typedef struct { int have, pend, ns, got; double ref, d1, dl; uint32_t R[4]; int64_t mc[4]; int8_t ga[4], gb[4]; uint64_t fix, nat_fix; } dmaw_st_t;
static int dmaw_stc(void) { static int v = -1; if (v < 0) v = getenv("ARDSP_DMAW_STC") ? atoi(getenv("ARDSP_DMAW_STC")) != 0 : 1; return v; }
// (the two-call form: the evidence made in another thread, in frame order)
struct ardsp_dmaev { int have; dtl4_evf_t f; };
ardsp_dmaev_t *ardsp_dmaev_new(void) { return calloc(1, sizeof(ardsp_dmaev_t)); }
void ardsp_dmaev_free(ardsp_dmaev_t *e) { free(e); }
static dtl_in_t dmaw_in(const ardsp_dmahdr_t *h, const uint16_t *s) {
    const dtl_in_t in = {.first = h->first, .k = h->k, .s = s, .level = h->level, .chain = h->chain, .flags = h->flags, .st_idx = h->st_idx,
                         .st_e90 = h->st_e90, .mode = h->mode, .guard = h->guard, .mcycle = h->mcycle, .items = h->items};
    return in;
}
int ardsp_dma_evidence(const ardsp_dmahdr_t *h, const uint16_t *s, ardsp_dmaev_t *e) {
    static dtl4_ev_t *ev;
    e->have = 0;
    if (!dmaw_on() || getenv("ARDSP_DMAW_TRUTH") || (h->flags & 4) || h->k < 32 || h->k > 4096 || dma_frame_narrow(h, s)) return 0;
    if (!ev) { ev = dtl4_ev_new(); if (ev) dtl4_ev_angles(ev, 0); }   // (the wide stage's search has dtl4_angles(t, 0): no rotations)
    if (!ev) return 0;
    const dtl_in_t in = dmaw_in(h, s);
    dtl4_evidence(ev, &in, &e->f); e->have = 1;
    return 1;
}
// (ardsp_dma_restart, the plan's watchdog: the timeline and its mapping start afresh at the next frame; the plan thread's)
static int dmaw_rst;
static void dmaw_restart(void) { dmaw_rst = 1; }
static int dmaw_records(const ardsp_dmahdr_t *h, const uint16_t *s, ardsp_dmaev_t *ev, int64_t s0, dtl4_out_t *o, uint16_t *xo, int xcap, int fresh) {
    static int src = -1; static dtl4_t *t4;
    if (src < 0) src = getenv("ARDSP_DMAW_TRUTH") ? 1 : 0;
    if (src) { const int r = dmaw_oracle(h, s, s0, o); o->xp = o->x; return r; }
    // (test, ARDSP_DMA_WDTEST=F: from the F-th frame here on the timeline gives out nothing, as the node count's wrap did
    // (dma_tl4.c new_node), until the watchdog's restart: ardsp_dma_plan_ev's watchdog)
    static int wdt = -2, wdt_f;
    if (wdt == -2) wdt = getenv("ARDSP_DMA_WDTEST") ? atoi(getenv("ARDSP_DMA_WDTEST")) : -1;
    if (fresh) { if (t4) dtl4_free(t4); t4 = NULL; if (wdt >= 0 && wdt_f >= wdt) wdt = -1; }   // (a new timeline: nothing of the old one kept)
    if (!t4) { t4 = dtl4_new(); if (t4) dtl4_angles(t4, 0); }        // (the stage takes the reads, not their rotations)
    if (!t4) return -1;
    if (wdt >= 0 && ++wdt_f >= wdt) { o->n = 0; o->xp = o->x; return 0; }
    dtl4_out_to(t4, xo, xcap);                                         // (the reads straight into the caller's buf)
    if (ev && ev->have) return dtl4_push_ev(t4, &ev->f, o);
    const dtl_in_t in = dmaw_in(h, s);
    return dtl4_push(t4, &in, o);
}
static inline int32_t dmaw_bsum(const uint8_t *g, int n) { int32_t s = 0; for (int i = 0; i < n; i++) s += g[i]; return s; }   // (vectorised)
// The samples' times: tt[i] = tb + r_i Tf for the run's records (r_i: native samples from its first), as the work needs
// them only for the steps' native samples (and buf[0]'s time), the plan hands over the run's gaps instead of 4 bytes a
// sample (pl->w4c = 1, "compact"): in tt's memory, tt[0 .. npre) the pre tail's times as before, tt[npre] the run's
// first (tb), the gaps of buf[npre ..] as bytes from (uint8_t *)(tt + npre + 1), and the last DMA_PRE times (the next
// frame's tail) at the end of tt; the work makes the rest the same way (dmaw_work). Where that does not fit (short
// frames) every time is written (pl->w4c = 0).
static int dmaw_plan_samples(ardsp_tbd_t *tb, const ardsp_dmahdr_t *h, const uint16_t *s, ardsp_dmaev_t *ev, int64_t s0, int64_t t0, double T,
                             uint16_t *buf, float *tt, int n0, int cap, ardsp_dplan_t *pl) {
    static dtl4_out_t o; static dmaw_tb_t W; static dmaw_st_t St;
    static int edbg = -1, ecnt; if (edbg < 0) edbg = getenv("ARDSP_DMAW_EDBG") != NULL;
    const int fresh = dmaw_rst; dmaw_rst = 0;
    if (fresh) { memset(&W, 0, sizeof W); memset(&St, 0, sizeof St); }   // (ardsp_dma_restart)
    if (dmaw_records(h, s, ev, s0, &o, buf + n0, cap - n0, fresh) < 0) return -1;   // (no timeline: the caller takes the old path)
#ifdef DMAW_PROF_SPLIT
    DPROF(17, "plan dtl4 (all)");
#endif
    if (tb->w4_seed) W.have = 0;                                       // (after a narrow stint: a fresh start on its axis, frame_dma.inc)
    pl->w4c = 0; pl->Tn = W.have ? (float)W.Tn : V3_NATIVE_CYC;
    if (o.n == 0) return n0;
    // (the records' first read on the frame's own 64-bit count: the radio's 32-bit item index wraps every 2^32 reads, 261.6 s
    // at 16.42 MS/s; read on another count the times were 2^32 reads off from there on, every sample out of the grid: the
    // picture stayed grey for good after 4 minutes 22 live, 2026-12-04)
    o.src0 = s0 + (int32_t)((uint32_t)o.src0 - (uint32_t)s0);
    // (the records' native indices: nat0, then 1 + gap on each; read of record q: src0 + q. As running sums: rq the
    // record q's below; byte sums of the gaps for a run's span and every 64th record's for the error)
    int32_t rq = 0;
#define NAT(q_) (o.nat0 + rq)                                              // (of record q only: rq is its)
    const double rd = tb->A - (double)tb->S * T;                       // (read r at about rd + r T)
    if (dmaw_stc() && h->level >= 3 && (h->mode == 37 || h->mode == 41 || h->mode == 43)) {
        // ---- the stamps whose read is among these records (above dmaw_st_t): the count against them (the zero-copy
        // images' 16-bit reads, 24 cycles apart in a group)
        int keep = 0; St.got = 0;
        for (int j = 0; j < St.ns; j++) {
            const int32_t q = (int32_t)(St.R[j] - (uint32_t)o.src0);
            const int a = q + St.ga[j], b = q + St.gb[j];
            if (b >= o.n) { St.R[keep] = St.R[j]; St.mc[keep] = St.mc[j]; St.ga[keep] = St.ga[j]; St.gb[keep] = St.gb[j]; keep++; continue; }   // (not yet: a later push)
            if (a < 1 || !W.have || !o.conf[0] || o.nat0 <= W.nat_last || o.nat0 - W.nat_last > 4096 || memchr(o.conf + 1, 0, (size_t)b)) { St.have = 0; St.pend = 0; continue; }
            // (the stamped read's native time from its group's reads, 24 cycles apart: their whole native samples
            // spread over the native period, so their mean is good to a cycle or two where one read's is to +-9)
            int64_t na = o.nat0 + a + dmaw_bsum(o.gap + 1, a); double sx = 0;
            for (int i = a; i <= b; i++) { if (i > a) na += 1 + o.gap[i]; sx += (double)(na - W.nat0) * W.Tn - 24.0 * (double)(i - q); }
            const double r = (double)St.mc[j] - (W.t0 + sx / (double)(b - a + 1));
            if (!St.have) { St.have = 1; St.ref = r; St.pend = 0; continue; }
            const double dv = r - St.ref, lim = 0.6 * W.Tn;
            if (fabs(dv) < lim) { St.pend = 0; St.got = 1; St.dl = dv; }
            else if (St.pend && fabs(dv - St.d1) < lim) {
                const int64_t c = (int64_t)llrint(0.5 * (dv + St.d1) / W.Tn);
                W.t0 += (double)c * W.Tn; St.fix++; St.nat_fix += (uint64_t)(c < 0 ? -c : c); St.pend = 0; St.got = 1; St.dl = dv - (double)c * W.Tn;
                if (edbg) fprintf(stderr, "dmaw stamps: frame %d count off by %+.1f / %+.1f cycles: %+lld native samples\n", ecnt, St.d1, dv, (long long)c);
            } else { St.pend = 1; St.d1 = dv; }
        }
        St.ns = keep;
        if (St.ns == 4) { memmove(St.R, St.R + 1, 3 * sizeof St.R[0]); memmove(St.mc, St.mc + 1, 3 * sizeof St.mc[0]); memmove(St.ga, St.ga + 1, 3); memmove(St.gb, St.gb + 1, 3); St.ns = 3; }
        {   // (this frame's: mcycle when `items` were written, i.e. read items - 1, as a rule 141 reads into the next block;
            // its group there: reads 0 .. 31 of a block, then 30 at a time between the long spacings)
            const uint32_t p_ = h->items - h->first - h->k - 1;
            if (p_ < 4000) {
                const int g0_ = p_ < 32 ? 0 : 32 + 30 * (int)((p_ - 32) / 30), g1_ = p_ < 32 ? 31 : g0_ + 29;
                St.R[St.ns] = h->items - 1; St.mc[St.ns] = tb->mc_p; St.ga[St.ns] = (int8_t)(g0_ - (int)p_); St.gb[St.ns] = (int8_t)(g1_ - (int)p_); St.ns++;
            }
        }
    }
    int n = n0, qs = -1, es = 0; float tbs = 0, Tfs = 0; int32_t rs = 0;
    // (runs of records without a restart: their times as float steps from the run's first, which is exact in double.
    // A run after the first starts at a conf 0, i.e. with a restart: only the last run is left in buf, from npre on)
    for (int q = 0; q < o.n && n < cap; ) {
        if (!W.have || o.conf[q] == 0 || NAT(q) <= W.nat_last || NAT(q) - W.nat_last > 4096) {
            // (a fresh start, after lost frames or a restart: the mapping from the reads' own time; the grid fills between)
            if (edbg) fprintf(stderr, "dmaw restart: have %d conf %d nat %lld last %lld q %d\n", W.have, o.conf[q], (long long)NAT(q), (long long)W.nat_last, q);
            W.nat0 = NAT(q); W.t0 = rd + (double)(o.src0 + q) * T - (tb->w4_seed ? tb->w4_seed_off : 0); W.Tn = V3_NATIVE_CYC; W.have = 1; W.e = 0; St.have = 0; St.pend = 0;
            tb->w4_seed = 0;
            n = 0; pl->npre = 0;
        }
        // (the run: up to the next conf 0, the only place a step can be over 256 or the count restart)
        const int em = q + (cap - n) < o.n ? q + (cap - n) : o.n;
        const uint8_t *z0 = em > q + 1 ? memchr(o.conf + q + 1, 0, (size_t)(em - q - 1)) : NULL; const int e = z0 ? (int)(z0 - o.conf) : em;
        const float tb_ = (float)(W.t0 + (double)(NAT(q) - W.nat0) * W.Tn - (double)t0), Tf = (float)W.Tn;
        if (buf + n != o.xp + q) memmove(buf + n, o.xp + q, sizeof(uint16_t) * (size_t)(e - q));   // (dtl4 wrote them at buf + n0)
        const int32_t r = e - q - 1 + dmaw_bsum(o.gap + q + 1, e - q - 1);   // (the run's last record's native index less its first's)
        qs = q; es = e; tbs = tb_; Tfs = Tf; rs = r;
        n += e - q; W.nat_last = o.nat0 + rq + r; q = e;
        if (q < o.n) rq += r + 1 + o.gap[q];
    }
    if (qs >= 0) {                                                     // (the run in buf[npre .. n))
        const int np = pl->npre, p = n < DMA_PRE ? n : DMA_PRE, G0 = 4 * (np + 1);
        if (n - p > np && G0 + (n - np) <= 4 * (n - p)) {
            uint8_t *gb = (uint8_t *)tt + G0;                          // (gap of buf[i], i >= npre: gb[i - npre])
            memcpy(gb, o.gap + qs, (size_t)(es - qs));
            tt[np] = tbs;
            int32_t r = rs; for (int i = n - 1; i >= n - p; i--) { tt[i] = tbs + (float)r * Tfs; r -= 1 + gb[i - np]; }
            pl->w4c = 1; pl->w4tb = tbs; pl->w4tf = Tfs;
        } else {
            int32_t r = 0;
            for (int c0 = qs; c0 < es; c0 += 256) {                     // (in pieces: the running sums, then the times vectorised)
                const int c1 = es - c0 < 256 ? es : c0 + 256; int32_t rr[256];
                for (int i = c0; i < c1; i++) { if (i > qs) r += 1 + o.gap[i]; rr[i - c0] = r; }
                for (int i = c0; i < c1; i++) tt[np + i - qs] = tbs + (float)rr[i - c0] * Tfs;
            }
        }
    }
    pl->Tn = (float)W.Tn;
    {
        double e = 0; int c = 0; int32_t a = 0;
        for (int q = 0; q < o.n; q += 64) {
            if (q) a += 64 + dmaw_bsum(o.gap + q - 63, 64);           // (record q's native index less record 0's)
            e += rd + (double)(o.src0 + q) * T - (W.t0 + (double)(o.nat0 + a - W.nat0) * W.Tn); c++;
        }
        if (c) {
            e /= c; W.e = e;
            // (re-base at the last record, so that a new period applies from here on and nothing before moves)
            W.t0 += (double)(W.nat_last - W.nat0) * W.Tn; W.nat0 = W.nat_last;
            if (fabs(e) > 100000.0) { W.t0 += e; W.Tn = V3_NATIVE_CYC; e = 0; St.have = 0; St.pend = 0; }
            else {
                static double g1 = -1; if (g1 < 0) g1 = getenv("ARDSP_DMAW_TG") ? 1.0 / atof(getenv("ARDSP_DMAW_TG")) : 1.0 / 16384;
                const double span = (double)(o.n - 1 + dmaw_bsum(o.gap + 1, o.n - 1)) + 1.0;   // (the last record's less the first's, + 1)
                // (steered by the exact stamp where there is one: the frame stamps' read-time model smooths the sweep
                // steps' longer frames into its period and runs from a right count by ~4 cycles a frame between them)
                const double es = St.got ? St.dl : e;
                W.t0 += g1 * es; W.Tn += 0.25 * g1 * g1 * es / span;
                if (W.Tn < 0.999 * V3_NATIVE_CYC) W.Tn = 0.999 * V3_NATIVE_CYC;
                if (W.Tn > 1.001 * V3_NATIVE_CYC) W.Tn = 1.001 * V3_NATIVE_CYC;
            }
        }
        pl->w4e = e;
        if (edbg) fprintf(stderr, "dmaw e %d %.1f Tn %.7f n %d nat %lld\n", ecnt++, c ? e : 0.0, W.Tn, o.n, (long long)o.nat0);
    }
#ifdef DMAW_PROF_SPLIT
    DPROF(19, "plan samples");
#endif
#undef NAT
    return n;
}

// ---- the output pass's passes over the native samples, eight int16 at a time. NEON intrinsics under V3_NEON, gcc's
// generic vectors otherwise (ARDSP_SCALAR, other machines): the same integer operations, so the same bits.
typedef int16_t dmaw_s8 __attribute__((vector_size(16)));
typedef uint16_t dmaw_u8 __attribute__((vector_size(16)));
typedef uint32_t dmaw_q4 __attribute__((vector_size(16)));      // (a block's running sums: R, I, E, W; mod 2^32)
#ifndef V3_NEON
static inline dmaw_s8 dmaw_ld8(const int16_t *p) { dmaw_s8 v; memcpy(&v, p, sizeof v); return v; }
static inline void dmaw_st8(int16_t *p, dmaw_s8 v) { memcpy(p, &v, sizeof v); }
static inline dmaw_s8 dmaw_hsub(dmaw_s8 a, dmaw_s8 b) { return (a >> 1) - (b >> 1) - (~a & b & 1); }   // ((a - b) >> 1, as vhsub)
static inline dmaw_s8 dmaw_hadd(dmaw_s8 a, dmaw_s8 b) { return (a >> 1) + (b >> 1) + (a & b & 1); }    // ((a + b) >> 1, as vhadd)
static inline dmaw_s8 dmaw_qrdmulh(dmaw_s8 a, dmaw_s8 b) {     // ((a b + 2^14) >> 15, as sqrdmulh away from -32768^2; x86: pmulhrsw)
    dmaw_s8 r; for (int l = 0; l < 8; l++) r[l] = (int16_t)(((((int32_t)a[l] * b[l]) >> 14) + 1) >> 1);
    return r;
}
typedef int32_t dmaw_i4 __attribute__((vector_size(16)));
// (pairs of int16 lanes widened and summed, as vpaddl; their squares summed; pairs of two int32x4, as vpaddq)
static inline dmaw_i4 dmaw_paddl(dmaw_s8 a) { const dmaw_i4 x = (dmaw_i4)a; return (x >> 16) + ((x << 16) >> 16); }
static inline dmaw_i4 dmaw_psq(dmaw_s8 a) { const dmaw_i4 x = (dmaw_i4)a, o = x >> 16, e = (x << 16) >> 16; return o * o + e * e; }
static inline dmaw_i4 dmaw_padd(dmaw_i4 a, dmaw_i4 b) { return __builtin_shufflevector(a, b, 0, 2, 4, 6) + __builtin_shufflevector(a, b, 1, 3, 5, 7); }
#endif
// tracking value (the 357 ns box: 1/2, 1 x 7, 1/2 natives, on g >> 4: vt = 16 x the box + 8, which is the box of g
// + 1/2 unit), read mask (nine read in a row up to native + 4), chroma band (g - vt) / 2 where read; natives t = 0 ..
// nt - 1 of g
// click repair's full rule at step q (dmaw_work): the median of the up to four valid steps around (two before, already
// repaired, two after); a step far from it, or a z step (cz), takes the alias nearest it if that is near (z: always)
static inline void dmaw_click1(int16_t *f, uint8_t *stv, const uint8_t *kk, const uint8_t *cz, int n, int q, float big, float near, int *lastc) {
    float vb[4]; int nv = 0;
    for (int d = -2; d <= 2; d++) { const int j = q + d; if (d && j >= 1 && j < n && stv[j]) vb[nv++] = (float)f[j]; }
    if (nv < 2) { if (kk[q] == 3) { stv[q] = 0; *lastc = q; } return; }
    for (int a_ = 1; a_ < nv; a_++) { const float t = vb[a_]; int b_ = a_ - 1; while (b_ >= 0 && vb[b_] > t) { vb[b_ + 1] = vb[b_]; b_--; } vb[b_ + 1] = t; }
    const float pr = nv & 1 ? vb[nv >> 1] : 0.5f * (vb[(nv >> 1) - 1] + vb[nv >> 1]);
    const float P = 32768.0f / (float)kk[q], x = (float)f[q], dv_ = x - pr; const int fz = cz[q];
    if (!fz && fabsf(dv_) <= big * P) return;
    const float alt = x - P * floorf(dv_ / P + 0.5f);
    if (fz || fabsf(alt - pr) < near * P) { const int32_t a_ = (int32_t)lrintf(alt); f[q] = (int16_t)(a_ < -32768 ? -32768 : a_ > 32767 ? 32767 : a_); *lastc = q; }
}
static inline void dmaw_boxpass(const int16_t *g, const uint16_t *rl, int nt, int16_t *vt, int16_t *hr, int16_t *ok) {
    for (int t = 0; t < nt; t += 8) {
        const int16_t *G = g + t;
#ifdef V3_NEON
        const int16x8_t s7 = vaddq_s16(vaddq_s16(vaddq_s16(vshrq_n_s16(vld1q_s16(G - 3), 4), vshrq_n_s16(vld1q_s16(G - 2), 4)),
                                                 vaddq_s16(vshrq_n_s16(vld1q_s16(G - 1), 4), vshrq_n_s16(vld1q_s16(G), 4))),
                                       vaddq_s16(vaddq_s16(vshrq_n_s16(vld1q_s16(G + 1), 4), vshrq_n_s16(vld1q_s16(G + 2), 4)), vshrq_n_s16(vld1q_s16(G + 3), 4)));
        const int16x8_t v_ = vaddq_s16(vaddq_s16(vaddq_s16(s7, s7), vaddq_s16(vshrq_n_s16(vld1q_s16(G - 4), 4), vshrq_n_s16(vld1q_s16(G + 4), 4))), vdupq_n_s16(8));
        const int16x8_t k_ = vreinterpretq_s16_u16(vcgeq_u16(vld1q_u16(rl + t + 4), vdupq_n_u16(9)));
        vst1q_s16(vt + t, v_); vst1q_s16(ok + t, k_); vst1q_s16(hr + t, vandq_s16(vhsubq_s16(vld1q_s16(G), v_), k_));
#else
        const dmaw_s8 s7 = (((dmaw_ld8(G - 3) >> 4) + (dmaw_ld8(G - 2) >> 4)) + ((dmaw_ld8(G - 1) >> 4) + (dmaw_ld8(G) >> 4)))
                         + (((dmaw_ld8(G + 1) >> 4) + (dmaw_ld8(G + 2) >> 4)) + (dmaw_ld8(G + 3) >> 4));
        const dmaw_s8 v_ = (s7 + s7) + ((dmaw_ld8(G - 4) >> 4) + (dmaw_ld8(G + 4) >> 4)) + 8;
        dmaw_u8 r_; memcpy(&r_, rl + t + 4, sizeof r_);
        const dmaw_s8 k_ = (dmaw_s8)(r_ >= 9);
        dmaw_st8(vt + t, v_); dmaw_st8(ok + t, k_); dmaw_st8(hr + t, dmaw_hsub(dmaw_ld8(G), v_) & k_);
#endif
    }
}
// chroma: y = [1 2 1] / 4 of the band where three are read; its products with the subcarrier (Q15, amplitude 32000,
// conjugate: (cos, -sin); turned by eight natives a step) R, I, its energy E = ((y + 2) >> 2)^2, the read count W (as
// -1 each), summed by blocks of four natives, running sums mod 2^32: BP[b] = blocks 0 .. b - 1
static inline void dmaw_chromapass(const int16_t *hr, const int16_t *ok, int nl, const int16_t *zr0, const int16_t *zi0, int16_t rr, int16_t ri, dmaw_q4 *BP) {
    const dmaw_q4 z4 = {0, 0, 0, 0}; BP[0] = z4;
#ifdef V3_NEON
    int16x8_t zr = vld1q_s16(zr0), zi = vld1q_s16(zi0); const int16x8_t vr = vdupq_n_s16(rr), vi = vdupq_n_s16(ri);
    uint32x4_t acc = vdupq_n_u32(0);
    for (int t = 0; t < nl; t += 8) {
        const int16x8_t k3 = vandq_s16(vandq_s16(vld1q_s16(ok + t - 1), vld1q_s16(ok + t)), vld1q_s16(ok + t + 1));
        const int16x8_t y = vandq_s16(vhaddq_s16(vhaddq_s16(vld1q_s16(hr + t - 1), vld1q_s16(hr + t + 1)), vld1q_s16(hr + t)), k3);
        const int16x8_t R = vqrdmulhq_s16(y, zr), I = vqrdmulhq_s16(y, zi), y2 = vrshrq_n_s16(y, 2);
        const int32x4_t RI = vpaddq_s32(vpaddlq_s16(R), vpaddlq_s16(I));
        const int32x4_t EW = vpaddq_s32(vpaddq_s32(vmull_s16(vget_low_s16(y2), vget_low_s16(y2)), vmull_high_s16(y2, y2)), vpaddlq_s16(k3));
        acc = vaddq_u32(acc, vreinterpretq_u32_s32(vuzp1q_s32(RI, EW))); vst1q_u32((uint32_t *)&BP[(t >> 2) + 1], acc);
        acc = vaddq_u32(acc, vreinterpretq_u32_s32(vuzp2q_s32(RI, EW))); vst1q_u32((uint32_t *)&BP[(t >> 2) + 2], acc);
        const int16x8_t nr = vsubq_s16(vqrdmulhq_s16(zr, vr), vqrdmulhq_s16(zi, vi));
        zi = vaddq_s16(vqrdmulhq_s16(zr, vi), vqrdmulhq_s16(zi, vr)); zr = nr;
    }
#else
    dmaw_s8 zr = dmaw_ld8(zr0), zi = dmaw_ld8(zi0); const dmaw_s8 vr = {rr, rr, rr, rr, rr, rr, rr, rr}, vi = {ri, ri, ri, ri, ri, ri, ri, ri};
    dmaw_q4 acc = z4;
    for (int t = 0; t < nl; t += 8) {
        const dmaw_s8 k3 = dmaw_ld8(ok + t - 1) & dmaw_ld8(ok + t) & dmaw_ld8(ok + t + 1);
        const dmaw_s8 y = dmaw_hadd(dmaw_hadd(dmaw_ld8(hr + t - 1), dmaw_ld8(hr + t + 1)), dmaw_ld8(hr + t)) & k3;
        const dmaw_s8 R = dmaw_qrdmulh(y, zr), I = dmaw_qrdmulh(y, zi), y2 = (y >> 2) + ((y >> 1) & 1);
        const dmaw_i4 RI = dmaw_padd(dmaw_paddl(R), dmaw_paddl(I)), EW = dmaw_padd(dmaw_psq(y2), dmaw_paddl(k3));
        acc += (dmaw_q4)__builtin_shufflevector(RI, EW, 0, 2, 4, 6); BP[(t >> 2) + 1] = acc;
        acc += (dmaw_q4)__builtin_shufflevector(RI, EW, 1, 3, 5, 7); BP[(t >> 2) + 2] = acc;
        const dmaw_s8 nr = dmaw_qrdmulh(zr, vr) - dmaw_qrdmulh(zi, vi);
        zi = dmaw_qrdmulh(zr, vi) + dmaw_qrdmulh(zi, vr); zr = nr;
    }
#endif
}
// luma: 24 Q14 taps on 24 int16 natives, the sum in int32 (|sum| < 2^30)
static inline int32_t dmaw_luma(const int16_t *h, const int16_t *x) {
#ifdef V3_NEON
    const int16x8_t h0 = vld1q_s16(h), h1 = vld1q_s16(h + 8), h2 = vld1q_s16(h + 16), x0 = vld1q_s16(x), x1 = vld1q_s16(x + 8), x2 = vld1q_s16(x + 16);
    int32x4_t a = vmull_s16(vget_low_s16(h0), vget_low_s16(x0)), b = vmull_high_s16(h0, x0);
    a = vmlal_s16(a, vget_low_s16(h1), vget_low_s16(x1)); b = vmlal_high_s16(b, h1, x1);
    a = vmlal_s16(a, vget_low_s16(h2), vget_low_s16(x2)); b = vmlal_high_s16(b, h2, x2);
    return vaddvq_s32(vaddq_s32(a, b));
#else
    int32_t s = 0; for (int j = 0; j < 2 * DMAW_L; j++) s += (int32_t)h[j] * x[j];
    return s;
#endif
}
#ifdef V3_NEON
// the same, its four partial sums (lanes added: dmaw_luma's sum, mod 2^32 as there)
static inline int32x4_t dmaw_luma4(const int16_t *h, const int16_t *x) {
    const int16x8_t h0 = vld1q_s16(h), h1 = vld1q_s16(h + 8), h2 = vld1q_s16(h + 16), x0 = vld1q_s16(x), x1 = vld1q_s16(x + 8), x2 = vld1q_s16(x + 16);
    int32x4_t a = vmull_s16(vget_low_s16(h0), vget_low_s16(x0)), b = vmull_high_s16(h0, x0);
    a = vmlal_s16(a, vget_low_s16(h1), vget_low_s16(x1)); b = vmlal_high_s16(b, h1, x1);
    a = vmlal_s16(a, vget_low_s16(h2), vget_low_s16(x2)); b = vmlal_high_s16(b, h2, x2);
    return vaddq_s32(a, b);
}
#endif
// chroma per window: the six blocks from block b (24 natives), for b = 0 .. nb - 1, four at a time (transposes from the
// blocks' rows); the coherence gate clamp((A / B - 0.2) 6.67, 0, 1) as clamp(6.67 A - 1.334 B, 0, B) / B, its 1 / w and
// the units (kc) in the one division. Floats, gcc's generic vectors for NEON and ARDSP_SCALAR alike (the same code, the
// same bits). BP must hold nb + 9 entries.
typedef float dmaw_f4 __attribute__((vector_size(16)));
// The gate's thresholds on the coherence ratio (a lone subcarrier tone gives 0.5): closed below lo, open from hi; default
// 0.2, 0.35. It holds back the colour where the band's energy is not one tone: noise, and luma detail in the band. It
// also takes colour from textured coloured surfaces (live36 chair: 21 % less than with 0.1, 0.25) and, on a weak
// signal, from the burst before the picture (the burst's gain control then lifts the colour: 1.04 - 1.07 x at 6 - 8 dB).
// ardsp_set_dma_chroma_gate / ARDSP_DMAW_GTH=lo,hi (hi <= lo: no gate). Read once a chunk by the workers (two floats,
// relaxed: a change lands within a frame).
static uint32_t dmaw_gka_u = 0x40d570a4u, dmaw_gkb_u = 0x3faac083u;   // (6.67f, 1.334f as bits: atomics on uint32)
static void dmaw_gate_set(float lo, float hi) {
    float a = 6.67f, b = 1.334f; uint32_t ua, ub;
    if (!(lo == 0.2f && hi == 0.35f)) { if (hi > lo) { a = 1.0f / (hi - lo); b = lo / (hi - lo); } else { a = 1e9f; b = 0; } }   // (the default: the old constants, bit for bit)
    memcpy(&ua, &a, 4); memcpy(&ub, &b, 4);
    __atomic_store_n(&dmaw_gkb_u, ub, __ATOMIC_RELAXED); __atomic_store_n(&dmaw_gka_u, ua, __ATOMIC_RELAXED);
}
static void dmaw_gate_init(void) {
    static int done; if (__atomic_load_n(&done, __ATOMIC_ACQUIRE)) return;
    const char *e = getenv("ARDSP_DMAW_GTH"); float lo, hi;
    if (e && sscanf(e, "%f,%f", &lo, &hi) == 2) dmaw_gate_set(lo, hi);
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
}
static inline void dmaw_gate(const dmaw_q4 *BP, int nb, float kg, float kc, float *CU, float *CV) {
    typedef int32_t i4_ __attribute__((vector_size(16)));
    const dmaw_f4 one = {1, 1, 1, 1};
    for (int b = 0; b < nb; b += 4) {
        const dmaw_q4 d0 = BP[b + 6] - BP[b], d1 = BP[b + 7] - BP[b + 1], d2 = BP[b + 8] - BP[b + 2], d3 = BP[b + 9] - BP[b + 3];
        const dmaw_q4 t0 = __builtin_shufflevector(d0, d1, 0, 4, 1, 5), t1 = __builtin_shufflevector(d0, d1, 2, 6, 3, 7);
        const dmaw_q4 t2 = __builtin_shufflevector(d2, d3, 0, 4, 1, 5), t3 = __builtin_shufflevector(d2, d3, 2, 6, 3, 7);
        const dmaw_f4 fr = __builtin_convertvector((i4_)__builtin_shufflevector(t0, t2, 0, 1, 4, 5), dmaw_f4);
        const dmaw_f4 fi = __builtin_convertvector((i4_)__builtin_shufflevector(t0, t2, 2, 3, 6, 7), dmaw_f4);
        const dmaw_f4 fe = __builtin_convertvector(__builtin_shufflevector(t1, t3, 0, 1, 4, 5), dmaw_f4);
        const dmaw_f4 fw = -__builtin_convertvector((i4_)__builtin_shufflevector(t1, t3, 2, 3, 6, 7), dmaw_f4);
        const dmaw_f4 A = fr * fr + fi * fi, B = kg * fw * fe, den = B * fw;
        dmaw_f4 num = 6.67f * A - 1.334f * B;
        num = (dmaw_f4)((i4_)num & (num > 0.0f));
        const i4_ mb = num > B; num = (dmaw_f4)(((i4_)B & mb) | ((i4_)num & ~mb));
        const i4_ ok = (fw >= 12.0f) & (den > 0.0f);                 // (twelve of the 24 read at least)
        const dmaw_f4 s_ = (dmaw_f4)((i4_)(num * kc / (dmaw_f4)(((i4_)den & ok) | ((i4_)one & ~ok))) & ok);
        const dmaw_f4 cu = fr * s_, cv = fi * s_;
        __builtin_memcpy(CU + b, &cu, sizeof cu); __builtin_memcpy(CV + b, &cv, sizeof cv);   // (not memcpy: _FORTIFY_SOURCE made it two library calls a step)
    }
}
// (other thresholds (ardsp_set_dma_chroma_gate): the same with ga A - gb B, a function of its own so that the default's
// code above, with its literals, is compiled as before (the A55's contraction of the two products depends on them))
static __attribute__((noinline)) void dmaw_gate_v(const dmaw_q4 *BP, int nb, float kg, float kc, float ga, float gb, float *CU, float *CV) {
    typedef int32_t i4_ __attribute__((vector_size(16)));
    const dmaw_f4 one = {1, 1, 1, 1};
    for (int b = 0; b < nb; b += 4) {
        const dmaw_q4 d0 = BP[b + 6] - BP[b], d1 = BP[b + 7] - BP[b + 1], d2 = BP[b + 8] - BP[b + 2], d3 = BP[b + 9] - BP[b + 3];
        const dmaw_q4 t0 = __builtin_shufflevector(d0, d1, 0, 4, 1, 5), t1 = __builtin_shufflevector(d0, d1, 2, 6, 3, 7);
        const dmaw_q4 t2 = __builtin_shufflevector(d2, d3, 0, 4, 1, 5), t3 = __builtin_shufflevector(d2, d3, 2, 6, 3, 7);
        const dmaw_f4 fr = __builtin_convertvector((i4_)__builtin_shufflevector(t0, t2, 0, 1, 4, 5), dmaw_f4);
        const dmaw_f4 fi = __builtin_convertvector((i4_)__builtin_shufflevector(t0, t2, 2, 3, 6, 7), dmaw_f4);
        const dmaw_f4 fe = __builtin_convertvector(__builtin_shufflevector(t1, t3, 0, 1, 4, 5), dmaw_f4);
        const dmaw_f4 fw = -__builtin_convertvector((i4_)__builtin_shufflevector(t1, t3, 2, 3, 6, 7), dmaw_f4);
        const dmaw_f4 A = fr * fr + fi * fi, B = kg * fw * fe, den = B * fw;
        dmaw_f4 num = ga * A - gb * B;
        num = (dmaw_f4)((i4_)num & (num > 0.0f));
        const i4_ mb = num > B; num = (dmaw_f4)(((i4_)B & mb) | ((i4_)num & ~mb));
        const i4_ ok = (fw >= 12.0f) & (den > 0.0f);                 // (twelve of the 24 read at least)
        const dmaw_f4 s_ = (dmaw_f4)((i4_)(num * kc / (dmaw_f4)(((i4_)den & ok) | ((i4_)one & ~ok))) & ok);
        const dmaw_f4 cu = fr * s_, cv = fi * s_;
        __builtin_memcpy(CU + b, &cu, sizeof cu); __builtin_memcpy(CV + b, &cv, sizeof cv);   // (not memcpy: _FORTIFY_SOURCE made it two library calls a step)
    }
}

// ---- the native fill (dmaw_work's step 3) as a generator: from record s->fi on, until the samples below `target` are
// final (s->last >= target) or the records end (then the tail is zeroed up to NU + 64). g and rl hold native j at
// [j - s->wb] (the work slides the window down as its output pass moves on: ARDSP_DMAW_FUSE). A sample below `last` is
// never written again: a step writes four from its first a (keeps k), the next step or a stretch's zeros start at last,
// and a stretch's straight line (written as the stretch is closed, from the samples either side, both final then) lies
// below the closing step's a.
typedef struct { int fi, a, last, run, ni, nvr, nb, wb, tail; } dmaw_fill_t;
static inline void dmaw_fill(dmaw_fill_t *s, struct dmaw_scratch *sc, const uint8_t *restrict kk, const int16_t *restrict f, const uint8_t *restrict stv,
                             const uint8_t *restrict v, int n, int NU, int curv, int br, int target) {
    int i = s->fi, a = s->a, last = s->last, run = s->run, ni = s->ni, nvr = s->nvr, nb = s->nb; const int wb = s->wb;
    int16_t *restrict g = sc->g; uint16_t *restrict rl = sc->rl;   // (native j at g[j - wb])
    while (i < n && last < target) {
        // (four steps at once where all four are valid and follow on: the same stores in the same order, the four
        // positions and run counts from one load of the k's, so the in-order core need not wait a step on the last)
        if (!curv && last == a && i + 4 <= n) {
            uint32_t s4; __builtin_memcpy(&s4, stv + i, 4);
            if (!((s4 - 0x01010101u) & ~s4 & 0x80808080u)) {        // (no zero byte)
                const int k0 = kk[i], k1 = kk[i + 1], k2 = kk[i + 2], k3 = kk[i + 3];
                const int a1 = a + k0, a2 = a1 + k1, a3 = a2 + k2;
                int r1 = run + k0; r1 = r1 > 60000 ? 60000 : r1; int r2 = r1 + k1; r2 = r2 > 60000 ? 60000 : r2; int r3 = r2 + k2; r3 = r3 > 60000 ? 60000 : r3;
                const uint64_t one = 0x0001000100010001ull, ramp = 0x0004000300020001ull;
                const uint64_t f0 = (uint64_t)(uint16_t)f[i] * one, f1 = (uint64_t)(uint16_t)f[i + 1] * one, f2 = (uint64_t)(uint16_t)f[i + 2] * one, f3 = (uint64_t)(uint16_t)f[i + 3] * one;
                const uint64_t q0 = (uint64_t)run * one + ramp, q1 = (uint64_t)r1 * one + ramp, q2 = (uint64_t)r2 * one + ramp, q3 = (uint64_t)r3 * one + ramp;
                __builtin_memcpy(g + a - wb, &f0, 8); __builtin_memcpy(rl + a - wb, &q0, 8);
                __builtin_memcpy(g + a1 - wb, &f1, 8); __builtin_memcpy(rl + a1 - wb, &q1, 8);
                __builtin_memcpy(g + a2 - wb, &f2, 8); __builtin_memcpy(rl + a2 - wb, &q2, 8);
                __builtin_memcpy(g + a3 - wb, &f3, 8); __builtin_memcpy(rl + a3 - wb, &q3, 8);
                run = r3 + k3; if (run > 60000) run = 60000;
                a = a3 + k3; last = a; i += 4; ni = 0;
                continue;
            }
        }
        const int k = kk[i];
        if (__builtin_expect(!stv[i], 0)) { a += k; ni++; nvr = v[i] & v[i - 1]; i++; continue; }   // (nvr: its reads valid)
        int gj = 0;                                                    // (a stretch closed here to be bridged: its first)
        if (__builtin_expect(last < a, 0)) {                                             // (not read: marked; listed if after a read one)
            for (int j = last; j < a; j++) { g[j - wb] = 0; rl[j - wb] = 0; }
            if (last > 1 && a - last <= DMAW_FILL) gj = last;
            if (br && ni == 1 && nvr && last > 1 && a - last >= 4 && a - last <= DMAW_BR && nb < DMAW_NB) { sc->bs[nb] = last; sc->be[nb] = a; nb++; sc->bs[nb] = sc->be[nb] = INT32_MAX; }
            run = 0;
        }
        if (__builtin_expect(curv, 0) && k == 2 && stv[i - 1] && i + 1 < n && stv[i + 1]) {   // (not taken by default: kept out of the loop's straight path)
            // (the frequency as a straight line through the steps around: slope from the neighbours' centres)
            const float sl = (float)(f[i + 1] - f[i - 1]) / (0.5f * (float)(kk[i] + kk[i + 1]) + 0.5f * (float)(kk[i - 1] + kk[i]));
            const int32_t g0 = (int32_t)lrintf((float)f[i] - 0.5f * sl), g1 = (int32_t)lrintf((float)f[i] + 0.5f * sl);
            g[a - wb] = (int16_t)(g0 < -32768 ? -32768 : g0 > 32767 ? 32767 : g0); g[a + 1 - wb] = (int16_t)(g1 < -32768 ? -32768 : g1 > 32767 ? 32767 : g1);
        } else { const uint64_t f4 = (uint64_t)(uint16_t)f[i] * 0x0001000100010001ull; memcpy(g + a - wb, &f4, 8); }
        const uint64_t r4 = (uint64_t)run * 0x0001000100010001ull + 0x0004000300020001ull; memcpy(rl + a - wb, &r4, 8);
        if (__builtin_expect(gj > 0, 0)) {                              // (a short stretch without a valid step: a straight line between the values either side, rl stays 0)
            const int32_t ga = g[gj - 1 - wb], d = g[a - wb] - ga, L = a - gj + 1;
            for (int t = gj; t < a; t++) g[t - wb] = (int16_t)(ga + d * (t - gj + 1) / L);
        }
        run += k; if (run > 60000) run = 60000;
        a += k; last = a; ni = 0; i++;
    }
    if (i >= n && !s->tail) { for (int j = last; j < NU + 64; j++) { g[j - wb] = 0; rl[j - wb] = 0; } s->tail = 1; }
    s->fi = i; s->a = a; s->last = last; s->run = run; s->ni = ni; s->nvr = nvr; s->nb = nb;
}
// slide the window down so that native lo is at g[0] (what lies below lo is not read again); what was written is moved
static inline void dmaw_slide(dmaw_fill_t *s, struct dmaw_scratch *sc, int lo, int NU) {
    if (lo <= s->wb) return;
    const int hi = s->tail ? NU + 64 : s->last + 4;
    if (hi > lo) { memmove(sc->g, sc->g + (lo - s->wb), sizeof(int16_t) * (size_t)(hi - lo)); memmove(sc->rl, sc->rl + (lo - s->wb), sizeof(uint16_t) * (size_t)(hi - lo)); }
    s->wb = lo;
}

// ---- work
// (detail mode 5) the comb's envelope at a grid sample, local native position P (hr's index): the products of the
// chroma pass's y with the subcarrier, per native, through a 3-native box and an 8-native box (the pair's nulls at
// 7.5 and 8.4 MHz hold the products' twice-subcarrier term, 7.16 MHz, under 2 %: it would otherwise alias onto the
// grid differently on each line, and the comb would not cancel it), as prefix sums (Pr, Pi, Pw: natives below k),
// normalised by the read natives' weight in the same window (at least 10 of its 24), between the integer centres
// linearly; turned by (cr, ci) to the ring's reference (ardsp.c trk_luma_comb), in the chroma's units (kc); -32768 without
static const float dmaw_rcp24[25] = {0, 1.0f, 1.0f / 2, 1.0f / 3, 1.0f / 4, 1.0f / 5, 1.0f / 6, 1.0f / 7, 1.0f / 8, 1.0f / 9, 1.0f / 10, 1.0f / 11, 1.0f / 12,
    1.0f / 13, 1.0f / 14, 1.0f / 15, 1.0f / 16, 1.0f / 17, 1.0f / 18, 1.0f / 19, 1.0f / 20, 1.0f / 21, 1.0f / 22, 1.0f / 23, 1.0f / 24};
static inline void dmaw_cmb_put(int16_t *restrict x2, const float *Pr, const float *Pi, const float *Pw, int np, float P, float kc, float cr, float ci) {
    const float u = P - 0.5f; const int i = (int)floorf(u); const float a = u - (float)i;
    if (i < 3 || i + 6 > np - 1) { x2[0] = -32768; x2[1] = 0; return; }
    const float w0 = Pw[i + 5] - Pw[i - 3], w1 = Pw[i + 6] - Pw[i - 2];   // (whole numbers 0 .. 24: the box3 x box8 kernel's read natives)
    if (!(w0 + a * (w1 - w0) >= 10.0f)) { x2[0] = -32768; x2[1] = 0; return; }   // (under 10 of the 24 natives read: none)
    const float r0 = Pr[i + 5] - Pr[i - 3], r1 = Pr[i + 6] - Pr[i - 2], i0 = Pi[i + 5] - Pi[i - 3], i1 = Pi[i + 6] - Pi[i - 2];
    const float q0 = dmaw_rcp24[(int)w0], q1 = dmaw_rcp24[(int)w1];   // (1 / w by the table, between the two: no division)
    const float k = kc * (q0 + a * (q1 - q0)), dr = (r0 + a * (r1 - r0)) * k, di = (i0 + a * (i1 - i0)) * k;
    const float er = (dr * cr - di * ci) * ARDSP_KC, ei = (dr * ci + di * cr) * ARDSP_KC;
    const long qr = lrintf(er), qi = lrintf(ei);
    x2[0] = (int16_t)(qr < -32767 ? -32767 : qr > 32767 ? 32767 : qr); x2[1] = (int16_t)(qi < -32767 ? -32767 : qi > 32767 ? 32767 : qi);
}
static int dmaw_work(struct ardsp_dscratch *sc0, const ardsp_dplan_t *pl, const uint16_t *buf, const float *tt, ardsp_smp_t *restrict out) {
    dmaw_gate_init();
    static const ardsp_smp_t none = {0};
    const int n = pl->n, M = pl->m_pre + pl->m_main;
    for (int m = 0; m < pl->m_pre; m++) out[m] = none;
    // (detail mode 5: the comb's ring alongside the output, "none" first; the envelope where the taps are mode 5's)
    int16_t *cxo = NULL; double cmbA = 0, cmbB = 0; int64_t cxi0 = 0;
    if (pl->cx && pl->rb0) {
        cxi0 = pl->cxd ? pl->cxr : out - (const ardsp_smp_t *)pl->rb0;
        if (cxi0 >= 0 && cxi0 + (pl->cxd ? 0 : M) <= RING + RTAIL) {
            cxo = pl->cxd ? pl->cxd : pl->cx + 2 * cxi0;
            for (int m = 0; m < M; m++) { cxo[2 * m] = -32768; cxo[2 * m + 1] = 0; }
            if (!pl->cmb) cxo = NULL;
            else { cmbA = fmod(pl->sc0 - pl->kap * (double)(cxi0 + pl->m_pre), 1.0); cmbB = fmod(cmbA + pl->kap * (double)RING, 1.0); }
        }
    }
    if (pl->hold || n < 16) { for (int m = pl->m_pre; m < M; m++) out[m] = none; return M; }
    if (!sc0->w) sc0->w = calloc(1, sizeof(struct dmaw_scratch));
    struct dmaw_scratch *sc = sc0->w; if (!sc) return 0;
    DPROF0();
    const float Tn = pl->Tn, iTn = 1.0f / pl->Tn;                       // (the native period on the frame stamps' clock: dmaw_plan_samples)
    // ---- 1. records: power (for the receiver's off times), the phase advance of each step (an: 1/65536 turn), native
    // samples of each step (kk, from the times' steps). In integers as the timeline's evidence: I / Q less the DC in
    // 1/4 LSB, the IQ correction in Q15 (kept: without it the synthetic PAL 10 dB saturation 0.74 against 0.84), the
    // products in int32, their angle as dtl4's ang_s (atan2 from (|X| - |Y|) / (|X| + |Y|)); flat passes over chunks
    // of DMAW_AC that the compiler vectorises, the same arithmetic NEON and ARDSP_SCALAR.
    float *restrict a2 = sc0->a2; uint8_t *restrict kk = sc->k; int16_t *restrict an = sc->an;
    int NU; float tt0;                                                 // (buf[0]'s time)
    int16_t *restrict f = sc->f; uint8_t *restrict stv = sc->stv;
    const float wtop = pl->wtop, cw = wtop - 11.2f, U = 22.4f / 32768.0f;
    stv[0] = 0; int n3 = 0;
    if (dmaw_fuse()) {
        // ---- (ARDSP_DMAW_FUSE, the default) 1 and 2 in one pass over chunks of DMAW_AC records, the same arithmetic in
        // the same order as the passes below (ARDSP_DMAW_FUSE=0): the steps' native samples (kk) first, for the whole
        // frame (from the gaps: 4 KB read, 4 KB written); then per chunk the samples (their power a2 and the IQ), the
        // receiver's off time (dma_valid's rule, its state carried from chunk to chunk), the phase advances (an) and the
        // step values (f), so that a2 and an stay in L1 (they were 24 KB a frame written and read back through the
        // shared cache, the box's limit); then the steps' validity (stv, cz: v of a record may still be cleared by the
        // off-time rule up to nback records later, so after all chunks).
        kk[0] = 0; int32_t su = 0;
        const int nt = pl->w4c ? pl->npre : n;
        for (int i = 1; i < nt; i++) {
            float q = (tt[i] - tt[i - 1]) * iTn + 0.5f; q = q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q;
            kk[i] = (uint8_t)(int32_t)q;
        }
        tt0 = nt > 0 ? tt[0] : pl->w4tb;
        if (pl->w4c) {
            const int np = pl->npre; const uint8_t *restrict gb = (const uint8_t *)(tt + np + 1);
            if (np > 0) { float q = (pl->w4tb - tt[np - 1]) * iTn + 0.5f; q = q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q; kk[np] = (uint8_t)(int32_t)q; }
            for (int i = np + 1; i < n; i++) { const int k_ = 1 + gb[i - np]; kk[i] = (uint8_t)(k_ > 255 ? 255 : k_); }
        }
        for (int i = 1; i < n; i++) su += kk[i];
        NU = su + 1;
#ifdef DMAW_PROF_SPLIT
        DPROF(7, "w4 a kk");
#endif
        if (NU > DMAW_NN) return 0;
        int32_t Wk[4] = {0, 0, 0, 0};
        for (int k = 1; k < 4; k++) { const float P = 22.4f / (float)k; Wk[k] = (int32_t)lrintf((wtop / P - 1.0f) * 65536.0f); }
        float d1 = (pl->w4top1 - wtop) / U; d1 = d1 < 0.0f ? 0.0f : d1 > 16000.0f ? 16000.0f : d1;
        const int32_t O1 = (int32_t)lrintf(d1), W1 = Wk[1] + 2 * O1, W2 = Wk[2], W3 = Wk[3];
        const int32_t dI4 = (int32_t)lrintf(4.0f * pl->dI), dQ4 = (int32_t)lrintf(4.0f * pl->dQ), QA = (int32_t)lrintf(pl->qa * 32768.0f), QB = (int32_t)lrintf(pl->qb * 32768.0f);
        // (the off-time rule of dma_valid, as there: records low for nlow in a row start an off time, which clears the
        // nback before and lasts until ngood in a row are strong again; sixteen at once where nothing can happen)
        const float rate = 400.0f / pl->T, a2rec = pl->a2rec, a2off = 0.5f * a2rec;
        const int nlow = (int)lrintf(0.69f * rate), ngood = (int)lrintf(1.84f * rate), nback = (int)lrintf(0.92f * rate), von = a2rec > 0;
        uint8_t *restrict vw = sc0->v; int rec = 0, lowrun = 0, good = 0;
        if (!von) memset(vw, 1, (size_t)n);
        int32_t xs[DMAW_AC + 1], ys[DMAW_AC + 1]; xs[0] = ys[0] = 0;
        float a2c[DMAW_AC] __attribute__((aligned(16))); int16_t anc[DMAW_AC] __attribute__((aligned(16)));
        for (int c0 = 0; c0 < n; c0 += DMAW_AC) {
            const int c = c0 + DMAW_AC < n ? DMAW_AC : n - c0; const uint16_t *restrict B = buf + c0;
            for (int i = 0; i < c; i++) {
                const int32_t I4 = 4 * (int8_t)(B[i] & 0xff) - dI4, Q4 = 4 * (int8_t)(B[i] >> 8) - dQ4, Qc = Q4 + ((Q4 * QA + I4 * QB + 16384) >> 15);
                xs[i + 1] = I4; ys[i + 1] = Qc; a2c[i] = (float)(I4 * I4 + Qc * Qc) * (1.0f / 16);
            }
#ifdef DMAW_PROF_SPLIT
            DPROF(2, "w4 a samples");
#endif
            if (von) {
                if (c0 == 0) { int strong = 0; const int nn = n < 12 ? n : 12; for (int j = 0; j < nn; j++) strong += a2c[j] > a2rec; rec = strong < 5; }
                for (int li = 0; li < c; li++) {
                    const int i = c0 + li;
                    if (!rec && !(i & 15) && i + 16 <= n) {          // (c0 is a multiple of 16: the sixteen are in this chunk)
                        float lo = a2c[li]; for (int j = 1; j < 16; j++) lo = a2c[li + j] < lo ? a2c[li + j] : lo;
                        if (!(lo < a2off)) { lowrun = 0; __builtin_memset(vw + i, 1, 16); li += 15; continue; }
                    }
                    const float p = a2c[li]; int vi = 1;
                    if (p < a2off) {
                        if (++lowrun == nlow) { rec = 1; good = 0; for (int bk = 1; bk <= nback && i - bk >= 0; bk++) vw[i - bk] = 0; }
                    } else lowrun = 0;
                    if (rec) { if (p > a2rec) { if (++good >= ngood) rec = 0; } else good = 0; vi = 0; }
                    vw[i] = (uint8_t)vi;
                }
            }
#ifdef DMAW_PROF_SPLIT
            DPROF(8, "w4 dma_valid");
#endif
            for (int i = 0; i < c; i++) {
                const int32_t re = xs[i + 1] * xs[i] + ys[i + 1] * ys[i], im = ys[i + 1] * xs[i] - xs[i + 1] * ys[i];
                const float X = (float)re, Y = (float)im, ax = fabsf(X), ay = fabsf(Y), den = ax + ay < 0.5f ? 0.5f : ax + ay;
                const float vq = (ax - ay) / den, v2 = vq * vq;
                const float ps = 8192.0f + vq * (10381.9652f + v2 * (-3011.1773f + v2 * 827.565931f)), ph = 16384.0f - (re < 0 ? -ps : ps);
                anc[i] = (int16_t)(int32_t)(im < 0 ? -ph : ph);
            }
            xs[0] = xs[c]; ys[0] = ys[c];
#ifdef DMAW_PROF_SPLIT
            DPROF(6, "w4 a angles");
#endif
            for (int i = c0 ? 0 : 1; i < c; i++) {                      // (selects, no table: vectorised)
                const int32_t k = kk[c0 + i]; const uint32_t u = (uint16_t)(anc[i] - (k == 1 ? W1 : k == 2 ? W2 : W3));
                f[c0 + i] = (int16_t)(k == 1 ? (((int32_t)u - 32768) >> 1) + O1 : k == 2 ? (int32_t)(u >> 2) : (int32_t)((u * 21846u) >> 17) + 5461);
            }
        }
        DPROF(1, "w4 samples+angles");
        float z2 = (pl->w4z2 - cw) / U; z2 = z2 < -1.0f ? -1.0f : z2 > 16384.0f ? 16384.0f : z2;
        const int32_t Z2 = (int32_t)lrintf(z2);
        uint8_t *restrict cz = sc->cz;
        for (int i = 1; i < n; i++) {                                  // (the same values as below: f is fv, in int16's range)
            const int32_t k = kk[i], fv = f[i];
            const uint8_t sv = (uint8_t)(vw[i] & vw[i - 1] & ((uint32_t)(k - 1) < 3u));
            stv[i] = sv; cz[i] = (uint8_t)(sv & ((k == 3) | ((k == 2) & (fv < Z2))));
        }
        int i = 1;
        for (; i + 8 <= n; i += 8) {
            uint64_t a_; memcpy(&a_, cz + i, 8);
            if (a_) for (int l = 0; l < 8; l++) { sc->k3[n3] = (int16_t)(i + l); n3 += cz[i + l]; }
        }
        for (; i < n; i++) { sc->k3[n3] = (int16_t)i; n3 += cz[i]; }
    } else {
        {
            const int32_t dI4 = (int32_t)lrintf(4.0f * pl->dI), dQ4 = (int32_t)lrintf(4.0f * pl->dQ), QA = (int32_t)lrintf(pl->qa * 32768.0f), QB = (int32_t)lrintf(pl->qb * 32768.0f);
            int32_t xs[DMAW_AC + 1], ys[DMAW_AC + 1]; xs[0] = ys[0] = 0;
            for (int c0 = 0; c0 < n; c0 += DMAW_AC) {
                const int c = c0 + DMAW_AC < n ? DMAW_AC : n - c0; const uint16_t *restrict B = buf + c0;
                for (int i = 0; i < c; i++) {
                    const int32_t I4 = 4 * (int8_t)(B[i] & 0xff) - dI4, Q4 = 4 * (int8_t)(B[i] >> 8) - dQ4, Qc = Q4 + ((Q4 * QA + I4 * QB + 16384) >> 15);
                    xs[i + 1] = I4; ys[i + 1] = Qc; a2[c0 + i] = (float)(I4 * I4 + Qc * Qc) * (1.0f / 16);
                }
#ifdef DMAW_PROF_SPLIT
                DPROF(2, "w4 a samples");
#endif
                for (int i = 0; i < c; i++) {
                    const int32_t re = xs[i + 1] * xs[i] + ys[i + 1] * ys[i], im = ys[i + 1] * xs[i] - xs[i + 1] * ys[i];
                    const float X = (float)re, Y = (float)im, ax = fabsf(X), ay = fabsf(Y), den = ax + ay < 0.5f ? 0.5f : ax + ay;
                    const float vq = (ax - ay) / den, v2 = vq * vq;
                    const float ps = 8192.0f + vq * (10381.9652f + v2 * (-3011.1773f + v2 * 827.565931f)), ph = 16384.0f - (re < 0 ? -ps : ps);
                    an[c0 + i] = (int16_t)(int32_t)(im < 0 ? -ph : ph);
                }
                xs[0] = xs[c]; ys[0] = ys[c];
#ifdef DMAW_PROF_SPLIT
                DPROF(6, "w4 a angles");
#endif
            }
            an[0] = 0; kk[0] = 0; int32_t su = 0;
            // (native samples of each step from the times; the run's times made here where the plan gave its gaps (w4c))
            const int nt = pl->w4c ? pl->npre : n;
            for (int i = 1; i < nt; i++) {
                float q = (tt[i] - tt[i - 1]) * iTn + 0.5f; q = q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q;
                kk[i] = (uint8_t)(int32_t)q;
            }
            tt0 = nt > 0 ? tt[0] : pl->w4tb;
            // (the run's steps straight from the timeline's gaps, k = 1 + gap, no times rebuilt: the same steps as the times'
            // rounded differences below, ~20 us a frame less on the A55; ARDSP_DMAW_KKGAP=0: the times as before)
            static int kkgap = -1; if (kkgap < 0) kkgap = getenv("ARDSP_DMAW_KKGAP") ? atoi(getenv("ARDSP_DMAW_KKGAP")) : 1;
            if (pl->w4c && kkgap) {
                const int np = pl->npre; const uint8_t *restrict gb = (const uint8_t *)(tt + np + 1);
                if (np > 0) { float q = (pl->w4tb - tt[np - 1]) * iTn + 0.5f; q = q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q; kk[np] = (uint8_t)(int32_t)q; }
                for (int i = np + 1; i < n; i++) { const int k_ = 1 + gb[i - np]; kk[i] = (uint8_t)(k_ > 255 ? 255 : k_); }
            } else if (pl->w4c) {
                const int np = pl->npre; const uint8_t *restrict gb = (const uint8_t *)(tt + np + 1); const float tb_ = pl->w4tb, Tf = pl->w4tf;
                float tp = np ? tt[np - 1] : 0; int32_t r = -1 - gb[0];  // (r: native samples from the run's first; its own counted from -1 - gap)
                for (int c0 = np; c0 < n; c0 += 256) {                     // (in pieces: running sums with the times, then the steps)
                    const int c1 = n - c0 < 256 ? n : c0 + 256; float tc[257]; int i = c0;
                    tc[0] = tp;
#ifdef V3_NEON
                    // (eight at a time: the running sum of 1 + gap in uint16 lanes by three shifted adds, then the times as the
                    // plain C below, tb + r Tf fused)
                    const float32x4_t tbv = vdupq_n_f32(tb_); const uint16x8_t z8 = vdupq_n_u16(0);
                    for (; i + 8 <= c1; i += 8) {
                        uint16x8_t v = vaddw_u8(vdupq_n_u16(1), vld1_u8(gb + i - np));
                        v = vaddq_u16(v, vextq_u16(z8, v, 7)); v = vaddq_u16(v, vextq_u16(z8, v, 6)); v = vaddq_u16(v, vextq_u16(z8, v, 4));
                        const int32x4_t rv = vdupq_n_s32(r);
                        vst1q_f32(tc + i - c0 + 1, vfmaq_n_f32(tbv, vcvtq_f32_s32(vaddq_s32(rv, vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(v))))), Tf));
                        vst1q_f32(tc + i - c0 + 5, vfmaq_n_f32(tbv, vcvtq_f32_s32(vaddq_s32(rv, vreinterpretq_s32_u32(vmovl_high_u16(v)))), Tf));
                        r += vgetq_lane_u16(v, 7);
                    }
#endif
                    for (; i < c1; i++) { r += 1 + gb[i - np]; tc[i - c0 + 1] = tb_ + (float)r * Tf; }
                    for (int i = c0 > 0 ? c0 : 1; i < c1; i++) {
                        float q = (tc[i - c0 + 1] - tc[i - c0]) * iTn + 0.5f; q = q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q;
                        kk[i] = (uint8_t)(int32_t)q;
                    }
                    tp = tc[c1 - c0];
                }
            }
#ifdef DMAW_PROF_SPLIT
            DPROF(7, "w4 a kk");
#endif
            for (int i = 1; i < n; i++) su += kk[i];
            NU = su + 1;
        }
        if (NU > DMAW_NN) return 0;
        DPROF(1, "w4 samples+angles");
        {   // receiver's off time (as v3): rates in records
            const float rate = 400.0f / pl->T;
            dma_valid(sc0, n, pl->a2rec, (int)lrintf(0.69f * rate), (int)lrintf(1.84f * rate), (int)lrintf(0.92f * rate));
        }
#ifdef DMAW_PROF_SPLIT
        DPROF(8, "w4 dma_valid");
#endif
        // ---- 2. step values on their own alias inside the window [wtop - P, wtop) (P = 22.4 / k MHz), in int16 units
        // about the window's centre cw = wtop - 11.2 MHz (U = 22.4 / 32768 MHz, 684 Hz): with u = an - (wtop / P - 1) in
        // 1/65536 turn (the wrap of 16 bits: no floor), k = 1: (u - 32768) / 2, k = 2: u / 4, k = 3: u / 6 + 5461.33 (as
        // (u 21846) >> 17 + 5461). (Half the angle's resolution, so that a click repair has a whole window of room either
        // side: with 22.4 / 65536 the k = 1 window filled int16, and the repairs held at its ends cost 2 % more luma noise
        // at 4 - 6 dB C/N.)
        // k = 1's window is O1 units higher, [w4top1 - 22.4, w4top1) (centred on the signal): with wtop as its top too, the
        // sync edge's overshoot (up to 2 - 3 MHz over wtop, the wide filter passes it) wrapped 22.4 MHz down on a step in
        // eight or so and the tracker read that line's edge 4 - 5 grid samples late (live, 2026-12-04: the picture jumped
        // sideways). k = 2 values under w4z2 (cz) may be that overshoot 11.2 MHz down: the click pass below puts them on
        // the alias nearest their neighbours, as it does the threes.
        const uint8_t *restrict v = sc0->v;
        {
            int32_t Wk[4] = {0, 0, 0, 0};
            for (int k = 1; k < 4; k++) { const float P = 22.4f / (float)k; Wk[k] = (int32_t)lrintf((wtop / P - 1.0f) * 65536.0f); }
            float d1 = (pl->w4top1 - wtop) / U; d1 = d1 < 0.0f ? 0.0f : d1 > 16000.0f ? 16000.0f : d1;
            const int32_t O1 = (int32_t)lrintf(d1), W1 = Wk[1] + 2 * O1, W2 = Wk[2], W3 = Wk[3];
            float z2 = (pl->w4z2 - cw) / U; z2 = z2 < -1.0f ? -1.0f : z2 > 16384.0f ? 16384.0f : z2;
            const int32_t Z2 = (int32_t)lrintf(z2);
            uint8_t *restrict cz = sc->cz;
            for (int i = 1; i < n; i++) {                                  // (selects, no table: vectorised)
                const int32_t k = kk[i]; const uint32_t u = (uint16_t)(an[i] - (k == 1 ? W1 : k == 2 ? W2 : W3));
                const int32_t fv = k == 1 ? (((int32_t)u - 32768) >> 1) + O1 : k == 2 ? (int32_t)(u >> 2) : (int32_t)((u * 21846u) >> 17) + 5461;
                f[i] = (int16_t)fv;
                const uint8_t sv = (uint8_t)(v[i] & v[i - 1] & ((uint32_t)(k - 1) < 3u));
                stv[i] = sv; cz[i] = (uint8_t)(sv & ((k == 3) | ((k == 2) & (fv < Z2))));
            }
            // (the steps for the click pass, threes and the two-candidate twos: eight at a time, a word looked into only
            // where a byte is one)
            int i = 1;
            for (; i + 8 <= n; i += 8) {
                uint64_t a_; memcpy(&a_, cz + i, 8);
                if (a_) for (int l = 0; l < 8; l++) { sc->k3[n3] = (int16_t)(i + l); n3 += cz[i + l]; }
            }
            for (; i < n; i++) { sc->k3[n3] = (int16_t)i; n3 += cz[i]; }
        }
    }
    const uint8_t *restrict v = sc0->v;
    DPROF(3, "w4 freq");
    // ---- click repair (v3's median rule, ARDSP_CR=3) at low C/N; the k = 3 steps and the k = 2 steps under w4z2 (cz)
    // always, onto the alias nearest the neighbours. In the units above (the alias P = 32768 / k units); a value moved
    // out of int16 (never, in practice) is held at its end.
    {
        const int all = pl->lowcn && pl->cr >= 3; const float big = v3_cr_big, near = v3_cr_near;
        // (at low C/N every step: first, from the values as they came, whether each step with four valid neighbours is
        // near their median (the usual case: no sort, a pass the compiler vectorises); then in order, the full rule
        // only where that may not hold: the step is far, a z step, not all four neighbours valid, or one of the two
        // before was just changed. The same result as the full rule at every step: live at 14 dB that took ~300 us a
        // frame on the A55, the workers fell behind, and the dropped frames' restarts kept them behind)
        int lastc = -8;
        if (all) {
            // (whether each step needs the full rule (nd), in integers so that it vectorises: twice the distance to the
            // median of four, |2 f - (a + b + c + d - min - max)|, is a whole number, and it is within 2 big P exactly
            // where it is within floor(2 big P); P by k as selects (a k outside 1 .. 3 has stv 0). Then in order only
            // the steps with nd set, eight bytes looked at a time, and the two after a change)
            static _Thread_local uint8_t nd[DMAW_NN + 64];
            int32_t th[4] = {-1, -1, -1, -1};
            for (int k = 1; k < 4; k++) { const float P = 32768.0f / (float)k, lim = big * P; th[k] = (int32_t)floorf(2.0f * lim); }
            const int32_t th1 = th[1], th2 = th[2], th3 = th[3]; const uint8_t *restrict czp = sc->cz;
            for (int q = 1; q < n && q < 3; q++) nd[q] = stv[q];
            for (int q = 3; q + 2 < n; q++) {
                const int32_t a = f[q - 2], b = f[q - 1], c = f[q + 1], d = f[q + 2];
                const int32_t lo1 = a < b ? a : b, hi1 = a < b ? b : a, lo2 = c < d ? c : d, hi2 = c < d ? d : c;
                const int32_t mn = lo1 < lo2 ? lo1 : lo2, mx = hi1 > hi2 ? hi1 : hi2, e = 2 * (int32_t)f[q] - (a + b + c + d - mn - mx);
                const int32_t k = kk[q], lim = k == 1 ? th1 : k == 2 ? th2 : th3, ae = e < 0 ? -e : e;
                const uint8_t near4 = (uint8_t)(stv[q - 2] & stv[q - 1] & stv[q + 1] & stv[q + 2] & (czp[q] == 0) & (ae <= lim));
                nd[q] = (uint8_t)(stv[q] & (near4 ^ 1));
            }
            for (int q = n - 2 > 3 ? n - 2 : 3; q < n; q++) nd[q] = stv[q];
            memset(nd + n, 0, 8);
            for (int q = 1; q < n; ) {
                if (q - lastc > 2) {                                 // (skip to the next step that needs the rule)
                    uint64_t w; __builtin_memcpy(&w, nd + q, 8);
                    if (!w) { q += 8; continue; }
                    q += __builtin_ctzll(w) >> 3;
                    if (q >= n) break;
                } else if (!stv[q]) { q++; continue; }
                dmaw_click1(f, stv, kk, sc->cz, n, q, big, near, &lastc);
                q++;
            }
        } else for (int qi = 0; qi < n3; qi++) {                       // (else the list of threes)
            const int q = sc->k3[qi];
            if (stv[q]) dmaw_click1(f, stv, kk, sc->cz, n, q, big, near, &lastc);
        }
    }
    DPROF(4, "w4 click");
    // ---- 3. the uniform 22.4 MS/s frequency (native sample j: the mean over (j - 1, j]); rl[j]: read samples in a
    // row up to j (0: not read, filled in or nothing); a stretch not read between two read ones bridged (dmaw_fill).
    // A step writes four of each (one 8-byte store each), k of them kept: the next step or the tail writes from a + k.
    // One step of 4 - DMAW_BR native samples between two read ones whose reads are valid (only its k out of range: the
    // radio's block change, once a frame, 96 - 112 cycles = 5 - 6 native samples) is listed too (bs, be): the grid samples
    // that have no data only because their luma reaches into it are given to the picture (ARDSP_VT_PIC, below).
    // (ARDSP_DMAW_FUSE, the default: made chunk by chunk in the output pass below, just ahead of it, in a window slid
    // down as it moves on, so that g and rl stay in L1 (they were 23 KB a frame written and read back through the shared
    // cache); =0: the whole frame first, as before)
    dmaw_fill_t fs = {1, 1, 1, 0, 0, 0, 0, -16, 0};
    const int curv_ = dmaw_curv(), br_ = dmaw_br(), fuse = dmaw_fuse();
    memset(sc->g, 0, 17 * sizeof(int16_t)); memset(sc->rl, 0, 17 * sizeof(uint16_t));   // (natives -16 .. 0)
    sc->bs[0] = sc->be[0] = INT32_MAX;                                // (the list's sentinel, kept after its last)
    if (!fuse) dmaw_fill(&fs, sc, kk, f, stv, v, n, NU, curv_, br_, INT32_MAX);
    DPROF(5, "w4 native");
    // ---- 4. the grid: grid sample m at native position x = xa + m r from buf[0]'s native sample (in 2^-32 native
    // samples), in chunks of DMAW_CH native samples (their working arrays on the stack, in L1). Per chunk, natives
    // [b - DMAW_MG, e + DMAW_MG): the tracking value (357 ns box: 0.5, 1 x 7, 0.5 native samples; valid where all nine
    // are read), the chroma band ([1 2 1] / 4 on native less its box), its products with the subcarrier and their
    // running sums by blocks of four natives (dmaw_boxpass, dmaw_chromapass). Then each grid sample in [b, e): luma
    // (polyphase FIR, Q14), the tracking value (lerp in 1/32 unit), chroma (the products summed over six blocks, the
    // coherence gate).
    // (chroma: FM noise grows with f^2, and up to 11.2 MHz it filled the coherence gate's energy, which then closed on
    // the burst first under noise (colour 1.2 - 1.3 x too strong at 8 - 12 dB after the burst's gain control): hence the
    // [1 2 1]. Compensated: the native box's sinc and the [1 2 1]'s cos^2 at the subcarrier, as one factor on cu / cv
    // with the units.)
    const dmaw_fir_t *F = (const dmaw_fir_t *)pl->w4fir;
    const int Mo = M - pl->m_pre, chroma = pl->chroma;
    const int64_t R32 = llrint((double)pl->fstep / Tn * 4294967296.0), X32 = llrint(((double)pl->tr0 - (double)tt0) / Tn * 4294967296.0);
    const double fsc = pl->fsc, kf = fsc * (double)Tn / 400.0;         // (subcarrier turns a native sample)
    const double ph0 = fmod(((double)pl->t0 + (double)tt0) * (fsc / 400.0), 1.0);   // (at native sample 0: buf[0]'s time)
    const float gcomp = (float)(1.0 / (sin(M_PI * kf) / (M_PI * kf)) / (cos(M_PI * kf) * cos(M_PI * kf)));
    // (units: luma a Q14 sum of g; the tracking value 32 vt + p (vt' - vt), less the half unit; chroma: y in 2 U, R and
    // I in y x 32000 / 32768, E in y^2 / 16, so the gate's ratio (R^2 + I^2) / (W E) takes 16 (32000 / 32768)^2)
    const float kvv = U / 16384.0f, kvt = U / 32.0f, aq = 32000.0f / 32768.0f, KG = 16.0f * aq * aq, Kc = 2.0f * U * gcomp / aq;
    float ga_, gb_; { const uint32_t a_ = __atomic_load_n(&dmaw_gka_u, __ATOMIC_RELAXED), b_ = __atomic_load_n(&dmaw_gkb_u, __ATOMIC_RELAXED); memcpy(&ga_, &a_, 4); memcpy(&gb_, &b_, 4); }
    const int gdef_ = ga_ == 6.67f && gb_ == 1.334f;
    double cl[8], sl[8]; for (int l = 0; l < 8; l++) { cl[l] = cos(2 * M_PI * kf * l); sl[l] = sin(2 * M_PI * kf * l); }
    const int16_t rr = (int16_t)lrint(32767.0 * cos(16 * M_PI * kf)), ri = (int16_t)lrint(-32767.0 * sin(16 * M_PI * kf));
    enum { CH = DMAW_CH, MG = DMAW_MG, LN = DMAW_CH + 2 * DMAW_MG + 16 };
    int16_t vt16[LN] __attribute__((aligned(16))), hr16[LN + 16] __attribute__((aligned(16))), ok16[LN + 16] __attribute__((aligned(16)));
    dmaw_q4 BP[LN / 4 + 12]; float CU[LN / 4 + 8] __attribute__((aligned(16))), CV[LN / 4 + 8] __attribute__((aligned(16)));
    for (int t = 0; t < 8; t++) hr16[t] = ok16[t] = 0;                // (native lo - 1: none; the [1 2 1] at lo reads it)
    unsigned pc = 0; int m = 0; int64_t Xm = X32;
    const int32_t *const bs = sc->bs, *const be = sc->be; int qb = 0;   // (the block-change stretches, in order; a sentinel)
    // (the ring's units straight from the integers, no float a sample (on the in-order A55 a float conversion chain a
    // sample cost +30 us a frame): vt = 1024 cw + (1024 U / 32) X, vv = 1024 cw + (1024 U / 16384) L in 2^-36 fixed
    // point, rounded half up; chroma: the windows' table in int16 once a chunk (smp_q16n))
    const int64_t A36 = llrint(1024.0 * (double)cw * 68719476736.0), KT = llrint(1024.0 * (double)kvt * 68719476736.0), KL = llrint(1024.0 * (double)kvv * 68719476736.0);
    int16_t CUq[LN / 4 + 8] __attribute__((aligned(16))), CVq[LN / 4 + 8] __attribute__((aligned(16)));
    float CPr[LN + 24], CPi[LN + 24], CPw[LN + 24]; int ncp = 0;    // (mode 5: the products' box3 prefix sums, dmaw_cmb_put)
    const float kc5 = 2.0f * U * gcomp;
    float CTr[LN + 24], CTi[LN + 24];                                  // (mode 5: the subcarrier's conjugate t natives on, e^(-j 2 pi kf t))
    if (cxo) { double cr = 1, ci = 0; const double rc = cos(2 * M_PI * kf), rs = -sin(2 * M_PI * kf);
        for (int t = 0; t < LN + 24; t++) { CTr[t] = (float)cr; CTi[t] = (float)ci; const double nr = cr * rc - ci * rs; ci = cr * rs + ci * rc; cr = nr; } }
    const float cAr = (float)cos(2 * M_PI * cmbA), cAi = (float)sin(2 * M_PI * cmbA), cBr = (float)cos(2 * M_PI * cmbB), cBi = (float)sin(2 * M_PI * cmbB);
    const int64_t cxw = RING - (cxi0 + pl->m_pre);                    // (output m from here on lies past the ring's end: its reference cmbB)
#ifdef V3_NEON
    const int kq32 = KL > 0 && KL <= INT32_MAX && KT > 0 && KT <= INT32_MAX;   // (the four-at-once path multiplies 32 x 32 bits)
#endif
    for (int b = DMAW_L + 4; b < NU && m < Mo; b += CH) {
        const int e = b + CH < NU ? b + CH : NU, lo = b - MG;
        if (fuse) { dmaw_slide(&fs, sc, lo - 8, NU); dmaw_fill(&fs, sc, kk, f, stv, v, n, NU, curv_, br_, e + 48); }   // (reads reach e + 34)
        if ((int)((Xm + (1 << 26)) >> 32) >= e) continue;             // (no grid sample in this chunk: next)
        const int16_t *const gl = sc->g + (lo - fs.wb); const uint16_t *const rll = sc->rl + (lo - fs.wb);   // (native lo + t at [t])
        // (local index t: native lo + t; hr16 and ok16 eight further, room for the [1 2 1]'s t - 1)
        const int nl = (e + MG - lo + 7) & ~7;
#ifdef DMAW_PROF_SPLIT
        DPROF(9, "w4 output");
#endif
        dmaw_boxpass(gl, rll, nl + 8, vt16, hr16 + 8, ok16 + 8);
#ifdef DMAW_PROF_SPLIT
        DPROF(10, "w4 p boxpass");
#endif
        if (chroma) {
            int16_t zr[8], zi[8];
            const double w0 = 2 * M_PI * fmod(ph0 + kf * (double)lo, 1.0), cb = cos(w0), sb = sin(w0);
            for (int l = 0; l < 8; l++) { zr[l] = (int16_t)lrint(32000.0 * (cb * cl[l] - sb * sl[l])); zi[l] = (int16_t)lrint(-32000.0 * (sb * cl[l] + cb * sl[l])); }
            dmaw_chromapass(hr16 + 8, ok16 + 8, nl, zr, zi, rr, ri, BP);
#ifdef DMAW_PROF_SPLIT
            DPROF(11, "w4 p chromapass");
#endif
            for (int q = nl / 4 + 1; q < nl / 4 + 10; q++) BP[q] = BP[nl / 4];   // (the windows past the end: read, not used)
            if (gdef_) dmaw_gate(BP, nl / 4 - 5, KG, Kc, CU, CV); else dmaw_gate_v(BP, nl / 4 - 5, KG, Kc, ga_, gb_, CU, CV);
            const int nq = (nl / 4 - 5 + 3) & ~3;                     // (what the gate wrote)
            smp_q16n(CU, ARDSP_KC, CUq, nq); smp_q16n(CV, ARDSP_KC, CVq, nq);
            if (cxo) {
                // (per native t = 0 .. nt - 1: y as the chroma pass's ([1 2 1] of hr where three are read), its products
                // with the subcarrier's conjugate (turned a native, from the chunk's start in double), the 3-native box
                // and its prefix sums CP[t + 1] (from t = 1), all in one pass; the read count's prefix CPw is whole numbers)
                const int nt = nl + 6;
                const double w0 = 2 * M_PI * fmod(ph0 + kf * (double)lo, 1.0);
                const float br = (float)cos(w0), bi = (float)-sin(w0);
                const int16_t *const h_ = hr16 + 8, *const k_ = ok16 + 8;
                float ar = 0, ai = 0, aw = 0, sr = 0, si = 0, sw = 0, pr_ = 0, pi_ = 0, pw_ = 0;   // (running: the products at t - 1 and t, the prefix)
                CPr[0] = CPi[0] = CPw[0] = 0; CPr[1] = CPi[1] = CPw[1] = 0;
                for (int t = 0; t < nt; t++) {
                    const float w = (float)((k_[t - 1] & k_[t] & k_[t + 1]) & 1);
                    const float y = w * 0.25f * ((float)h_[t - 1] + 2.0f * (float)h_[t] + (float)h_[t + 1]);
                    const float zr_ = br * CTr[t] - bi * CTi[t], zi_ = br * CTi[t] + bi * CTr[t];
                    const float yr = y * zr_, yi = y * zi_;
                    if (t >= 2) { sr += ar + pr_ + yr; si += ai + pi_ + yi; sw += aw + pw_ + w; CPr[t] = sr; CPi[t] = si; CPw[t] = sw; }   // (box3 centred on t - 1)
                    ar = pr_; ai = pi_; aw = pw_; pr_ = yr; pi_ = yi; pw_ = w;
                }
                ncp = nt;
            }
        }
#ifdef DMAW_PROF_SPLIT
        DPROF(16, "w4 p gate+q16");
#endif
        for (; m < Mo; m++, Xm += R32) {
            ardsp_smp_t *const o = &out[pl->m_pre + m];
#ifdef V3_NEON
            // (four grid samples at once where all four lie in this chunk and have data: the luma sums as one vector,
            // vt / vv by 32 x 32 -> 64-bit multiplies, saturating narrows (= the clamps below), one 48-byte store; the
            // same integers as the one-sample code, without its scalar chain a sample)
            if (m + 4 <= Mo && kq32) {
                const int64_t Y0 = Xm + (1 << 26), Y1 = Y0 + R32, Y2 = Y1 + R32, Y3 = Y2 + R32;
                const int j0 = (int)(Y0 >> 32), j1 = (int)(Y1 >> 32), j2 = (int)(Y2 >> 32), j3 = (int)(Y3 >> 32);
                // (rl counts up by one a native within a read stretch and is 0 outside: all four >= 10 is the last one >= 10 plus
                // the span, as no stretch can restart and reach 10 within the four)
                if (j3 < e && j0 >= DMAW_L + 4 && j3 + DMAW_L + 4 < NU && rll[j3 + 5 - lo] >= 10 + j3 - j0) {
                    const int p0 = (int)((Y0 >> 27) & (DMAW_NP - 1)), p1 = (int)((Y1 >> 27) & (DMAW_NP - 1)), p2 = (int)((Y2 >> 27) & (DMAW_NP - 1)), p3 = (int)((Y3 >> 27) & (DMAW_NP - 1));
                    const int32x4_t s0 = dmaw_luma4(F->hq[p0], gl + (j0 - lo) - DMAW_L + 1), s1 = dmaw_luma4(F->hq[p1], gl + (j1 - lo) - DMAW_L + 1);
                    const int32x4_t s2 = dmaw_luma4(F->hq[p2], gl + (j2 - lo) - DMAW_L + 1), s3 = dmaw_luma4(F->hq[p3], gl + (j3 - lo) - DMAW_L + 1);
                    const int32x4_t Lv = vpaddq_s32(vpaddq_s32(s0, s1), vpaddq_s32(s2, s3));
                    const int t0 = j0 - lo, t1 = j1 - lo, t2 = j2 - lo, t3 = j3 - lo;
                    int32x4_t Xv = vdupq_n_s32(32 * vt16[t0] - 16 + p0 * (vt16[t0 + 1] - vt16[t0]));
                    Xv = vsetq_lane_s32(32 * vt16[t1] - 16 + p1 * (vt16[t1 + 1] - vt16[t1]), Xv, 1);
                    Xv = vsetq_lane_s32(32 * vt16[t2] - 16 + p2 * (vt16[t2 + 1] - vt16[t2]), Xv, 2);
                    Xv = vsetq_lane_s32(32 * vt16[t3] - 16 + p3 * (vt16[t3 + 1] - vt16[t3]), Xv, 3);
                    const int64x2_t c36 = vdupq_n_s64(A36 + (1ll << 35));
                    const int16x4_t qv = vqmovn_s32(vcombine_s32(vqmovn_s64(vshrq_n_s64(vmlal_s32(c36, vget_low_s32(Lv), vdup_n_s32((int32_t)KL)), 36)),
                                                                 vqmovn_s64(vshrq_n_s64(vmlal_high_s32(c36, Lv, vdupq_n_s32((int32_t)KL)), 36))));
                    const int16x4_t qt = vqmovn_s32(vcombine_s32(vqmovn_s64(vshrq_n_s64(vmlal_s32(c36, vget_low_s32(Xv), vdup_n_s32((int32_t)KT)), 36)),
                                                                 vqmovn_s64(vshrq_n_s64(vmlal_high_s32(c36, Xv, vdupq_n_s32((int32_t)KT)), 36))));
                    int16x4_t cu4 = vdup_n_s16(0), cv4 = vdup_n_s16(0);
                    if (chroma) {
                        const int b0_ = (t0 + (p0 >= DMAW_NP / 2) - 10) >> 2, b1_ = (t1 + (p1 >= DMAW_NP / 2) - 10) >> 2;
                        const int b2_ = (t2 + (p2 >= DMAW_NP / 2) - 10) >> 2, b3_ = (t3 + (p3 >= DMAW_NP / 2) - 10) >> 2;
                        cu4 = vld1_lane_s16(CUq + b0_, cu4, 0); cu4 = vld1_lane_s16(CUq + b1_, cu4, 1); cu4 = vld1_lane_s16(CUq + b2_, cu4, 2); cu4 = vld1_lane_s16(CUq + b3_, cu4, 3);
                        cv4 = vld1_lane_s16(CVq + b0_, cv4, 0); cv4 = vld1_lane_s16(CVq + b1_, cv4, 1); cv4 = vld1_lane_s16(CVq + b2_, cv4, 2); cv4 = vld1_lane_s16(CVq + b3_, cv4, 3);
                        if (cxo) {
                            const int tq[4] = {t0, t1, t2, t3}, pq[4] = {p0, p1, p2, p3};
                            for (int u = 0; u < 4; u++) { const int w_ = m + u >= cxw; dmaw_cmb_put(cxo + 2 * (pl->m_pre + m + u), CPr, CPi, CPw, ncp, (float)tq[u] + (float)pq[u] * (1.0f / DMAW_NP), kc5, w_ ? cBr : cAr, w_ ? cBi : cAi); }
                        }
                    }
                    uint16x4_t rn = vdup_n_u16(0);
                    rn = vld1_lane_u16(rll + (j0 - lo) + DMAW_L, rn, 0); rn = vld1_lane_u16(rll + (j1 - lo) + DMAW_L, rn, 1); rn = vld1_lane_u16(rll + (j2 - lo) + DMAW_L, rn, 2); rn = vld1_lane_u16(rll + (j3 - lo) + DMAW_L, rn, 3);
                    const uint16x4_t ok4 = vbsl_u16(vclt_u16(rn, vdup_n_u16(2 * DMAW_L)), vdup_n_u16(3), vdup_n_u16(1));   // (nearfill: 3)
                    static const uint16_t inc4[4] = {1, 2, 3, 4};
                    const uint16x4_t pc4 = vadd_u16(vdup_n_u16((uint16_t)pc), vld1_u16(inc4));
                    uint32x4x3_t w;
                    w.val[0] = vreinterpretq_u32_s16(vzip1q_s16(vcombine_s16(qt, qt), vcombine_s16(qv, qv)));
                    w.val[1] = vreinterpretq_u32_s16(vzip1q_s16(vcombine_s16(cu4, cu4), vcombine_s16(cv4, cv4)));
                    w.val[2] = vreinterpretq_u32_u16(vzip1q_u16(vcombine_u16(ok4, ok4), vcombine_u16(pc4, pc4)));
                    vst3q_u32((uint32_t *)(void *)o, w);
                    pc += 4; m += 3; Xm += 3 * R32;                       // (the loop adds the fourth)
                    continue;
                }
            }
#endif
            const int64_t Xr = Xm + (1 << 26); const int i0 = (int)(Xr >> 32), p = (int)((Xr >> 27) & (DMAW_NP - 1));
            if (i0 >= e) break;
            // (data at the point: the box's nine samples read around both natives either side; near a fill: one not
            // read within the luma's reach)
            if (i0 < DMAW_L + 4 || i0 + DMAW_L + 4 >= NU) { *o = none; o->pc = (uint16_t)pc; continue; }
            int pic = 0;                                              // (no data, but a picture: ARDSP_VT_PIC)
            if (rll[i0 - lo + 5] < 10) {
                // (only a block-change stretch [bs, be) within the luma's reach, natives i0 - L + 1 .. i0 + L, and every
                // other native there read: the picture from the straight line through it (g) and the chroma windows
                // around, which leave the stretch out; the tracker's timing does not see it)
                while (be[qb] <= i0 - DMAW_L + 1) qb++;
                const int32_t s_ = bs[qb], e_ = be[qb];
                pic = s_ <= i0 + DMAW_L && (e_ > i0 + DMAW_L || rll[i0 - lo + DMAW_L] >= i0 + DMAW_L - e_ + 1)
                      && (s_ <= i0 - DMAW_L + 1 || rll[s_ - 1 - lo] >= s_ - (i0 - DMAW_L + 1));
                if (!pic) { *o = none; o->pc = (uint16_t)pc; continue; }
            }
            const int nearfill = rll[i0 - lo + DMAW_L] < 2 * DMAW_L;
            const int64_t L = dmaw_luma(F->hq[p], gl + (i0 - lo) - DMAW_L + 1);
            const int ti = i0 - lo;
            const int64_t X = 32 * vt16[ti] - 16 + p * (vt16[ti + 1] - vt16[ti]);
            const int64_t qv = (A36 + KL * L + (1ll << 35)) >> 36, qt = (A36 + KT * X + (1ll << 35)) >> 36;
            o->vv = (int16_t)(qv < -32768 ? -32768 : qv > 32767 ? 32767 : qv); o->vt = (int16_t)(qt < -32768 ? -32768 : qt > 32767 ? 32767 : qt);
            // (chroma: the window of six blocks (24 natives, 1.07 us) whose centre is nearest the point, within 1.5 natives;
            // each grid sample its own (no longer every other held, ARDSP_DMAW_CH2: the table per window costs less))
            if (chroma) { const int bw = (ti + (p >= DMAW_NP / 2) - 10) >> 2; o->cu = CUq[bw]; o->cv = CVq[bw]; } else o->cu = o->cv = 0;
            if (cxo) { const int w_ = m >= cxw; dmaw_cmb_put(cxo + 2 * (pl->m_pre + m), CPr, CPi, CPw, ncp, (float)ti + (float)p * (1.0f / DMAW_NP), kc5, w_ ? cBr : cAr, w_ ? cBi : cAi); }
            if (pic) { o->vt = ARDSP_VT_PIC; o->ok = 0; o->pc = (uint16_t)pc; continue; }
            pc++;
            o->pc = (uint16_t)pc; o->ok = (uint16_t)(nearfill ? 3 : 1);
        }
    }
    for (; m < Mo; m++) { ardsp_smp_t *o = &out[pl->m_pre + m]; *o = none; o->pc = (uint16_t)pc; }
    DPROF(9, "w4 output");
    return M;
}
