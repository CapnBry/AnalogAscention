// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// app/modepick.c against the mode lists of a few screens, on the PC:
//   cc -O2 -o modepick_test app/tests/modepick_test.c app/modepick.c -lm && ./modepick_test     (make apptest)
// The lists are what the kernel would list for them (CEA modes come with their 1000/1001 twins): the ASUS VG27AQ5A
// and the MACROSILICON capture stick as seen on the box on 2026-11-27 (EDID summaries), a 4K TV and a 1366x768 TV
// as typical ones (made up from their standard timings).
#include "../modepick.h"
#include <stdio.h>
#include <string.h>

#define M(w, h, clk, ht, vt, vss, vse, pref) {.clock = clk, .hdisplay = w, .htotal = ht, .vdisplay = h, .vsync_start = vss, .vsync_end = vse, .vtotal = vt, .type = (pref) ? DRM_MODE_TYPE_PREFERRED : 0}
static const struct drm_mode_modeinfo asus[] = {
    M(2560, 1440, 241500, 2720, 1481, 1443, 1448, 1),                // DTD 1: 59.951 Hz (CVT-RB)
    M(1920, 1080, 297000, 2200, 1125, 1084, 1089, 0), M(1920, 1080, 296703, 2200, 1125, 1084, 1089, 0),   // 120, 119.88
    M(1920, 1080, 297000, 2640, 1125, 1084, 1089, 0),                // 100
    M(1920, 1080, 148500, 2200, 1125, 1084, 1089, 0), M(1920, 1080, 148352, 2200, 1125, 1084, 1089, 0),   // 60, 59.94
    M(1920, 1080, 148500, 2640, 1125, 1084, 1089, 0),                // 50
    M(1680, 1050, 119000, 1840, 1080, 1053, 1059, 0),                // DMT
    M(1280, 720, 74250, 1650, 750, 725, 730, 0), M(1280, 720, 74176, 1650, 750, 725, 730, 0), M(1280, 720, 74250, 1980, 750, 725, 730, 0),
    M(1024, 768, 65000, 1344, 806, 771, 777, 0), M(800, 600, 40000, 1056, 628, 601, 605, 0),
    M(720, 480, 27027, 858, 525, 489, 495, 0), M(720, 480, 27000, 858, 525, 489, 495, 0), M(720, 576, 27000, 864, 625, 581, 586, 0),
    M(640, 480, 25175, 800, 525, 490, 492, 0),
};
static const struct drm_mode_modeinfo stick[] = {
    M(1920, 1080, 148500, 2200, 1125, 1084, 1089, 1), M(1920, 1080, 148352, 2200, 1125, 1084, 1089, 0), M(1920, 1080, 148500, 2640, 1125, 1084, 1089, 0),
    M(1280, 720, 74250, 1650, 750, 725, 730, 0), M(1280, 720, 74176, 1650, 750, 725, 730, 0), M(1280, 720, 74250, 1980, 750, 725, 730, 0),
    M(1920, 1080, 74250, 2200, 1125, 1084, 1089, 0),                 // 1080p30 (dropped: under 47 Hz)
};
static const struct drm_mode_modeinfo tv4k[] = {
    M(3840, 2160, 594000, 4400, 2250, 2168, 2178, 1), M(3840, 2160, 593407, 4400, 2250, 2168, 2178, 0), M(3840, 2160, 594000, 5280, 2250, 2168, 2178, 0),
    M(3840, 2160, 297000, 4400, 2250, 2168, 2178, 0),                // 30
    M(1920, 1080, 148500, 2200, 1125, 1084, 1089, 0), M(1920, 1080, 148352, 2200, 1125, 1084, 1089, 0), M(1920, 1080, 148500, 2640, 1125, 1084, 1089, 0),
    M(1280, 720, 74250, 1650, 750, 725, 730, 0), M(1280, 720, 74176, 1650, 750, 725, 730, 0),
};
static const struct drm_mode_modeinfo tv768[] = {
    M(1366, 768, 85500, 1792, 798, 771, 774, 1),                     // DMT 1366x768: 59.790 Hz
    M(1920, 1080, 148500, 2200, 1125, 1084, 1089, 0), M(1920, 1080, 148352, 2200, 1125, 1084, 1089, 0),
    M(1280, 720, 74250, 1650, 750, 725, 730, 0), M(1280, 720, 74176, 1650, 750, 725, 730, 0), M(1280, 720, 74250, 1980, 750, 725, 730, 0),
};
static const struct drm_mode_modeinfo twins[] = {                    // two rates within 20 mHz at one size
    M(2560, 1440, 241500, 2720, 1481, 1443, 1448, 1), M(2560, 1440, 241456, 2720, 1481, 1443, 1448, 0),   // 59.951, 59.940
};
#define N(a) ((int)(sizeof a / sizeof a[0]))
static int fails, checks;
static void expect(const char *what, const struct drm_mode_modeinfo *m, int n, mp_sel_t sel, mp_ctx_t c, int w, int h, int mhz) {
    const int i = mp_pick(m, n, &sel, &c);
    const int ok = w ? i >= 0 && m[i].hdisplay == w && m[i].vdisplay == h && mp_mhz(&m[i]) == mhz : i < 0;
    checks++; if (!ok) fails++;
    printf("  %-4s %-58s -> ", ok ? "ok" : "FAIL", what);
    if (i >= 0) printf("%dx%d at %.3f Hz", m[i].hdisplay, m[i].vdisplay, mp_mhz(&m[i]) / 1000.0); else printf("none");
    if (!ok) { if (w) printf("   (wanted %dx%d at %.3f)", w, h, mhz / 1000.0); else printf("   (wanted none)"); }
    printf("\n");
}
static void list(const char *what, const struct drm_mode_modeinfo *m, int n, mp_ctx_t c) {
    mp_sel_t l[32]; const int k = mp_list(m, n, &c, l, 32);
    printf("  menu list, %s (%d):", what, k);
    for (int i = 0; i < k; i++) printf("%s %dx%d@%.3f", i ? "," : "", l[i].w, l[i].h, l[i].mhz / 1000.0);
    printf("\n");
}
int main(void) {
    const mp_ctx_t ntsc = {59940, 0, 1, 0, 0, 0, NULL, 0, 0}, ntsc_ll = {59940, 1, 1, 0, 0, 0, NULL, 0, 0}, pal = {50000, 0, 1, 0, 0, 0, NULL, 0, 0}, raw = {59940, 0, 0, 0, 0, 0, NULL, 0, 0}, cam = {59944, 0, 1, 0, 0, 0, NULL, 0, 0};
    const mp_sel_t a = {0, 0, 0};
    printf("mode choice (app/modepick.c):\n");
    expect("ASUS, NTSC, automatic", asus, N(asus), a, ntsc, 2560, 1440, 59951);
    expect("ASUS, NTSC, lowest delay, automatic", asus, N(asus), a, ntsc_ll, 2560, 1440, 59951);
    expect("ASUS, camera measured 59.944 Hz", asus, N(asus), a, cam, 2560, 1440, 59951);
    expect("ASUS, PAL, automatic", asus, N(asus), a, pal, 1920, 1080, 50000);
    expect("ASUS, 1920x1080, rate automatic (NTSC)", asus, N(asus), (mp_sel_t){1920, 1080, 0}, ntsc, 1920, 1080, 59940);
    expect("ASUS, 1920x1080 at 120 Hz", asus, N(asus), (mp_sel_t){1920, 1080, 120000}, ntsc, 1920, 1080, 120000);
    expect("ASUS, 1920x1080 at 119.88 Hz", asus, N(asus), (mp_sel_t){1920, 1080, 119880}, ntsc, 1920, 1080, 119880);
    expect("ASUS, -R 60 (size automatic: one that has 60)", asus, N(asus), (mp_sel_t){0, 0, 60000}, ntsc, 1920, 1080, 60000);
    expect("ASUS, -R 59.94 (59.951 at the native size is within 0.1 %)", asus, N(asus), (mp_sel_t){0, 0, 59940}, ntsc, 2560, 1440, 59951);
    expect("ASUS, -W 1280 -H 720", asus, N(asus), (mp_sel_t){1280, 720, 0}, ntsc, 1280, 720, 59940);
    expect("ASUS, -W 1280 -H 720 -R 60", asus, N(asus), (mp_sel_t){1280, 720, 60000}, ntsc, 1280, 720, 60000);
    expect("ASUS, 3840x2160 (not offered)", asus, N(asus), (mp_sel_t){3840, 2160, 0}, ntsc, 0, 0, 0);
    expect("ASUS, AA_MODE_BY_STD=0", asus, N(asus), a, raw, 2560, 1440, 59951);
    expect("ASUS, AA_MODE_BY_STD=0, 1920x1080", asus, N(asus), (mp_sel_t){1920, 1080, 0}, raw, 1920, 1080, 120000);
    expect("ASUS, pixel clock at most 200 MHz", asus, N(asus), a, (mp_ctx_t){59940, 0, 1, 200000, 0, 0, NULL, 0, 0}, 1920, 1080, 59940);
    expect("stick, NTSC", stick, N(stick), a, ntsc, 1920, 1080, 59940);
    expect("stick, PAL", stick, N(stick), a, pal, 1920, 1080, 50000);
    expect("stick, pixel clock at most 74.25 MHz", stick, N(stick), a, (mp_ctx_t){59940, 0, 1, 74250, 0, 0, NULL, 0, 0}, 1280, 720, 59940);
    expect("4K TV, NTSC", tv4k, N(tv4k), a, ntsc, 3840, 2160, 59940);
    expect("4K TV, PAL", tv4k, N(tv4k), a, pal, 3840, 2160, 50000);
    expect("4K TV, NTSC, automatic at most 2560x1600 (the box)", tv4k, N(tv4k), a, (mp_ctx_t){59940, 0, 1, 0, 2560, 1600, NULL, 0, 0}, 1920, 1080, 59940);
    expect("4K TV, PAL, automatic at most 2560x1600", tv4k, N(tv4k), a, (mp_ctx_t){50000, 0, 1, 0, 2560, 1600, NULL, 0, 0}, 1920, 1080, 50000);
    expect("4K TV, 3840x2160 asked, automatic at most 2560x1600", tv4k, N(tv4k), (mp_sel_t){3840, 2160, 0}, (mp_ctx_t){59940, 0, 1, 0, 2560, 1600, NULL, 0, 0}, 3840, 2160, 59940);
    expect("ASUS, automatic at most 2560x1600", asus, N(asus), a, (mp_ctx_t){59940, 0, 1, 0, 2560, 1600, NULL, 0, 0}, 2560, 1440, 59951);
    // the VRX Pro's board cap (app/boards/ascent_vrx_pro.c: AUTO at most 1920x1080, TV timings; 2560x1440 at 241.5 MHz
    // was unreliable on the tested monitor, 2026-11-30): 1080p59.94 on the ASUS, its 1440p still there when asked
    expect("ASUS, automatic at most 1920x1080 (VRX Pro)", asus, N(asus), a, (mp_ctx_t){59940, 0, 1, 0, 1920, 1080, NULL, 0, 0}, 1920, 1080, 59940);
    expect("ASUS, PAL, automatic at most 1920x1080", asus, N(asus), a, (mp_ctx_t){50000, 0, 1, 0, 1920, 1080, NULL, 0, 0}, 1920, 1080, 50000);
    expect("ASUS, 2560x1440 asked, automatic at most 1920x1080", asus, N(asus), (mp_sel_t){2560, 1440, 0}, (mp_ctx_t){59940, 0, 1, 0, 1920, 1080, NULL, 0, 0}, 2560, 1440, 59951);
    expect("4K TV, automatic at most 1920x1080", tv4k, N(tv4k), a, (mp_ctx_t){59940, 0, 1, 0, 1920, 1080, NULL, 0, 0}, 1920, 1080, 59940);
    expect("stick, automatic at most 1920x1080", stick, N(stick), a, (mp_ctx_t){59940, 0, 1, 0, 1920, 1080, NULL, 0, 0}, 1920, 1080, 59940);
    expect("4K TV, pixel clock at most 300 MHz", tv4k, N(tv4k), a, (mp_ctx_t){59940, 0, 1, 300000, 0, 0, NULL, 0, 0}, 1920, 1080, 59940);
    expect("1366x768 TV (59.79 Hz native), NTSC", tv768, N(tv768), a, ntsc, 1920, 1080, 59940);
    expect("1366x768 TV, PAL (no 50 Hz at 1080: 720p50)", tv768, N(tv768), a, pal, 1280, 720, 50000);
    expect("two 1440p rates 11 mHz apart: 59.94 wins", twins, N(twins), a, ntsc, 2560, 1440, 59940);
    list("ASUS", asus, N(asus), ntsc);
    list("stick", stick, N(stick), ntsc);
    list("4K TV", tv4k, N(tv4k), ntsc);
    list("1366x768 TV", tv768, N(tv768), ntsc);
    list("two rates 11 mHz apart", twins, N(twins), ntsc);
    { mp_sel_t l[32]; const int k = mp_list(twins, N(twins), &ntsc, l, 32); checks++; if (k != 1 || l[0].mhz != 59940) { fails++; printf("  FAIL twins list\n"); } }
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
