// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// dmaperf: CPU cost of the DMA stream's stage 1 (engine/frame_dma.inc) on a recording of AADR records (aadmarec, the
// receiver's "rec" hook, rxbench syn ... dma). Single thread, frame by frame as the engine's reader and one worker
// would: the plan, the work, the tracker (ardsp_push_block), each timed; with -DARDSP_DMA_PROF also the work's own
// passes. Prints microseconds per frame (a frame is 4032 reads = 250 us of signal) and a checksum of the grid samples,
// so that two builds (NEON / -DARDSP_SCALAR, before / after) can be compared bit for bit.
//   dmaperf REC.bin [repeat] [max_frames]      (env DMAPERF_FS: grid rate, 8.4e6; ARDSP_DMAW=1: wide on the timeline, dma_wide.inc)
// DMAPERF_RING=1: as the engine, the work writes straight into the tracker's ring and the tracker only consumes (no
// copy into the ring, ardsp_push_block's, in the tracker's time); the checksum is the same.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ardsp.h"

#ifdef ARDSP_DMA_PROF
extern double ardsp_dma_prof[32]; extern const char *ardsp_dma_prof_name[32];
#endif
static double now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e6 + t.tv_nsec / 1e3; }
static uint64_t fields; static uint32_t fck = 2166136261u; static ardsp_t *cur_d;   // (fck: FNV-1a over every field's luma and chroma, the tracker's output)
static void on_field(void *u, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)pal; (void)line_us; (void)parity; (void)no; fields++;
    if (!cur_d) return;
    const uint8_t *c = ardsp_field_chroma(cur_d);
    for (size_t i = 0; i < (size_t)lines * ARDSP_COLS; i++) { fck = (fck ^ luma[i]) * 16777619u; fck = (fck ^ c[i]) * 16777619u; }
}
int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: dmaperf REC.bin [repeat] [max_frames]\n"); return 2; }
    const int rep = argc > 2 ? atoi(argv[2]) : 1, maxf = argc > 3 ? atoi(argv[3]) : 1 << 30;
    FILE *in = fopen(argv[1], "rb"); if (!in) { perror(argv[1]); return 1; }
    fseek(in, 0, SEEK_END); const long sz = ftell(in); fseek(in, 0, SEEK_SET);
    uint8_t *all = malloc((size_t)sz); if (!all || fread(all, 1, (size_t)sz, in) != (size_t)sz) { fprintf(stderr, "read failed\n"); return 1; }
    fclose(in);
    ardsp_dscratch_t *sc = ardsp_dma_scratch_new();
    static uint16_t buf[4096 + 72]; static float tt[4096 + 72]; static ardsp_smp_t out[16384], empty[4096];
    double t_plan = 0, t_work = 0, t_trk = 0, t_ev = 0, sig_us = 0; uint64_t nfr = 0, reads = 0, kept = 0, grid = 0, wide = 0;
    // (DMAPERF_DROP=P: P per mille of the frames dropped at random before the plan, as the engine does when its block queue
    // is full; DMAPERF_DROP_SEED. Printed: the C/N the tracker measures, and the frames' plan / work / tracker times by size)
    const int dropp = getenv("DMAPERF_DROP") ? atoi(getenv("DMAPERF_DROP")) : 0; uint32_t drs = getenv("DMAPERF_DROP_SEED") ? (uint32_t)atoi(getenv("DMAPERF_DROP_SEED")) : 1;
    uint64_t ndrop = 0; double cn_s = 0; uint64_t cn_n = 0;
    static float fpl[1 << 20], fwk[1 << 20], ftr[1 << 20]; uint64_t nfs = 0;
    uint32_t ck = 2166136261u;
    // (DMAPERF_AUDIO=FILE: the sound subcarrier (engine/dma_audio.inc; DMAPERF_AUDIO_KHZ, 6500) decoded into FILE, 48 kHz
    // mono 16-bit raw; its reader's time printed. The work's time then holds the workers' part)
    FILE *auf = getenv("DMAPERF_AUDIO") ? fopen(getenv("DMAPERF_AUDIO"), "wb") : NULL; double t_au = 0; uint64_t au_n = 0;
    if (auf) ardsp_audio_set(getenv("DMAPERF_AUDIO_KHZ") ? atoi(getenv("DMAPERF_AUDIO_KHZ")) : 6500);
    for (int r = 0; r < rep; r++) {
        ardsp_t *d = ardsp_new(getenv("DMAPERF_FS") ? atof(getenv("DMAPERF_FS")) : 8.4e6, on_field, NULL, NULL); cur_d = r == 0 && getenv("DMAPERF_FCK") ? d : NULL;   /* (DMAPERF_FCK=1: the fields checksum, in the tracker time) */   // (DMAPERF_FS: the grid rate; DMA wide on the timeline: 11.2e6)
        static ardsp_tbd_t tbd; memset(&tbd, 0, sizeof tbd);
        int nf = 0;
        for (long off = 0; off + 16 <= sz && nf < maxf; ) {
            uint32_t h[2]; memcpy(h, all + off, 8);
            if (h[0] != 0x52444141u || off + 16 + (long)h[1] > sz) break;
            const uint8_t *p = all + off + 16; const int len = (int)h[1]; off += 16 + len;
            ardsp_dmahdr_t dh; const uint16_t *s;
            if (!ardsp_dma_parse(p, len, &dh, &s)) continue;
            { static ardsp_dmal4_t l4; ardsp_dma_l4(&l4, &dh); }
            if (dropp > 0) { drs = drs * 1664525u + 1013904223u; if ((int)((drs >> 8) % 1000u) < dropp) { ndrop++; continue; } }
            ardsp_dplan_t pl;
            // (DMAPERF_EV=1: the plan in two calls, the evidence timed apart: the reader thread's share)
            static int two = -1; static ardsp_dmaev_t *ev; if (two < 0) { two = getenv("DMAPERF_EV") && atoi(getenv("DMAPERF_EV")); if (two) ev = ardsp_dmaev_new(); }
            const double a0 = now_us();
            if (two) ardsp_dma_evidence(&dh, s, ev);
            const double a = now_us(); t_ev += a - a0;
            const int m = two ? ardsp_dma_plan_ev(d, &tbd, &dh, s, ev, &pl, buf, tt, 4096 + 72) : ardsp_dma_plan(d, &tbd, &dh, s, &pl, buf, tt, 4096 + 72);
            const double b = now_us();
            int mw = 0;
            if (getenv("DMAPERF_NOCHROMA")) pl.chroma = 0;                 // (experiments: parts of the work off)
            if (getenv("DMAPERF_VS")) pl.vsmooth = atoi(getenv("DMAPERF_VS"));
            static int ring = -1; if (ring < 0) ring = getenv("DMAPERF_RING") && atoi(getenv("DMAPERF_RING"));
            const ardsp_smp_t *wo = out; int64_t st = 0;
            if (ring) {                                                    // (the engine: fill blocks, then the frame's block, in ring order)
                for (int left = pl.fill; left > 0; ) {
                    const int k = left > 4096 ? 4096 : left; const int64_t f0 = ardsp_ring_reserve(d, k);
                    ardsp_ring_fill_empty(d, f0, k); ardsp_ring_commit(d, f0, k); ardsp_consume(d, f0, k); left -= k;
                }
                if (m > 0) { st = ardsp_ring_reserve(d, m); ardsp_smp_t *ro = ardsp_ring_ptr(d, st); mw = ardsp_dma_work(sc, &pl, buf, tt, ro); ardsp_ring_commit(d, st, m); wo = ro; }
            } else if (m > 0) mw = ardsp_dma_work(sc, &pl, buf, tt, out);
            const double c = now_us();
            if (ring) { if (m > 0) ardsp_consume(d, st, m); }
            else {
                for (int left = pl.fill; left > 0; ) { const int k = left > 4096 ? 4096 : left; ardsp_push_block(d, empty, k); left -= k; }
                if (m > 0) ardsp_push_block(d, out, mw);
            }
            const double e = now_us();
            if (auf) { static int16_t pcm[4096]; ardsp_audio_done(&pl); int k_; for (;;) { const double u0 = now_us(); k_ = ardsp_audio_read(pcm, 4096); t_au += now_us() - u0; if (k_ <= 0) break; if (r == 0) fwrite(pcm, 2, (size_t)k_, auf); au_n += (uint64_t)k_; } }
            t_plan += b - a; t_work += c - b; t_trk += e - c;
            if (nfs < (1u << 20)) { fpl[nfs] = (float)(b - a); fwk[nfs] = (float)(c - b); ftr[nfs] = (float)(e - c); nfs++; }
            if ((nfr & 63) == 0) { ardsp_stats_t st_; ardsp_stats(d, &st_); if (st_.cn_db > 0) { cn_s += st_.cn_db; cn_n++; } }
            {   // (DMAPERF_FT=n: each of the first n frames' times, us: evidence, plan (FIR design included), work, tracker)
                static int ft = -1; if (ft < 0) ft = getenv("DMAPERF_FT") ? atoi(getenv("DMAPERF_FT")) : 0;
                if (r == 0 && nf < ft) fprintf(stderr, "ft %d ev %.1f plan %.1f work %.1f trk %.1f fill %d m %d\n", nf, a - a0, b - a, c - b, e - c, pl.fill, m);
            }
            nfr++; nf++; reads += dh.k; kept += pl.n > pl.npre ? (uint64_t)(pl.n - pl.npre) : 0; grid += (uint64_t)mw; wide += pl.wide;
            sig_us += dh.k * (double)pl.T / 400.0;
            if (r == 0) for (int i = 0; i < mw; i++) {             // (FNV-1a over the bits of every output sample)
                const uint8_t *q = (const uint8_t *)&wo[i];
                for (size_t j = 0; j < sizeof wo[i]; j++) ck = (ck ^ q[j]) * 16777619u;
            }
        }
        ardsp_free(d);
    }
    if (!nfr) { fprintf(stderr, "no AADR frames\n"); return 1; }
#ifdef ARDSP_DMA_PROF
    const double t_des = ardsp_dma_prof[31]; t_plan -= t_des;   // (the one-off FIR design of the wide stage: printed once, not in the plan)
#endif
    const double fu = sig_us / (double)nfr;
    printf("frames %llu (%s %llu), %.1f us of signal a frame, reads %.0f kept %.0f grid %.0f a frame, fields %llu\n",
           (unsigned long long)nfr, wide * 2 > nfr ? "wide" : "narrow", (unsigned long long)(wide * 2 > nfr ? wide : nfr - wide), fu,
           (double)reads / nfr, (double)kept / nfr, (double)grid / nfr, (unsigned long long)fields);
    printf("us a frame: plan %.1f  work %.1f  tracker %.1f  (cores at real time: plan %.3f work %.3f tracker %.3f)\n",
           t_plan / nfr, t_work / nfr, t_trk / nfr, t_plan / nfr / fu, t_work / nfr / fu, t_trk / nfr / fu);
    if (t_ev > 0) printf("  evidence (two calls, DMAPERF_EV=1): %.1f us a frame (cores %.3f), not in the plan's time\n", t_ev / nfr, t_ev / nfr / fu);
#ifdef ARDSP_DMA_PROF
    double tot = 0; for (int k = 0; k < 31; k++) tot += ardsp_dma_prof[k];
    for (int k = 0; k < 31; k++) if (ardsp_dma_prof_name[k])
#ifdef DMAW_PMU
    {   extern double ardsp_dma_pmu[32][5]; const double *c = ardsp_dma_pmu[k];
        printf("  %-16s %7.1f us a frame (%4.1f %%) | kcyc %7.1f IPC %.2f L1D refills %6.0f stall_be %4.1f %% L2D refills %5.0f\n", ardsp_dma_prof_name[k], ardsp_dma_prof[k] / nfr, tot > 0 ? 100.0 * ardsp_dma_prof[k] / tot : 0,
               c[0] / nfr / 1000, c[0] > 0 ? c[1] / c[0] : 0, c[2] / nfr, c[0] > 0 ? 100.0 * c[3] / c[0] : 0, c[4] / nfr); }
#else
        printf("  %-16s %7.1f us a frame (%4.1f %%)\n", ardsp_dma_prof_name[k], ardsp_dma_prof[k] / nfr, tot > 0 ? 100.0 * ardsp_dma_prof[k] / tot : 0);
#endif
    if (ardsp_dma_prof_name[31]) printf("  %s: %.0f us once (one-off, at the first frame; not in the plan's time above)\n", ardsp_dma_prof_name[31], t_des);
#endif
    {   // (the frames' times: median, 90th / 99th percentile, the largest; the C/N)
        static float srt[1 << 20]; float *v3[3] = {fpl, fwk, ftr}; const char *nm[3] = {"plan", "work", "tracker"};
        printf("per frame us (median / p90 / p99 / max):");
        for (int k = 0; k < 3; k++) {
            memcpy(srt, v3[k], sizeof(float) * nfs);
            for (uint64_t g = nfs / 2; g > 0; g /= 2) for (uint64_t i = g; i < nfs; i++) { const float x = srt[i]; uint64_t j = i; while (j >= g && srt[j - g] > x) { srt[j] = srt[j - g]; j -= g; } srt[j] = x; }
            if (nfs) printf(" %s %.0f / %.0f / %.0f / %.0f", nm[k], srt[nfs / 2], srt[nfs * 9 / 10], srt[nfs * 99 / 100], srt[nfs - 1]);
        }
        printf("\nC/N %.1f dB (tracker, mean), frames dropped %llu\n", cn_n ? cn_s / (double)cn_n : 0.0, (unsigned long long)ndrop);
    }
    if (auf) {
        ardsp_audio_stat_t as; ardsp_audio_stat(&as); fclose(auf);
        printf("sound %d kHz %+.1f kHz: %llu samples (%.3f s), reader %.2f ms a second of sound, squelch %s, spread %.2f, subcarrier ~%.0f kHz deviation, blocks %llu, resyncs %llu, clipped %llu\n", as.khz, as.off_khz, (unsigned long long)au_n,
               (double)au_n / 48000.0, au_n ? t_au / 1e3 / ((double)au_n / 48000.0) : 0.0, as.open ? "open" : "closed", as.cv, as.dev_khz, (unsigned long long)as.blocks, (unsigned long long)as.resyncs, (unsigned long long)as.clipped);
    }
    printf("checksum %08x  fields %08x\n", ck, fck);
    return 0;
}
