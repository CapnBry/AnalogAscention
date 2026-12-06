// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The display lock (Refresh Sync, AA_VSYNC_LOCK): the display's refresh held in step with the camera through the
// board's frame-length hook. Logic only: the caller gives it each vblank and the references (field times) that came
// since, it writes the frame length through the hook. No DRM, no threads: run on the PC by app/tests/vlock_sim.c with
// a model of the display. docs/LATENCY.md "Display lock" says how it works.
#ifndef VLOCK_H
#define VLOCK_H
#include <stdint.h>
#include "board.h"

#define VLK_HIST 128        // references kept for the camera's period (2 s and more)
#define VLK_NE 15           // the phase error is the median over the last 15 references
#define VLK_LW 3600         // the margin's window: the last 3600 references' lateness (a minute)
#define VLK_LB 200          // ... in 50 us bins (0 .. 10 ms)

typedef struct { int clock_khz, htotal, vtotal, vsync_start, vsync_end, dst_y; } vlk_mode_t;
enum { VLK_IDLE, VLK_PULLING, VLK_IN_STEP, VLK_REFUSED, VLK_GAVE_UP };

typedef struct {
    // set by the caller (vlk_setup, then as wanted)
    const aa_frame_length_t *hw;
    void (*log)(const char *line);
    double margin_ns;       // lowest delay: the top row is scanned out this long after it was written (AA_VSYNC_MARGIN_US)
    double margin_flip_ns;  // flip: the field is complete this long before the commit deadline (AA_VSYNC_FLIP_MARGIN_US)
    double lead_ns;         // flip: the commit deadline before the vblank (AA_FLIP_LEAD_US)
    int maxl_env;           // AA_VSYNC_MAXLINES (0: by the mode)
    // how the lines move (vlock.c "the style"): 0 classic (as before 2026-12-05 evening), 1 gentle, 2 rare (AA_VSYNC_STYLE)
    int style;
    int slew;               // gentle / rare: at most this many lines' change from one refresh to the next (AA_VSYNC_SLEW)
    int span_step, span_pull;   // ... lines around the rate's own frame: in step / pulling in (AA_VSYNC_STEPLINES / _PULLLINES)
    double kp_g, ki_g;      // ... the loop's gains (a share of the error a refresh; the integral is the rate)
    double hold_ns;         // ... nothing to follow: the rate kept this long before letting go (AA_VSYNC_HOLD_MS)
    double band_ns;         // rare: no correction while the error is within -band .. +band / 4 (AA_VSYNC_BAND_US)
    // the margin from the references' own lateness (vlock.c "the margin"): on unless a margin was given
    int adapt; double adapt_q[2], adapt_guard_ns, adapt_min_ns[2], adapt_max_ns[2], adapt_step_ns;
    uint16_t lring[VLK_LW]; uint32_t lhist[VLK_LB]; unsigned lnum; double late_q;   // late_q: the quantile now (ns)
    int want_prev, late_skip;                                                        // (a picture's start: its jump left out)
    // the mode (vlk_set_mode)
    vlk_mode_t m; double Lt, Pm; int dmax, dmin, have_mode;
    // references and the camera's period
    int64_t ref[VLK_HIST]; unsigned nref; int kind;   // kind: 0 lowest delay (top row written), 1 flip (field complete)
    double vw[VLK_NE]; int nvw, vw_w;                  // the wanted vblank instants of the last references
    double Fh;                                         // the camera's field period (ns; nominal until measured)
    int fit_far;                                       // references far off the last fit (a phase jump: not taken)
    int fit_n;                                         // references in the fit Fh was last taken from (0: nominal)
    int64_t far_since;                                 // the rate difference out of the limits since (debounce), 0 = not
    int N;                                             // display refreshes per camera field (1; 2 at 119.88 / 120 Hz)
    // control
    int state, taken, d, d_eff, restore_pending, said_in, said_refused, dir; double I, e_med, r_ns;
    int releasing, fix, fix_last, banded, free_n; double acc, es;             // gentle / smooth: going home a line a refresh; the correction (+-1, 0); sigma-delta; the slow error
    unsigned long changes; int dlast;                  // refreshes whose length differs from the one before (the screen sees each)
    int64_t idle_since, pi_since, backoff_until, eh_t; double eh[8]; int neh;
    // the display's response (for the self-check)
    int64_t v0_prev; uint32_t seq_prev; double s_meas, s_cmd, p0; long nfr, nlim;
    unsigned long writes;
    char why[160];          // the last reason for refusing / giving up (log line)
    char note[64];          // short form for the menu ("" = none)
} vlock_t;

typedef struct {
    uint32_t seq; int64_t v0;   // the vblank just passed (count, CLOCK_MONOTONIC ns)
    int64_t now;                // now (the step runs just after the vblank)
    const int64_t *refs; int nrefs, kind;   // references since the last step and their kind
    int want;                   // something to follow: a locked picture (or the snow with AA_VSYNC_LOCK=2), not playing
    int pal;                    // the standard (the nominal field period: 16683.3 us NTSC, 20000 us PAL)
} vlk_in_t;

void vlk_setup(vlock_t *v, const aa_frame_length_t *hw, void (*log)(const char *));
void vlk_set_mode(vlock_t *v, const vlk_mode_t *m);    // a new display mode (also the first): released, limits anew
void vlk_step(vlock_t *v, const vlk_in_t *in);         // once per refresh, just after the vblank
void vlk_release(vlock_t *v, int at_once);             // the mode's own frame length (the driver's value at once, or a frame later)
int  vlk_active(const vlock_t *v);                     // pulling in or in step
const char *vlk_state_name(const vlock_t *v);
#endif
