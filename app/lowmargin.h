// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// LOW DELAY's margin from the rows' lateness (app/main.c, low_field_end): which fields' lateness may count, and the
// margin from the last fields' lateness. Pure functions (no clock, no DRM, no engine): tested on the PC
// (app/tests/lowmargin_test.c).
//
// A field's lateness ("need") is its first rows' usual time before the beam less its latest row's. It counts only from
// a steady picture: nothing for quiet_ns after a disturbance - a field whose first row jumped more than jump_ns from the
// median of the last fields' first rows, a gap in the field numbers, the display mode or the field standard changed,
// the picture's lock lost, Refresh Sync on and not in step - and each field is held back `hold` fields before it counts,
// the fields held back dropped at a disturbance (the first fields of a fade, their first rows still in place). The
// history is kept over a disturbance: after a channel change, a lost signal or a mode change the margin is the one from
// before. The margin is the q quantile (1: the most) of the last `win` fields' needs, plus guard_ns, within
// min_ns .. max_ns, once there are nmin fields: a real stall lifts it for `win` fields, then it comes down by itself.
#ifndef LOWMARGIN_H
#define LOWMARGIN_H
#include <stdint.h>
#define LM_N 3600             // the most fields the window holds (72 s at 50 Hz)
#define LM_B 241              // 50 us bins (0: on time or early, 240: 12 ms or more)
#define LM_HOLD_MAX 15
typedef struct {
    // settings: lm_init's defaults, then app/main.c low_env (AA_LOW_*)
    unsigned win, nmin, hold;
    double q, guard_ns, min_ns, max_ns, jump_ns;
    int64_t quiet_ns;
    // the window
    uint8_t ring[LM_N]; unsigned hist[LM_B], num; double need_q;
    // the gate
    double held[LM_HOLD_MAX + 1]; int nheld, have_last; int64_t quiet_until; uint64_t last_no; int mode_gen, pal;
    unsigned long dist, dropped, counted;
} lm_t;
typedef struct {
    int64_t t_ns;             // when the field ended (any monotonic clock)
    uint64_t no;              // the field's number (consecutive while no field is lost)
    double s0, med;           // its first row's time before the beam, the median of the last fields' (ns)
    int nmed;                 // first rows in that median (the jump needs 2, a need 5)
    double fmin;              // its rows' least time before the beam (ns; >= 1e17: none measured)
    int mode_gen, pal;        // the display mode's generation, the field standard
    int pic_locked;           // the picture's lock (engine status)
    int sync_on, in_step;     // Refresh Sync on, and in step
} lm_field_t;
// The defaults (fast: the fast decoder's sizing, AA_LOW_FAST; 0: the classic sizing)
void lm_init(lm_t *m, int fast);
// One field's end. Returns 1 with *margin_ns set when a need counted and the window has nmin fields (the margin to use),
// 0 otherwise (*margin_ns untouched).
int lm_field(lm_t *m, const lm_field_t *f, double *margin_ns);
// One need into the window (lm_field's last step; the gate left out). Returns as lm_field.
int lm_need(lm_t *m, double need_ns, double *margin_ns);
// the fields in the window now
unsigned lm_count(const lm_t *m);
#endif
