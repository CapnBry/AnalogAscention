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
// a rate's fitness for the camera: in the class first (nearest wins), then multiples (not in lowest delay), then the rest
static double rate_score(int mhz, int cam, int lowlat) {
    if (mp_in_class(mhz, cam, 1)) return abs(mhz - cam);
    if (!lowlat) for (int k = 2; k <= 4; k++) if (mp_in_class(mhz, cam, k)) return 1e6 * k + labs((long)mhz - (long)k * cam);
    return 1e8 + 1e6 * fabs(log((double)mhz / cam));
}
static int auto_ok(const mp_ctx_t *c, int w, int h) { return (c->auto_max_w <= 0 || w <= c->auto_max_w) && (c->auto_max_h <= 0 || h <= c->auto_max_h); }
static int has_size(const struct drm_mode_modeinfo *m, int n, int w, int h, const mp_ctx_t *c, int cam, int k) {
    if (k && !auto_ok(c, w, h)) return 0;                              // (k: an automatic choice)
    for (int i = 0; i < n; i++)
        if (m[i].hdisplay == w && m[i].vdisplay == h && mp_usable(&m[i], c) && (!k || mp_in_class(mp_mhz(&m[i]), cam, k))) return 1;
    return 0;
}
static int best_at(const struct drm_mode_modeinfo *m, int n, int w, int h, const mp_ctx_t *c, int cam) {
    int best = -1; double bs = 0;
    for (int i = 0; i < n; i++) {
        if (m[i].hdisplay != w || m[i].vdisplay != h || !mp_usable(&m[i], c)) continue;
        const double s = rate_score(mp_mhz(&m[i]), cam, c->lowlat);
        if (best < 0 || s < bs || (s == bs && (m[i].type & DRM_MODE_TYPE_PREFERRED) && !(m[best].type & DRM_MODE_TYPE_PREFERRED))) { best = i; bs = s; }
    }
    return best;
}
// the size for an automatic wish: see modepick.h
static int auto_size(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, int *w, int *h, int *cam_used) {
    const int pref = mp_preferred(m, n);
    const int cams[2] = {c->cam_mhz, c->cam_mhz < 55000 ? 59940 : 0};
    for (int k = 1; k <= (c->lowlat ? 1 : 4); k++)
        for (int ci = 0; ci < 2; ci++) {
            const int cam = cams[ci]; if (!cam) continue;
            const int cand[3][2] = {{pref >= 0 ? m[pref].hdisplay : 0, pref >= 0 ? m[pref].vdisplay : 0}, {1920, 1080}, {1280, 720}};
            for (int s = 0; s < 3; s++) if (cand[s][0] && has_size(m, n, cand[s][0], cand[s][1], c, cam, k)) { *w = cand[s][0]; *h = cand[s][1]; *cam_used = cam; return 0; }
            int bi = -1;                                               // any other size with one, largest first
            for (int i = 0; i < n; i++)
                if (mp_usable(&m[i], c) && auto_ok(c, m[i].hdisplay, m[i].vdisplay) && mp_in_class(mp_mhz(&m[i]), cam, k) && (bi < 0 || m[i].hdisplay * m[i].vdisplay > m[bi].hdisplay * m[bi].vdisplay)) bi = i;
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
int mp_pick(const struct drm_mode_modeinfo *m, int n, const mp_sel_t *sel, const mp_ctx_t *c) {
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
    for (int i = 0; i < n && cnt < 64; i++) {
        if (!mp_usable(&m[i], c)) continue;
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
const char *mp_rate_str(char *b, size_t n, int mhz) {
    if (mhz % 1000 == 0) snprintf(b, n, "%d", mhz / 1000);
    else snprintf(b, n, "%.2f", mhz / 1000.0);
    return b;
}
