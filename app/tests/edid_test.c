// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// app/edid.c and the EDID-based mode choice (app/modepick.c mp_flags, mp_pick, mp_rank) on the PC:
//   cc -O2 -o edid_test app/tests/edid_test.c app/edid.c app/modepick.c -lm && ./edid_test app/tests/edid   (make apptest)
// Real EDIDs in app/tests/edid/ (serial numbers taken out; sources in app/tests/edid/SOURCES.txt): the bench's capture
// card (read on the box 2026-12-08), ASUS monitors, AR / video glasses; and screens made up here (strict glasses that
// list 60 / 90 / 120 Hz only, 60 Hz only, 50 + 60 Hz, a FreeSync TV). For each screen the list the kernel would give
// (its formats, with the 1000/1001 twins it adds when there is a CTA block) goes through the choice for an NTSC and a
// PAL camera in TEAR-FREE on the VRX Pro (automatic at most 1920x1080), and the result is checked.
#include "../edid.h"
#include "../modepick.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { fails++; printf("  FAIL "); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- a kernel-like mode list from an EDID -----------------------------------------------------------------------
// CTA-861 / DMT timings for the formats given without one (VICs, standard and established timings)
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
    if (!e->cta) return;                                        // (the kernel adds the twins only with a CTA block)
    const int n0 = nk;
    for (int i = 0; i < n0; i++) {
        const int hz = (mp_mhz(&km[i]) + 500) / 1000; const tim_t *t = cea(km[i].hdisplay, km[i].vdisplay, hz);
        if (!t || t->ht != km[i].htotal || t->vt != km[i].vtotal || (hz % 6) || t->clk != (int)km[i].clock || km[i].hdisplay < 1280) continue;
        kadd(km[i].hdisplay, km[i].vdisplay, (t->clk * 1000 + 500) / 1001, km[i].htotal, km[i].vtotal, km[i].vsync_start, km[i].vsync_end, 0);
    }
}
static int load(const char *dir, const char *name, uint8_t *b, size_t max) {
    char p[512]; snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb"); if (!f) return -1;
    const size_t n = fread(b, 1, max, f); fclose(f);
    return (int)n;
}

// ---- made-up EDIDs ----------------------------------------------------------------------------------------------
typedef struct { int clk_khz, ha, hb, va, vb; } dtd_t;
static void put_dtd(uint8_t *d, const dtd_t *t) {
    memset(d, 0, 18);
    const int c = t->clk_khz / 10;
    d[0] = (uint8_t)c; d[1] = (uint8_t)(c >> 8); d[2] = (uint8_t)t->ha; d[3] = (uint8_t)t->hb; d[4] = (uint8_t)((t->ha >> 8) << 4 | (t->hb >> 8));
    d[5] = (uint8_t)t->va; d[6] = (uint8_t)t->vb; d[7] = (uint8_t)((t->va >> 8) << 4 | (t->vb >> 8));
    d[8] = 88; d[9] = 44; d[10] = 4 << 4 | 5; d[17] = 0x1e;
}
static void fix_sum(uint8_t *b) { unsigned s = 0; for (int i = 0; i < 127; i++) s += b[i]; b[127] = (uint8_t)(0x100 - (s & 0xff)); }
// base block: up to 3 DTDs, a name, a range descriptor (vmin 0: none); an optional CTA block with VICs and a FreeSync range
static size_t make_edid(uint8_t *b, const char *name, const dtd_t *d, int nd, int vmin, int vmax, const uint8_t *vic, int nvic, int fs_min, int fs_max) {
    memset(b, 0, 256);
    static const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    memcpy(b, hdr, 8); b[8] = 0x04; b[9] = 0x43; b[10] = 0x34; b[11] = 0x12; b[12] = 0x78; b[13] = 0x56; b[16] = 1; b[17] = 30; b[18] = 1; b[19] = 3; b[20] = 0x80;
    for (int i = 38; i < 54; i++) b[i] = 1;
    int k = 0;
    for (; k < nd && k < 2; k++) put_dtd(b + 54 + 18 * k, &d[k]);
    uint8_t *x = b + 54 + 18 * k++;
    x[3] = 0xfc; { int j = 0; for (; name[j] && j < 13; j++) x[5 + j] = (uint8_t)name[j]; if (j < 13) { x[5 + j] = 0x0a; for (j++; j < 13; j++) x[5 + j] = ' '; } }
    if (vmin) { x = b + 54 + 18 * k++; x[3] = 0xfd; x[5] = (uint8_t)vmin; x[6] = (uint8_t)vmax; x[7] = 30; x[8] = 160; x[9] = 30; x[10] = 0; x[11] = 0x0a; }
    else if (nd > 2) { put_dtd(b + 54 + 18 * k++, &d[2]); }
    while (k < 4) { x = b + 54 + 18 * k++; x[3] = 0x10; }
    const int cta = nvic > 0 || fs_max > 0;
    b[126] = (uint8_t)cta; fix_sum(b);
    if (!cta) return 128;
    uint8_t *c = b + 128; int o = 4;
    c[0] = 2; c[1] = 3;
    if (nvic) { c[o++] = (uint8_t)(2 << 5 | nvic); for (int i = 0; i < nvic; i++) c[o++] = vic[i]; }
    c[o++] = 3 << 5 | 5; c[o++] = 0x03; c[o++] = 0x0c; c[o++] = 0x00; c[o++] = 0x10; c[o++] = 0x00;   // HDMI VSDB
    if (fs_max) { c[o++] = 3 << 5 | 8; c[o++] = 0x1a; c[o++] = 0; c[o++] = 0; c[o++] = 1; c[o++] = 0; c[o++] = (uint8_t)fs_min; c[o++] = (uint8_t)fs_max; c[o++] = 0; }
    c[2] = (uint8_t)o; c[3] = 0x70;
    fix_sum(c);
    return 256;
}
static const dtd_t T1080_60 = {148500, 1920, 280, 1080, 45}, T1080_90 = {222750, 1920, 280, 1080, 45}, T1080_120 = {297000, 1920, 280, 1080, 45},
                   T1080_50 = {148500, 1920, 720, 1080, 45}, T1080_5994 = {148352, 1920, 280, 1080, 45};

// ---- the choice for one screen ----------------------------------------------------------------------------------
static void choice(const char *what, const uint8_t *b, size_t n, int ntsc_w, int ntsc_h, int ntsc_mhz, int ntsc_sync, int pal_w, int pal_h, int pal_mhz, int pal_sync) {
    edid_info_t e; edid_parse(b, n, &e);
    kernel_list(&e);
    unsigned char fl[96]; const int kind = mp_flags(km, nk, &e, 2, fl);
    char id[64];
    printf("  %-44s %-34s %s, %d modes from the kernel\n", what, edid_ident(&e, id, sizeof id), kind == MP_SINK_VRR ? "VRR" : kind == MP_SINK_MULTI ? "multisync" : "strict", nk);
    for (int std = 0; std < 2; std++) {
        const mp_ctx_t c = {std ? 50000 : 59940, 0, 1, 0, 1920, 1080, fl, 1, 0};
        const mp_sel_t a = {0, 0, 0};
        const int i = mp_pick(km, nk, &a, &c);
        const int ww = std ? pal_w : ntsc_w, wh = std ? pal_h : ntsc_h, wm = std ? pal_mhz : ntsc_mhz, ws = std ? pal_sync : ntsc_sync;
        const int ok = i >= 0 && km[i].hdisplay == ww && km[i].vdisplay == wh && abs(mp_mhz(&km[i]) - wm) <= 2 && ((fl[i] & MP_SYNC) && !mp_judder(mp_mhz(&km[i]), c.cam_mhz)) == ws;
        checks++; if (!ok) fails++;
        printf("    %-4s %s: ", ok ? "ok" : "FAIL", std ? "PAL " : "NTSC");
        if (i >= 0) printf("%dx%d at %.3f Hz, Refresh Sync %s, model %.1f ms%s", km[i].hdisplay, km[i].vdisplay, mp_mhz(&km[i]) / 1000.0, (fl[i] & MP_SYNC) && !mp_judder(mp_mhz(&km[i]), c.cam_mhz) ? "on" : "off",
                           mp_model_us(mp_mhz(&km[i]), c.cam_mhz, fl[i] & MP_SYNC) / 1000.0, mp_judder(mp_mhz(&km[i]), c.cam_mhz) ? ", judder" : "");
        else printf("none");
        if (!ok) printf("   (wanted %dx%d at %.3f, sync %d)", ww, wh, wm / 1000.0, ws);
        printf("\n");
        int idx[8]; const int k = mp_rank(km, nk, &c, idx, 8);
        printf("         HDMI test order:");
        for (int j = 0; j < k; j++) printf("%s %dx%d@%.2f%s", j ? "," : "", km[idx[j]].hdisplay, km[idx[j]].vdisplay, mp_mhz(&km[idx[j]]) / 1000.0, fl[idx[j]] & MP_AUTO ? "" : "?");
        printf("\n");
        CHECK(k > 0 && i >= 0 && idx[0] == i, "%s: the HDMI test starts with the automatic choice", what);
    }
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "app/tests/edid";
    static uint8_t b[4096]; int n;
    printf("EDID parsing (app/edid.c):\n");
    // the bench's capture card, as read on the box
    n = load(dir, "capture_hd_to_usb.bin", b, sizeof b);
    CHECK(n == 256, "capture card EDID: %d bytes", n);
    if (n > 0) {
        edid_info_t e; CHECK(edid_parse(b, (size_t)n, &e) == 0 && e.valid && !e.bad_checksum, "capture card parsed");
        CHECK(!strcmp(e.name, "HD TO USB"), "name '%s'", e.name);
        CHECK(e.has_range && e.vmin_hz == 24 && e.vmax_hz == 85, "range %d-%d", e.vmin_hz, e.vmax_hz);
        CHECK(e.cta && e.nvic == 14 && e.vic[0] == 16 && e.vic[1] == 31, "VICs");
        CHECK(e.hdmi && e.hdmi_max_tmds_mhz == 300, "HDMI VSDB %d MHz", e.hdmi_max_tmds_mhz);
        CHECK(edid_lists(&e, 1920, 1080, 60000, 0) == ED_EXACT, "1080p60 listed");
        CHECK(edid_lists(&e, 1920, 1080, 59940, 0) == ED_TWIN, "1080p59.94 a twin");
        CHECK(edid_lists(&e, 1920, 1080, 50000, 0) == ED_EXACT, "1080p50 listed");
        CHECK(edid_lists(&e, 1920, 1080, 120000, 0) == ED_NONE, "1080p120 not listed");
        CHECK(edid_lists(&e, 1920, 1080, 60000, 1) == ED_EXACT, "1080i60 listed");
        CHECK(edid_lists(&e, 2560, 1440, 59998, 0) == ED_EXACT, "1440p from its CTA DTD");
        CHECK(edid_range_covers(&e, 59940) && !edid_range_covers(&e, 85000) && !edid_range_covers(&e, 120000), "range covers");
        CHECK(!edid_vrr_range(&e, NULL, NULL), "no VRR");
        static char s[8192]; const size_t l = edid_summary(&e, s, sizeof s);
        CHECK(l > 100 && strstr(s, "HD TO USB") && strstr(s, "24-85 Hz"), "summary");
        uint8_t c2[256]; memcpy(c2, b, 256);
        CHECK(edid_strip_serial(c2, 256) == 0, "a stripped EDID stays as it is");
    }
    {   // serial numbers out: the 32-bit one and a serial string descriptor; checksums right after
        uint8_t x[256]; make_edid(x, "TEST", &T1080_60, 1, 0, 0, NULL, 0, 0, 0);
        x[90 + 3] = 0xff; memcpy(x + 90 + 5, "SN123456789\n ", 13); x[90] = x[91] = x[92] = 0; fix_sum(x);
        CHECK(edid_strip_serial(x, 128) == 1, "strip: one block changed");
        edid_info_t e; edid_parse(x, 128, &e);
        CHECK(!e.bad_checksum && !x[12] && !x[13] && !x[14] && !x[15] && !memchr(x + 95, '1', 13), "strip: serial gone, checksum right");
        CHECK(!strcmp(e.name, "TEST"), "strip: name kept");
    }
    {   // the ASUS VG27AQ5A (DisplayPort EDID: DisplayID timings, FreeSync)
        n = load(dir, "asus_vg27aq5a_dp_aus2718.bin", b, sizeof b);
        edid_info_t e; CHECK(n == 384 && edid_parse(b, (size_t)n, &e) == 0 && !e.bad_checksum, "ASUS VG27AQ5A parsed");
        int mn, mx; CHECK(edid_vrr_range(&e, &mn, &mx) && mn == 48 && mx == 200, "VG27AQ5A FreeSync %d-%d", mn, mx);
        CHECK(e.displayid && edid_lists(&e, 2560, 1440, 200002, 0) == ED_EXACT, "VG27AQ5A DisplayID 1440p200");
        CHECK(edid_lists(&e, 2560, 1440, 59951, 0) == ED_EXACT && edid_lists(&e, 1920, 1080, 119880, 0) == ED_TWIN, "VG27AQ5A 1440p59.951, 1080p119.88 twin");
    }
    {   // every file in the corpus parses with good checksums and a name
        static const char *const files[] = {"asus_vg27aq3a_hdmi_aus27ef.bin", "nreal_air_2018fw_mrg3132.bin", "nreal_air_2023_60only_mrg3132.bin",
            "nreal_air_2023_cta_90_60_120_mrg3132.bin", "nreal_light_mrg3131.bin", "rayneo_air4pro_smartglasses_tcl03d4.bin", "rayneo_air_smartglasses_tcl03d4.bin",
            "rayneo_smartglasses_tcl03d5.bin", "rokid_air_lbt4752.bin", "rokid_max_60_120_lbt4753.bin", "rokid_max_60only_lbt4753.bin",
            "sony_hmd_hmz_t1_probable_sny6d02.bin", "viture_cvt3132.bin", "xreal_one_pro_3d_mode.bin", "xreal_one_pro_normal_mode.bin"};
        for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
            n = load(dir, files[i], b, sizeof b); edid_info_t e;
            CHECK(n >= 128 && edid_parse(b, (size_t)n, &e) == 0 && !e.bad_checksum && e.name[0] && e.nmodes > 0, "%s parses", files[i]);
            uint8_t c2[512]; memcpy(c2, b, (size_t)n); CHECK(edid_strip_serial(c2, (size_t)n) == 0, "%s: no serial left", files[i]);
        }
    }
    CHECK(edid_parse((const uint8_t *)"not an edid at all, not at all, not at all, not at all, not at all, not at all, not at all, not at all, not at all, not at all, not", 128, &(edid_info_t){0}) == -1, "not an EDID");

    printf("mode choice from the EDID, TEAR-FREE, automatic, VRX Pro (at most 1920x1080):\n");
    //                                                                                   NTSC                    PAL
#define CH(file, what, nw, nh, nm, ns, pw, ph, pm, ps) do { n = load(dir, file, b, sizeof b); if (n > 0) choice(what, b, (size_t)n, nw, nh, nm, ns, pw, ph, pm, ps); else CHECK(0, "%s missing", file); } while (0)
    CH("capture_hd_to_usb.bin", "capture card (bench)", 1920, 1080, 59940, 1, 1920, 1080, 50000, 1);
    CH("asus_vg27aq3a_hdmi_aus27ef.bin", "ASUS VG27AQ3A (HDMI, FreeSync 48-144)", 1920, 1080, 119880, 1, 1920, 1080, 100000, 1);
    CH("asus_vg27aq5a_dp_aus2718.bin", "ASUS VG27AQ5A (DP EDID, FreeSync 48-200)", 1920, 1080, 119880, 1, 1920, 1080, 100000, 1);
    CH("nreal_air_2023_cta_90_60_120_mrg3132.bin", "XREAL Air (90 / 60 / 120 Hz, CTA)", 1920, 1080, 120000, 0, 1920, 1080, 120000, 0);
    CH("xreal_one_pro_normal_mode.bin", "XREAL One Pro (90 / 60 / 120 Hz)", 1920, 1080, 120000, 0, 1920, 1080, 120000, 0);
    CH("nreal_air_2023_60only_mrg3132.bin", "XREAL Air (60 Hz only)", 1920, 1080, 60000, 0, 1920, 1080, 60000, 0);
    CH("nreal_light_mrg3131.bin", "Nreal Light (60 Hz only)", 1920, 1080, 60000, 0, 1920, 1080, 60000, 0);
    CH("rokid_air_lbt4752.bin", "Rokid Air (60 Hz, VIC 16)", 1920, 1080, 60000, 0, 1920, 1080, 60000, 0);
    CH("rokid_max_60_120_lbt4753.bin", "Rokid Max (60 / 120 Hz)", 1920, 1080, 120000, 0, 1920, 1080, 120000, 0);
    CH("viture_cvt3132.bin", "VITURE (60 / 90 / 120 Hz)", 1920, 1080, 120000, 0, 1920, 1080, 120000, 0);
    CH("rayneo_smartglasses_tcl03d5.bin", "RayNeo (120.01 / 59.97 Hz)", 1920, 1080, 120013, 0, 1920, 1080, 120013, 0);
    CH("rayneo_air_smartglasses_tcl03d4.bin", "RayNeo Air (60 Hz, VIC 16)", 1920, 1080, 60000, 0, 1920, 1080, 60000, 0);
    CH("sony_hmd_hmz_t1_probable_sny6d02.bin", "Sony HMD (TV-like: 50 and 60 Hz)", 1280, 720, 59940, 1, 1280, 720, 50000, 1);
    {
        uint8_t x[256]; size_t m;
        const dtd_t s3[3] = {T1080_60, T1080_90, T1080_120}, s1[1] = {T1080_60}, s56[2] = {T1080_60, T1080_50}, s5994[1] = {T1080_5994};
        static const uint8_t tvv[] = {16, 31, 63, 64, 4, 19};
        m = make_edid(x, "STRICT 3", s3, 3, 0, 0, NULL, 0, 0, 0);
        choice("made up: 60 / 90 / 120 only, no CTA", x, m, 1920, 1080, 120000, 0, 1920, 1080, 120000, 0);
        m = make_edid(x, "STRICT 3 CTA", s3, 3, 0, 0, (const uint8_t[]){16}, 1, 0, 0);
        choice("made up: 60 / 90 / 120 + VIC 16 (59.94 twin)", x, m, 1920, 1080, 120000, 0, 1920, 1080, 120000, 0);
        m = make_edid(x, "ONLY 60", s1, 1, 0, 0, NULL, 0, 0, 0);
        choice("made up: 60 only", x, m, 1920, 1080, 60000, 0, 1920, 1080, 60000, 0);
        m = make_edid(x, "ONLY 60 CTA", s1, 1, 0, 0, (const uint8_t[]){16}, 1, 0, 0);
        choice("made up: 60 + VIC 16, no range (twin not taken)", x, m, 1920, 1080, 60000, 0, 1920, 1080, 60000, 0);
        m = make_edid(x, "FIFTY SIXTY", s56, 2, 0, 0, NULL, 0, 0, 0);
        choice("made up: 50 / 60 timings only", x, m, 1920, 1080, 60000, 0, 1920, 1080, 50000, 1);
        m = make_edid(x, "NTSC TIMING", s5994, 1, 0, 0, NULL, 0, 0, 0);
        choice("made up: a 59.94 timing only", x, m, 1920, 1080, 59940, 1, 1920, 1080, 59940, 0);
        m = make_edid(x, "TV", s1, 1, 23, 76, tvv, (int)sizeof tvv, 0, 0);
        choice("made up: TV 23-76 Hz, 1080p 50 / 60 / 100 / 120", x, m, 1920, 1080, 119880, 1, 1920, 1080, 100000, 1);
        m = make_edid(x, "TV60", s1, 1, 23, 76, (const uint8_t[]){16, 31, 4, 19}, 4, 0, 0);
        choice("made up: TV 23-76 Hz, 1080p 50 / 60", x, m, 1920, 1080, 59940, 1, 1920, 1080, 50000, 1);
        m = make_edid(x, "FS TV", s1, 1, 48, 120, (const uint8_t[]){16, 63}, 2, 48, 120);
        choice("made up: FreeSync 48-120, 1080p 60 / 120", x, m, 1920, 1080, 119880, 1, 1920, 1080, 120000, 0);
    }
    {   // the rules for Refresh Sync's setting: OFF none, ON every mode
        uint8_t x[256]; const size_t m = make_edid(x, "STRICT", (const dtd_t[]){T1080_60, T1080_120}, 2, 0, 0, NULL, 0, 0, 0);
        edid_info_t e; edid_parse(x, m, &e); kernel_list(&e); unsigned char fl[96];
        mp_flags(km, nk, &e, 1, fl); int all = 1; for (int i = 0; i < nk; i++) if (!(fl[i] & MP_SYNC)) all = 0;
        CHECK(all, "Refresh Sync ON: every mode");
        mp_flags(km, nk, &e, 0, fl); int none = 1; for (int i = 0; i < nk; i++) if (fl[i] & MP_SYNC) none = 0;
        CHECK(none, "Refresh Sync OFF: none");
        CHECK(mp_flags(km, nk, NULL, 2, fl) == MP_SINK_NONE && !fl[0], "no EDID: no flags");
        // LOW DELAY with Refresh Sync (a TV): the camera's rate (racing); on a strict screen: the fastest whole fields
        uint8_t y[256]; const size_t my = make_edid(y, "TV", (const dtd_t[]){T1080_60}, 1, 23, 76, (const uint8_t[]){16, 31, 63, 64}, 4, 0, 0);
        edid_parse(y, my, &e); kernel_list(&e); mp_flags(km, nk, &e, 2, fl);
        mp_ctx_t c = {59940, 1, 1, 0, 1920, 1080, fl, 1, 0}; const mp_sel_t a = {0, 0, 0};
        int i = mp_pick(km, nk, &a, &c);
        CHECK(i >= 0 && mp_mhz(&km[i]) == 59940, "LOW DELAY on a TV: 59.94 (racing needs the camera's rate)");
        edid_parse(x, m, &e); kernel_list(&e); mp_flags(km, nk, &e, 2, fl);
        i = mp_pick(km, nk, &a, &c);
        CHECK(i >= 0 && mp_mhz(&km[i]) == 120000, "LOW DELAY on strict glasses: 120 (no racing without Refresh Sync)");
        c.lowest = 1; i = mp_pick(km, nk, &a, &c);
        CHECK(i >= 0 && mp_mhz(&km[i]) == 60000, "LOWEST DELAY on strict glasses: 60 (the camera's rate class)");
        // a manual choice still takes any mode the kernel lists
        const mp_sel_t s = {1920, 1080, 59940}; c.lowest = 0; c.lowlat = 0;
        uint8_t z[256]; const size_t mz = make_edid(z, "S", (const dtd_t[]){T1080_60}, 1, 0, 0, (const uint8_t[]){16}, 1, 0, 0);
        edid_parse(z, mz, &e); kernel_list(&e); mp_flags(km, nk, &e, 2, fl);
        i = mp_pick(km, nk, &s, &c);
        CHECK(i >= 0 && mp_mhz(&km[i]) == 59940, "a 59.94 twin asked for by hand: set");
        mp_sel_t l[32]; const int k = mp_list(km, nk, &c, l, 32); int has5994 = 0; for (int j = 0; j < k; j++) if (l[j].mhz == 59940) has5994 = 1;
        CHECK(has5994, "the menu lists the twin");
    }
    printf("model (us, mid row): NTSC 59.94 sync %.0f, 59.94 fixed %.0f, 60 fixed %.0f, 119.88 sync %.0f, 120 fixed %.0f, 90 fixed %.0f; "
           "PAL 50 sync %.0f, 50 fixed %.0f, 100 sync %.0f, 100 fixed %.0f, 120 fixed %.0f, 60 fixed %.0f\n",
           mp_model_us(59940, 59940, 1), mp_model_us(59940, 59940, 0), mp_model_us(60000, 59940, 0), mp_model_us(119880, 59940, 1), mp_model_us(120000, 59940, 0),
           mp_model_us(90000, 59940, 0), mp_model_us(50000, 50000, 1), mp_model_us(50000, 50000, 0), mp_model_us(100000, 50000, 1), mp_model_us(100000, 50000, 0),
           mp_model_us(120000, 50000, 0), mp_model_us(60000, 50000, 0));
    printf("%d checks, %d failed\n", checks, fails);
    return fails != 0;
}
