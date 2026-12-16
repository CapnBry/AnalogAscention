// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
#include "modepick.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int mp_mhz(const struct drm_mode_modeinfo *m) {
    return m->htotal && m->vtotal ? (int)(((unsigned long long)m->clock * 1000000u + (unsigned long long)m->htotal * m->vtotal / 2) / ((unsigned long long)m->htotal * m->vtotal)) : 0;
}
int mp_usable(const struct drm_mode_modeinfo *m, const mp_ctx_t *c) {
    const int maxclk = c && c->max_clock_khz > 0 ? c->max_clock_khz : 594000;
    if (m->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_DBLCLK)) return 0;
    if (!m->hdisplay || !m->vdisplay || m->hdisplay > 4096 || m->vdisplay > 2304 || (int)m->clock > maxclk) return 0;
    return mp_mhz(m) >= 47000;
}
int mp_preferred(const struct drm_mode_modeinfo *m, int n) {
    for (int i = 0; i < n; i++) if (m[i].type & DRM_MODE_TYPE_PREFERRED) return i;
    return -1;
}
int mp_in_class(int mhz, int cam_mhz, int k) { const long t = (long)k * cam_mhz; return labs((long)mhz - t) * 500 <= t; }
int mp_judder(int disp, int cam) { for (int k = 1; k <= 4; k++) if (mp_in_class(disp, cam, k)) return 0; return 1; }
double mp_model_us(int disp, int cam, int sync) {
    if (disp <= 0 || cam <= 0) return 1e9;
    const double F = 1e9 / cam, T = 1e9 / disp;               // the camera's field and the display's refresh, us
    const double wait = sync && !mp_judder(disp, cam) ? 3150.0 : 700.0 + T / 2;   // field complete -> the vblank that shows it
    return 1950.0 + F / 2 + wait + 0.52 * T;                  // receiver, the rows after this one, the wait, vblank -> the row out
}
// the EDID's flags, or NULL when there are none to go by (no EDID, or none of its modes usable for the automatic choice)
static const unsigned char *eflags(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c) {
    if (!c || !c->flags) return NULL;
    for (int i = 0; i < n; i++) if ((c->flags[i] & MP_AUTO) && mp_usable(&m[i], c)) return c->flags;
    return NULL;
}
// the fast choice's score for mode i (lower is better): the model's delay, judder counted as MP_JUDDER_US more; LOW
// DELAY with Refresh Sync and LOWEST DELAY keep the camera's own rate first (their rows go out as they come)
static double fast_score(const struct drm_mode_modeinfo *m, int i, const mp_ctx_t *c, const unsigned char *fl, int cam) {
    const int mhz = mp_mhz(&m[i]), sync = !fl || (fl[i] & MP_SYNC);
    if (c->lowlat && mp_in_class(mhz, cam, 1) && (c->lowest || sync)) return abs(mhz - cam);
    int k = (int)lround((double)mhz / cam); if (k < 1) k = 1;
    return 1e6 + mp_model_us(mhz, cam, sync) + (mp_judder(mhz, cam) ? MP_JUDDER_US : labs((long)mhz - (long)k * cam) * 1.0);   // (+1 us a mHz off: 59.94 before 60)
}
// a rate's fitness for the camera: in the class first (nearest wins), then multiples (not in lowest delay), then the rest
static double rate_score(int mhz, int cam, int lowlat) {
    if (mp_in_class(mhz, cam, 1)) return abs(mhz - cam);
    if (!lowlat) for (int k = 2; k <= 4; k++) if (mp_in_class(mhz, cam, k)) return 1e6 * k + labs((long)mhz - (long)k * cam);
    return 1e8 + 1e6 * fabs(log((double)mhz / cam));
}
static int auto_ok(const mp_ctx_t *c, int w, int h) { return (c->auto_max_w <= 0 || w <= c->auto_max_w) && (c->auto_max_h <= 0 || h <= c->auto_max_h); }
static const unsigned char *eflags(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c);
static int has_size(const struct drm_mode_modeinfo *m, int n, int w, int h, const mp_ctx_t *c, int cam, int k) {
    if (k && !auto_ok(c, w, h)) return 0;                              // (k: an automatic choice: with flags, the modes it may take)
    const unsigned char *fl = k ? eflags(m, n, c) : NULL;
    for (int i = 0; i < n; i++)
        if (m[i].hdisplay == w && m[i].vdisplay == h && mp_usable(&m[i], c) && (!fl || (fl[i] & MP_AUTO)) && (!k || mp_in_class(mp_mhz(&m[i]), cam, k))) return 1;
    return 0;
}
static int best_at_s(const struct drm_mode_modeinfo *m, int n, int w, int h, const mp_ctx_t *c, int cam, double *score) {
    const unsigned char *fl = eflags(m, n, c);
    int best = -1; double bs = 0;
    for (int pass = 0; pass < 2 && best < 0; pass++)              // (with flags: the modes the automatic choice may take first)
        for (int i = 0; i < n; i++) {
            if (m[i].hdisplay != w || m[i].vdisplay != h || !mp_usable(&m[i], c)) continue;
            if (fl && !pass && !(fl[i] & MP_AUTO)) continue;
            const double s = fl && c->fast ? fast_score(m, i, c, fl, c->cam_mhz) : rate_score(mp_mhz(&m[i]), cam, c->lowlat);
            if (best < 0 || s < bs || (s == bs && (m[i].type & DRM_MODE_TYPE_PREFERRED) && !(m[best].type & DRM_MODE_TYPE_PREFERRED))) { best = i; bs = s; }
        }
    if (score) *score = bs;
    return best;
}
static int best_at(const struct drm_mode_modeinfo *m, int n, int w, int h, const mp_ctx_t *c, int cam) { return best_at_s(m, n, w, h, c, cam, NULL); }
// the fast choice's size penalty (us): the screen's own size first, then 1080p, 720p, the rest
static double size_pen(const struct drm_mode_modeinfo *m, int n, int w, int h) {
    const int pref = mp_preferred(m, n);
    if (pref >= 0 && m[pref].hdisplay == w && m[pref].vdisplay == h) return 0;
    if (w == 1920 && h == 1080) return 500;
    if (w == 1280 && h == 720) return 1500;
    return 2500 + (w * h < 1920 * 1080 ? 1000 : 0);
}
// the automatic size and mode by the model (c->fast with EDID flags): every size the automatic choice may use
// the size for an automatic wish: see modepick.h
static int auto_size(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, int *w, int *h, int *cam_used) {
    const int pref = mp_preferred(m, n);
    const int cams[2] = {c->cam_mhz, c->cam_mhz < 55000 ? 59940 : 0};
    for (int k = 1; k <= (c->lowlat ? 1 : 4); k++)
        for (int ci = 0; ci < 2; ci++) {
            const int cam = cams[ci]; if (!cam) continue;
            const int cand[3][2] = {{pref >= 0 ? m[pref].hdisplay : 0, pref >= 0 ? m[pref].vdisplay : 0}, {1920, 1080}, {1280, 720}};
            for (int s = 0; s < 3; s++) if (cand[s][0] && has_size(m, n, cand[s][0], cand[s][1], c, cam, k)) { *w = cand[s][0]; *h = cand[s][1]; *cam_used = cam; return 0; }
            int bi = -1; const unsigned char *fl = eflags(m, n, c);   // any other size with one, largest first
            for (int i = 0; i < n; i++)
                if (mp_usable(&m[i], c) && (!fl || (fl[i] & MP_AUTO)) && auto_ok(c, m[i].hdisplay, m[i].vdisplay) && mp_in_class(mp_mhz(&m[i]), cam, k) && (bi < 0 || m[i].hdisplay * m[i].vdisplay > m[bi].hdisplay * m[bi].vdisplay)) bi = i;
            if (bi >= 0) { *w = m[bi].hdisplay; *h = m[bi].vdisplay; *cam_used = cam; return 0; }
        }
    int i = pref >= 0 && mp_usable(&m[pref], c) && auto_ok(c, m[pref].hdisplay, m[pref].vdisplay) ? pref : -1;
    for (int j = 0; j < n && i < 0; j++) if (mp_usable(&m[j], c) && auto_ok(c, m[j].hdisplay, m[j].vdisplay)) i = j;
    if (i < 0 && pref >= 0 && mp_usable(&m[pref], c)) i = pref;
    for (int j = 0; j < n && i < 0; j++) if (mp_usable(&m[j], c)) i = j;
    if (i < 0) return -1;
    *w = m[i].hdisplay; *h = m[i].vdisplay; *cam_used = c->cam_mhz;
    return 0;
}
// a rate asked for: the mode at w x h nearest it within 20 mHz (as the menu counts rates equal), -1 = none
static int rate_at(const struct drm_mode_modeinfo *m, int n, int w, int h, const mp_ctx_t *c, int mhz) {
    int best = -1, bd = 0; const int tol = 20;
    for (int i = 0; i < n; i++) {
        if (m[i].hdisplay != w || m[i].vdisplay != h || !mp_usable(&m[i], c)) continue;
        const int d = abs(mp_mhz(&m[i]) - mhz);
        if (d <= tol && (best < 0 || d < bd)) { best = i; bd = d; }
    }
    return best;
}
static int fast_pick(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, const unsigned char *fl) {
    int best = -1; double bs = 0;
    for (int i = 0; i < n; i++) {
        if (!(fl[i] & MP_AUTO) || !mp_usable(&m[i], c) || !auto_ok(c, m[i].hdisplay, m[i].vdisplay)) continue;
        const double s = fast_score(m, i, c, fl, c->cam_mhz) + size_pen(m, n, m[i].hdisplay, m[i].vdisplay);
        if (best < 0 || s < bs || (s == bs && (m[i].type & DRM_MODE_TYPE_PREFERRED) && !(m[best].type & DRM_MODE_TYPE_PREFERRED))) { best = i; bs = s; }
    }
    return best;
}
int mp_pick(const struct drm_mode_modeinfo *m, int n, const mp_sel_t *sel, const mp_ctx_t *c) {
    {   // all automatic, by the model, with the EDID's flags
        const unsigned char *fl = eflags(m, n, c);
        if (fl && c->fast && c->by_std && !(sel && (sel->w > 0 || sel->h > 0 || sel->mhz > 0))) { const int i = fast_pick(m, n, c, fl); if (i >= 0) return i; }
    }
    int w = sel ? sel->w : 0, h = sel ? sel->h : 0, cam = c->cam_mhz;
    if (!(w > 0 && h > 0) && sel && sel->mhz > 0) {                   // a rate with the size automatic: the first size that has it,
        const int pref = mp_preferred(m, n);                           // in the automatic order (preferred, 1080p, 720p, largest)
        const int cand[3][2] = {{pref >= 0 ? m[pref].hdisplay : 0, pref >= 0 ? m[pref].vdisplay : 0}, {1920, 1080}, {1280, 720}};
        for (int s = 0; s < 3; s++) if (cand[s][0] && auto_ok(c, cand[s][0], cand[s][1])) { const int i = rate_at(m, n, cand[s][0], cand[s][1], c, sel->mhz); if (i >= 0) return i; }
        int bi = -1;
        for (int i = 0; i < n; i++)
            if (mp_usable(&m[i], c) && auto_ok(c, m[i].hdisplay, m[i].vdisplay) && rate_at(m, n, m[i].hdisplay, m[i].vdisplay, c, sel->mhz) == i && (bi < 0 || m[i].hdisplay * m[i].vdisplay > m[bi].hdisplay * m[bi].vdisplay)) bi = i;
        return bi;
    }
    if (w > 0 && h > 0) { if (!has_size(m, n, w, h, c, 0, 0)) return -1; }
    else if (auto_size(m, n, c, &w, &h, &cam)) return -1;
    if (sel && sel->mhz > 0) return rate_at(m, n, w, h, c, sel->mhz);
    if (!c->by_std) {                                                  // the sink's own: preferred, else the first of the size
        const int pref = mp_preferred(m, n);
        if (pref >= 0 && m[pref].hdisplay == w && m[pref].vdisplay == h && mp_usable(&m[pref], c)) return pref;
        for (int i = 0; i < n; i++) if (m[i].hdisplay == w && m[i].vdisplay == h && mp_usable(&m[i], c)) return i;
        return -1;
    }
    return best_at(m, n, w, h, c, cam);
}
int mp_list(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, mp_sel_t *out, int max) {
    static const int sizes[4][2] = {{1280, 720}, {1920, 1080}, {2560, 1440}, {3840, 2160}};
    const int pref = mp_preferred(m, n);
    int cnt = 0; int src[64];
    const unsigned char *fl = eflags(m, n, c);
    for (int i = 0; i < n && cnt < 64; i++) {
        if (!mp_usable(&m[i], c) || (fl && !(fl[i] & (MP_EXACT | MP_TWIN)))) continue;
        int ok = pref >= 0 && m[i].hdisplay == m[pref].hdisplay && m[i].vdisplay == m[pref].vdisplay;
        for (int s = 0; s < 4; s++) if (m[i].hdisplay == sizes[s][0] && m[i].vdisplay == sizes[s][1]) ok = 1;
        if (!ok) continue;
        const int r = mp_mhz(&m[i]); int dup = -1;
        for (int j = 0; j < cnt; j++) if (m[src[j]].hdisplay == m[i].hdisplay && m[src[j]].vdisplay == m[i].vdisplay && abs(mp_mhz(&m[src[j]]) - r) <= 20) dup = j;
        if (dup >= 0) {                                                // one of two rates within 20 mHz: the one nearer a camera's
            const int r0 = mp_mhz(&m[src[dup]]);
            const int d0 = abs(r0 - 59940) < abs(r0 - 50000) ? abs(r0 - 59940) : abs(r0 - 50000), d1 = abs(r - 59940) < abs(r - 50000) ? abs(r - 59940) : abs(r - 50000);
            if (d1 < d0) src[dup] = i;
            continue;
        }
        src[cnt++] = i;
    }
    for (int a = 1; a < cnt; a++)                                      // largest first, then the rate ascending
        for (int b = a; b > 0; b--) {
            const struct drm_mode_modeinfo *x = &m[src[b - 1]], *y = &m[src[b]];
            const long ax = (long)x->hdisplay * x->vdisplay, ay = (long)y->hdisplay * y->vdisplay;
            if (ay > ax || (ay == ax && (y->hdisplay > x->hdisplay || (y->hdisplay == x->hdisplay && mp_mhz(y) < mp_mhz(x))))) { const int t = src[b]; src[b] = src[b - 1]; src[b - 1] = t; }
            else break;
        }
    int k = 0;
    for (int j = 0; j < cnt && k < max; j++) { out[k].w = m[src[j]].hdisplay; out[k].h = m[src[j]].vdisplay; out[k].mhz = mp_mhz(&m[src[j]]); k++; }
    return k;
}
// a 50 Hz and a 60 Hz family format listed exactly at this size
static int both_families(const edid_info_t *e, int w, int h) {
    int f50 = 0, f60 = 0;
    for (int i = 0; i < e->nmodes; i++) {
        const edid_mode_t *x = &e->mode[i];
        if (x->w != w || x->h != h || x->interlaced || x->y420only) continue;
        if (mp_in_class(x->mhz, 50000, 1) || mp_in_class(x->mhz, 50000, 2)) f50 = 1;
        if (mp_in_class(x->mhz, 59940, 1) || mp_in_class(x->mhz, 59940, 2)) f60 = 1;
    }
    return f50 && f60;
}
static int multisync(const edid_info_t *e, int w, int h) {
    return e->has_range && e->vmin_hz <= 50 && e->vmax_hz >= 61 && both_families(e, w, h);
}
// the EDID gives this rate as a detailed timing of its own (not a VIC, not a twin), and it is a camera's (59.94 / 50)
static int camera_timing(const edid_info_t *e, int w, int h, int mhz) {
    if (!mp_in_class(mhz, 59940, 1) && !mp_in_class(mhz, 50000, 1)) return 0;
    if (abs(mhz - 59940) * 2000 > 59940 && abs(mhz - 50000) * 2000 > 50000) return 0;    // (within 0.05 %: 60.000 is not 59.94)
    for (int i = 0; i < e->nmodes; i++) {
        const edid_mode_t *x = &e->mode[i];
        if (x->w == w && x->h == h && !x->interlaced && (x->src == ED_SRC_DTD || x->src == ED_SRC_CTA_DTD || x->src == ED_SRC_DISPLAYID) && abs(x->mhz - mhz) * 3333 <= mhz) return 1;
    }
    return 0;
}
int mp_flags(const struct drm_mode_modeinfo *m, int n, const edid_info_t *e, int sync, unsigned char *fl) {
    for (int i = 0; i < n; i++) fl[i] = 0;
    if (!e || !e->valid) return MP_SINK_NONE;
    int vmin = 0, vmax = 0; const int vrr = edid_vrr_range(e, &vmin, &vmax);
    int any_multi = 0;
    for (int i = 0; i < n; i++) {
        const int w = m[i].hdisplay, h = m[i].vdisplay, mhz = mp_mhz(&m[i]), il = (m[i].flags & DRM_MODE_FLAG_INTERLACE) != 0;
        const int l = edid_lists(e, w, h, mhz, il), multi = multisync(e, w, h);
        if (multi) any_multi = 1;
        if (l == ED_EXACT) fl[i] |= MP_EXACT | MP_AUTO;
        else if (l == ED_TWIN) fl[i] |= MP_TWIN | (vrr || multi ? MP_AUTO : 0);
        const int vrr_here = vrr && mhz >= vmin * 1000 && mhz <= vmax * 1000;
        if (sync == 1 || (sync == 2 && (vrr_here || multi || camera_timing(e, w, h, mhz)))) fl[i] |= MP_SYNC;
    }
    return vrr ? MP_SINK_VRR : any_multi ? MP_SINK_MULTI : MP_SINK_STRICT;
}
int mp_rank(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, int *idx, int max) {
    const unsigned char *fl = eflags(m, n, c);
    int cnt = 0; int src[64]; double sc[64];
    for (int i = 0; i < n && cnt < 64; i++) {
        if (!mp_usable(&m[i], c) || !auto_ok(c, m[i].hdisplay, m[i].vdisplay) || (fl && !(fl[i] & (MP_EXACT | MP_TWIN)))) continue;
        double s = fast_score(m, i, c, fl, c->cam_mhz) + size_pen(m, n, m[i].hdisplay, m[i].vdisplay);
        if (fl && !(fl[i] & MP_AUTO)) s += 1e5;                   // (a twin the automatic choice does not trust: after the rest)
        int dup = -1;
        for (int j = 0; j < cnt; j++) if (m[src[j]].hdisplay == m[i].hdisplay && m[src[j]].vdisplay == m[i].vdisplay && abs(mp_mhz(&m[src[j]]) - mp_mhz(&m[i])) <= 20) dup = j;
        if (dup >= 0) { if (s < sc[dup]) { src[dup] = i; sc[dup] = s; } continue; }
        src[cnt] = i; sc[cnt] = s; cnt++;
    }
    for (int a = 1; a < cnt; a++)
        for (int b = a; b > 0 && sc[b] < sc[b - 1]; b--) { const int t = src[b]; src[b] = src[b - 1]; src[b - 1] = t; const double u = sc[b]; sc[b] = sc[b - 1]; sc[b - 1] = u; }
    int k = 0;
    for (int j = 0; j < cnt && k < max; j++) idx[k++] = src[j];
    return k;
}
const char *mp_rate_str(char *b, size_t n, int mhz) {
    if (mhz % 1000 == 0) snprintf(b, n, "%d", mhz / 1000);
    else snprintf(b, n, "%.2f", mhz / 1000.0);
    return b;
}
int mp_by_screen(int edid_valid, int rate_auto, int chosen, unsigned char mode_flags, int disp_mhz, int cam_mhz) {
    return edid_valid && rate_auto && !chosen && (mode_flags & MP_SYNC) && cam_mhz > 0 && mp_in_class(disp_mhz, cam_mhz, 1);
}
