// firdes_test: the DMA wide luma FIR design (engine/dma_wide.inc dmaw_design) against a trig-free version.
// The inner sum is over q of T[q] cos(pi q K / 65536) with K = 32 (j - L + 1) - p an integer, so the cosine of each
// (q, K) is a table entry cos(2 pi ((q K) mod 131072) / 131072); built once (a quarter wave, 32769 cos calls), every
// design after that is 1.57 M table look-ups and multiply-adds. Compares the Q14 taps (hq, what the work uses) bit for
// bit and the float taps' largest difference, for the receiver's luma filters (sharpness gains 0.5 .. 1.2, PAL / NTSC).
//   cc -O3 -o firdes_test firdes_test.c -lm && ./firdes_test
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#define V3_READ_CYC 46.0f
#define DMAW_L 12
#define DMAW_NP 32
typedef struct { float a5, b5, c5; int pal; float h[DMAW_NP][2 * DMAW_L]; int16_t hq[DMAW_NP][2 * DMAW_L]; } fir_t;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void design_old(fir_t *F) {                // (dma_wide.inc at 2876820, unchanged)
    const double fsr = 400.0 / V3_READ_CYC, sc = F->pal ? 4.43361875 / 3.579545 : 1.0;
    const double fa = 4.0 * sc, fb = 4.9 * sc;
    enum { NFq = 2048 }; static double T[NFq + 1];
    for (int q = 0; q <= NFq; q++) {
        const double f = 11.2 * q / NFq, fx = f / sc, x = 2 * M_PI * fx / fsr;
        double t = F->c5 + 2 * F->b5 * cos(x) + 2 * F->a5 * cos(2 * x);
        if (f > fa) t *= f >= fb ? 0 : 0.5 * (1 + cos(M_PI * (f - fa) / (fb - fa)));
        const double bx = M_PI * f / 22.4; t /= f > 0 ? sin(bx) / bx : 1;
        T[q] = t;
    }
    for (int p = 0; p < DMAW_NP; p++) {
        double s = 0, hh[2 * DMAW_L];
        for (int j = 0; j < 2 * DMAW_L; j++) {
            const double tn = (double)(j - DMAW_L + 1) - (double)p / DMAW_NP;
            double a = 0;
            for (int q = 0; q <= NFq; q++) a += (q == 0 || q == NFq ? 0.5 : 1.0) * T[q] * cos(2 * M_PI * (11.2 * q / NFq) * tn / 22.4);
            const double w = fabs(tn) < DMAW_L ? 0.5 * (1 + cos(M_PI * tn / DMAW_L)) : 0;
            hh[j] = a * w; s += hh[j];
        }
        for (int j = 0; j < 2 * DMAW_L; j++) F->h[p][j] = (float)(hh[j] / s);
        int32_t sq = 0; int jm = 0;
        for (int j = 0; j < 2 * DMAW_L; j++) { F->hq[p][j] = (int16_t)lrint(hh[j] / s * 16384.0); sq += F->hq[p][j]; if (fabs(hh[j]) > fabs(hh[jm])) jm = j; }
        F->hq[p][jm] = (int16_t)(F->hq[p][jm] + 16384 - sq);
    }
}

// cos(2 pi i / 131072), i any integer: from a quarter-wave table
enum { CN = 131072 };
static double cq[CN / 4 + 1];
static void cos_init(void) { static int done; if (done) return; done = 1; for (int i = 0; i <= CN / 4; i++) cq[i] = cos(2 * M_PI * i / CN); }
static inline double cos_i(int64_t i) {
    i %= CN; if (i < 0) i += CN;
    if (i <= CN / 4) return cq[i];
    if (i <= CN / 2) return -cq[CN / 2 - i];
    if (i <= 3 * CN / 4) return -cq[i - CN / 2];
    return cq[CN - i];
}
static void design_new(fir_t *F) {
    cos_init();
    const double fsr = 400.0 / V3_READ_CYC, sc = F->pal ? 4.43361875 / 3.579545 : 1.0;
    const double fa = 4.0 * sc, fb = 4.9 * sc;
    enum { NFq = 2048 }; double T[NFq + 1];
    for (int q = 0; q <= NFq; q++) {
        const double f = 11.2 * q / NFq, fx = f / sc, x = 2 * M_PI * fx / fsr;
        double t = F->c5 + 2 * F->b5 * cos(x) + 2 * F->a5 * cos(2 * x);
        if (f > fa) t *= f >= fb ? 0 : 0.5 * (1 + cos(M_PI * (f - fa) / (fb - fa)));
        const double bx = M_PI * f / 22.4; t /= f > 0 ? sin(bx) / bx : 1;
        T[q] = (q == 0 || q == NFq ? 0.5 : 1.0) * t;
    }
    for (int p = 0; p < DMAW_NP; p++) {
        double s = 0, hh[2 * DMAW_L];
        for (int j = 0; j < 2 * DMAW_L; j++) {
            const double tn = (double)(j - DMAW_L + 1) - (double)p / DMAW_NP;
            const int64_t K = 32 * (j - DMAW_L + 1) - p;             // (tn = K / 32: the angle 2 pi q K / 131072)
            double a = 0; int64_t idx = 0;
            for (int q = 0; q <= NFq; q++, idx += K) a += T[q] * cos_i(idx);
            const double w = fabs(tn) < DMAW_L ? 0.5 * (1 + cos(M_PI * tn / DMAW_L)) : 0;
            hh[j] = a * w; s += hh[j];
        }
        for (int j = 0; j < 2 * DMAW_L; j++) F->h[p][j] = (float)(hh[j] / s);
        int32_t sq = 0; int jm = 0;
        for (int j = 0; j < 2 * DMAW_L; j++) { F->hq[p][j] = (int16_t)lrint(hh[j] / s * 16384.0); sq += F->hq[p][j]; if (fabs(hh[j]) > fabs(hh[jm])) jm = j; }
        F->hq[p][jm] = (int16_t)(F->hq[p][jm] + 16384 - sq);
    }
}
static void calc_l5(double G, float *o) {           // (frame_v3.inc v3_calc_l5)
    const double fsr = 400.0 / V3_READ_CYC, w0 = 2 * M_PI * 3.579545 / fsr, w1 = 2 * M_PI * 2.0 / fsr;
    const double p0 = 2 - 2 * cos(w0), q0 = 2 - 2 * cos(2 * w0), p1 = 2 - 2 * cos(w1), q1 = 2 - 2 * cos(2 * w1);
    const double a = ((1 - G) * p0 - p1) / (q1 * p0 - q0 * p1), b = (1 - q0 * a) / p0;
    o[0] = (float)a; o[1] = (float)b; o[2] = (float)(1 - 2 * a - 2 * b);
}
int main(void) {
    const double G[] = {0.5, 0.6, 0.7, 0.75, 0.8, 0.85, 0.9, 0.95, 1.0, 1.1, 1.2};
    int bad = 0; double t_old = 0, t_new = 0, maxdh = 0; int n = 0;
    double c0 = now(); cos_init(); const double t_tab = now() - c0;
    for (unsigned g = 0; g < sizeof G / sizeof G[0]; g++) for (int pal = 0; pal < 2; pal++) {
        float o[3]; calc_l5(G[g], o);
        static fir_t A, B; memset(&A, 0, sizeof A); memset(&B, 0, sizeof B);
        A.a5 = B.a5 = o[0]; A.b5 = B.b5 = o[1]; A.c5 = B.c5 = o[2]; A.pal = B.pal = pal;
        double t0 = now(); design_old(&A); double t1 = now(); design_new(&B); double t2 = now();
        t_old += t1 - t0; t_new += t2 - t1; n++;
        const int same = !memcmp(A.hq, B.hq, sizeof A.hq); bad += !same;
        for (int p = 0; p < DMAW_NP; p++) for (int j = 0; j < 2 * DMAW_L; j++) { const double d = fabs((double)A.h[p][j] - B.h[p][j]); if (d > maxdh) maxdh = d; }
        printf("G %.2f %s: hq %s\n", G[g], pal ? "PAL " : "NTSC", same ? "identical" : "DIFFERENT");
    }
    printf("%d designs: old %.2f ms a design, new %.3f ms a design (+ table once %.2f ms); float taps max |diff| %.2e; %d differ\n",
           n, 1e3 * t_old / n, 1e3 * t_new / n, 1e3 * t_tab, maxdh, bad);
    return bad != 0;
}
