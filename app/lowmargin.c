// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// LOW DELAY's margin from the rows' lateness: see lowmargin.h.
#include "lowmargin.h"
#include <math.h>
#include <string.h>

void lm_init(lm_t *m, int fast) {
    memset(m, 0, sizeof *m);
    m->win = fast ? 1500u : LM_N; m->nmin = fast ? 100u : 300u; m->hold = 5;
    m->q = 1.0; m->guard_ns = 500e3; m->min_ns = fast ? 1000e3 : 2000e3; m->max_ns = 10000e3;
    m->jump_ns = 1000e3; m->quiet_ns = 1000000000;
    m->mode_gen = -1; m->pal = -1;
}

unsigned lm_count(const lm_t *m) { return m->num < m->win ? m->num : m->win; }

int lm_need(lm_t *m, double need, double *margin_ns) {
    const unsigned win = m->win < 1 ? 1 : m->win > LM_N ? LM_N : m->win;
    int b = need <= 0 ? 0 : (int)(need / 50e3) + 1; if (b >= LM_B) b = LM_B - 1;
    if (m->num >= win) m->hist[m->ring[(m->num - win) % LM_N]]--;   // (the oldest field leaves the window)
    m->ring[m->num % LM_N] = (uint8_t)b; m->hist[b]++; m->num++;
    const unsigned n = m->num < win ? m->num : win;
    if (n < m->nmin) return 0;
    const unsigned want = (unsigned)ceil(m->q * n); unsigned c = 0; int q = 0;
    for (; q < LM_B - 1; q++) { c += m->hist[q]; if (c >= want) break; }
    m->need_q = q * 50e3;
    double v = m->need_q + m->guard_ns; if (v < m->min_ns) v = m->min_ns; if (v > m->max_ns) v = m->max_ns;
    *margin_ns = v;
    return 1;
}

int lm_field(lm_t *m, const lm_field_t *f, double *margin_ns) {
    int dist = 0;
    if (f->nmed >= 2 && fabs(f->s0 - f->med) > m->jump_ns) dist = 1;          // (the first row jumped)
    if (m->have_last && f->no != m->last_no + 1) dist = 1;                     // (fields lost)
    if (f->mode_gen != m->mode_gen || f->pal != m->pal) dist = 1;             // (a new mode or standard: also the first field)
    if (!f->pic_locked || (f->sync_on && !f->in_step)) dist = 1;
    m->mode_gen = f->mode_gen; m->pal = f->pal; m->last_no = f->no; m->have_last = 1;
    if (dist) {
        m->quiet_until = f->t_ns + m->quiet_ns; m->dropped += (unsigned long)m->nheld; m->nheld = 0; m->dist++;
        return 0;
    }
    if (f->t_ns < m->quiet_until || f->nmed < 5 || f->fmin >= 1e17 || f->med - f->fmin >= 12e6) return 0;
    const int hold = m->hold > LM_HOLD_MAX ? LM_HOLD_MAX : (int)m->hold;
    int r = 0;
    if (m->nheld >= hold) {                                                   // (the oldest held field counts)
        const double need = hold ? m->held[0] : f->med - f->fmin;
        if (hold) { memmove(m->held, m->held + 1, sizeof m->held[0] * (size_t)(m->nheld - 1)); m->nheld--; }
        m->counted++;
        r = lm_need(m, need, margin_ns);
        if (!hold) return r;
    }
    m->held[m->nheld++] = f->med - f->fmin;
    return r;
}
