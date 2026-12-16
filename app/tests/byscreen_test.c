// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The Display by the screen (app/modepick.c mp_by_screen, with mp_flags and mp_pick as app/main.c uses them) on the PC:
//   cc -O2 -o byscreen_test app/tests/byscreen_test.c app/modepick.c app/edid.c -lm && ./byscreen_test app/tests/edid
// (make apptest). With no Display picked in the menu: LOW DELAY where Refresh Sync runs at the camera's rate in the
// mode the automatic choice takes; whole fields (TEAR-FREE) on a fixed output rate (120 Hz), without an EDID, with
// Refresh Sync OFF, and on screens where Refresh Sync does not run at the camera's rate; a Display picked in the menu is
// never changed. Real EDIDs from app/tests/edid/ (SOURCES.txt there).
#include "../edid.h"
#include "../modepick.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("  FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- a kernel-like mode list from an EDID (as app/tests/edid_test.c) -----------------------------------------------
typedef struct { int w, h, hz, clk, ht, vt, vss, vse; } tim_t;
static const tim_t tims[] = {
    {640, 480, 60, 25175, 800, 525, 490, 492}, {720, 480, 60, 27000, 858, 525, 489, 495}, {720, 576, 50, 27000, 864, 625, 581, 586},
    {800, 600, 60, 40000, 1056, 628, 601, 605}, {1024, 768, 60, 65000, 1344, 806, 771, 777},
    {1280, 720, 60, 74250, 1650, 750, 725, 730}, {1280, 720, 50, 74250, 1980, 750, 725, 730}, {1280, 720, 100, 148500, 1980, 750, 725, 730},
    {1280, 720, 120, 148500, 1650, 750, 725, 730}, {1280, 720, 30, 74250, 3300, 750, 725, 730}, {1280, 720, 25, 74250, 3960, 750, 725, 730},
    {1280, 720, 24, 59400, 3300, 750, 725, 730},
    {1920, 1080, 60, 148500, 2200, 1125, 1084, 1089}, {1920, 1080, 50, 148500, 2640, 1125, 1084, 1089}, {1920, 1080, 120, 297000, 2200, 1125, 1084, 1089},
    {1920, 1080, 100, 297000, 2640, 1125, 1084, 1089}, {1920, 1080, 30, 74250, 2200, 1125, 1084, 1089}, {1920, 1080, 25, 74250, 2640, 1125, 1084, 1089},
    {1920, 1080, 24, 74250, 2750, 1125, 1084, 1089},
    {3840, 2160, 30, 297000, 4400, 2250, 2168, 2178}, {3840, 2160, 25, 297000, 5280, 2250, 2168, 2178}, {3840, 2160, 24, 297000, 5500, 2250, 2168, 2178},
    {3840, 2160, 60, 594000, 4400, 2250, 2168, 2178}, {3840, 2160, 50, 594000, 5280, 2250, 2168, 2178},
    {4096, 2160, 30, 297000, 4400, 2250, 2168, 2178}, {4096, 2160, 24, 297000, 5500, 2250, 2168, 2178}, {4096, 2160, 60, 594000, 4400, 2250, 2168, 2178},
    {4096, 2160, 50, 594000, 5280, 2250, 2168, 2178}, {1280, 1024, 60, 108000, 1688, 1066, 1025, 1028},
};
static int nk;
static struct drm_mode_modeinfo km[96];
static void kadd(int w, int h, int clk, int ht, int vt, int vss, int vse, int pref) {
    for (int i = 0; i < nk; i++) if (km[i].hdisplay == w && km[i].vdisplay == h && (int)km[i].clock == clk && km[i].htotal == ht && km[i].vtotal == vt) return;
    if (nk >= 96) return;
    struct drm_mode_modeinfo *m = &km[nk++]; memset(m, 0, sizeof *m);
    m->clock = (unsigned)clk; m->hdisplay = (unsigned short)w; m->vdisplay = (unsigned short)h; m->htotal = (unsigned short)ht; m->vtotal = (unsigned short)vt;
    m->vsync_start = (unsigned short)vss; m->vsync_end = (unsigned short)vse; m->type = pref ? DRM_MODE_TYPE_PREFERRED : 0;
}
static const tim_t *cea(int w, int h, int hz) { for (size_t i = 0; i < sizeof tims / sizeof tims[0]; i++) if (tims[i].w == w && tims[i].h == h && tims[i].hz == hz) return &tims[i]; return NULL; }
static void kernel_list(const edid_info_t *e) {
    nk = 0;
    const int pref = edid_preferred(e);
    for (int i = 0; i < e->nmodes; i++) {
        const edid_mode_t *x = &e->mode[i];
        if (x->interlaced) continue;
        if (x->clock_khz) kadd(x->w, x->h, x->clock_khz, x->htotal, x->vtotal, x->h + 4, x->h + 9, i == pref);
        else { const tim_t *t = cea(x->w, x->h, (x->mhz + 500) / 1000); if (t) kadd(t->w, t->h, t->clk, t->ht, t->vt, t->vss, t->vse, i == pref); }
    }
    if (!e->cta) return;
    const int n0 = nk;
    for (int i = 0; i < n0; i++) {
        const int hz = (mp_mhz(&km[i]) + 500) / 1000; const tim_t *t = cea(km[i].hdisplay, km[i].vdisplay, hz);
        if (!t || t->ht != km[i].htotal || t->vt != km[i].vtotal || (hz % 6) || t->clk != (int)km[i].clock || km[i].hdisplay < 1280) continue;
        kadd(km[i].hdisplay, km[i].vdisplay, (t->clk * 1000 + 500) / 1001, km[i].htotal, km[i].vtotal, km[i].vsync_start, km[i].vsync_end, 0);
    }
}

// ---- the choice as app/main.c makes it --------------------------------------------------------------------------
// The mode: mode_ctx (LOW DELAY's context while the Display is by the screen and Refresh Sync is not OFF; TEAR-FREE's
// otherwise; the VRX Pro's automatic limit 1920x1080), then the Display: mp_by_screen with the mode's flags. A fixed
// output rate (the menu's or out_millihz) is a wish for that rate and no EDID flags (hdmi_auto 0 in main.c).
// Returns 1 LOW DELAY, 0 whole fields, -1 no mode.
static int display(const char *dir, const char *file, int cam, int sync, int fixed_mhz, int chosen, char *what, size_t wn) {
    static uint8_t b[1024]; edid_info_t e; memset(&e, 0, sizeof e);
    if (file) {
        char p[512]; snprintf(p, sizeof p, "%s/%s", dir, file);
        FILE *f = fopen(p, "rb"); if (!f) { snprintf(what, wn, "%s: not found", p); return -1; }
        const size_t n = fread(b, 1, sizeof b, f); fclose(f);
        edid_parse(b, n, &e);
    }
    if (e.valid) kernel_list(&e);
    else { nk = 0; kadd(1920, 1080, 148500, 2200, 1125, 1084, 1089, 1); kadd(1920, 1080, 148500, 2640, 1125, 1084, 1089, 0);
           kadd(1920, 1080, 297000, 2200, 1125, 1084, 1089, 0); kadd(1280, 720, 74250, 1650, 750, 725, 730, 0); }
    const int rate_auto = fixed_mhz == 0, use = rate_auto && e.valid;
    unsigned char fl[96]; memset(fl, 0, sizeof fl);
    if (use) mp_flags(km, nk, &e, sync, fl);
    const int lo = !chosen && use && sync;                           // (main.c mode_ctx: auto_allowed() && rs_setting())
    const mp_ctx_t c = {cam, lo, 1, 0, 1920, 1080, use ? fl : NULL, use, 0};
    const mp_sel_t s = {0, 0, fixed_mhz};
    const int i = mp_pick(km, nk, &s, &c);
    if (i < 0) { snprintf(what, wn, "no mode"); return -1; }
    const int r = mp_by_screen(e.valid, rate_auto, chosen, use ? fl[i] : 0, mp_mhz(&km[i]), cam);
    snprintf(what, wn, "%dx%d at %.3f Hz%s -> %s", km[i].hdisplay, km[i].vdisplay, mp_mhz(&km[i]) / 1000.0, use && (fl[i] & MP_SYNC) ? " (Refresh Sync)" : "",
             r ? "LOW DELAY" : "whole fields");
    return r;
}
static void expect(const char *dir, const char *label, const char *file, int cam, int sync, int fixed_mhz, int chosen, int want) {
    char what[640]; const int r = display(dir, file, cam, sync, fixed_mhz, chosen, what, sizeof what);
    checks++; if (r != want) fails++;
    printf("  %-4s %-58s %s: %s\n", r == want ? "ok" : "FAIL", label, cam == 50000 ? "PAL " : "NTSC", what);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "app/tests/edid";
    printf("the Display by the screen (no Display picked in the menu)\n");
    for (int std = 0; std < 2; std++) {
        const int cam = std ? 50000 : 59940;
        // Refresh Sync capable: the bench's capture card (multisync, 50 and 60 Hz formats)
        expect(dir, "capture card, Refresh Sync AUTO", "capture_hd_to_usb.bin", cam, 2, 0, 0, 1);
        expect(dir, "capture card, Refresh Sync ON", "capture_hd_to_usb.bin", cam, 1, 0, 0, 1);
        expect(dir, "ASUS VG27AQ3A (HDMI), Refresh Sync AUTO", "asus_vg27aq3a_hdmi_aus27ef.bin", cam, 2, 0, 0, 1);
        // whole fields: Refresh Sync OFF, a fixed output rate, no EDID, a Display picked in the menu
        expect(dir, "capture card, Refresh Sync OFF", "capture_hd_to_usb.bin", cam, 0, 0, 0, 0);
        expect(dir, "ASUS VG27AQ3A, output fixed at 120 Hz", "asus_vg27aq3a_hdmi_aus27ef.bin", cam, 2, 120000, 0, 0);
        expect(dir, "capture card, output fixed at 60 Hz", "capture_hd_to_usb.bin", cam, 2, 60000, 0, 0);
        expect(dir, "no EDID", NULL, cam, 2, 0, 0, 0);
        expect(dir, "capture card, a Display picked in the menu (kept)", "capture_hd_to_usb.bin", cam, 2, 0, 1, 0);
        // strict glasses: Refresh Sync does not run where they take the camera's rate
        expect(dir, "Nreal Air (60 / 90 / 120 Hz, strict)", "nreal_air_2023_cta_90_60_120_mrg3132.bin", cam, 2, 0, 0, 0);
        expect(dir, "Rokid Max (60 / 120 Hz, strict)", "rokid_max_60_120_lbt4753.bin", cam, 2, 0, 0, 0);
    }
    // the rule itself
    CHECK(mp_by_screen(1, 1, 0, MP_AUTO | MP_SYNC, 50000, 50000) == 1, "in class with Refresh Sync: LOW DELAY");
    CHECK(mp_by_screen(1, 1, 0, MP_AUTO | MP_SYNC, 60000, 59940) == 1, "60 Hz for an NTSC camera: in its class");
    CHECK(mp_by_screen(1, 1, 0, MP_AUTO | MP_SYNC, 100000, 50000) == 0, "100 Hz for PAL: not LOW DELAY's rate");
    CHECK(mp_by_screen(1, 1, 0, MP_AUTO | MP_SYNC, 60000, 50000) == 0, "60 Hz for PAL: no");
    CHECK(mp_by_screen(1, 1, 0, MP_AUTO, 50000, 50000) == 0, "no Refresh Sync in the mode: whole fields");
    CHECK(mp_by_screen(0, 1, 0, MP_AUTO | MP_SYNC, 50000, 50000) == 0, "no EDID: whole fields");
    CHECK(mp_by_screen(1, 0, 0, MP_AUTO | MP_SYNC, 50000, 50000) == 0, "fixed rate: whole fields");
    CHECK(mp_by_screen(1, 1, 1, MP_AUTO | MP_SYNC, 50000, 50000) == 0, "picked in the menu: kept");
    CHECK(mp_by_screen(1, 1, 0, MP_AUTO | MP_SYNC, 50000, 0) == 0, "no camera rate: whole fields");
    printf("byscreen_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
