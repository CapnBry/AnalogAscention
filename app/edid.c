// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// EDID 1.3 / 1.4 base block, CTA-861 extension (video data block, HDMI / HDMI Forum / AMD vendor blocks, its detailed
// timings, the 4:2:0 video data block) and DisplayID (type I and VII detailed timings): see edid.h.
#include "edid.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// CTA-861 video formats (VIC): size, nominal refresh (Hz), interlaced. 0 = not a format we list.
typedef struct { uint16_t w, h; uint8_t hz, il; } vic_t;
static const vic_t vics[] = {
    [1] = {640, 480, 60, 0},     [2] = {720, 480, 60, 0},     [3] = {720, 480, 60, 0},     [4] = {1280, 720, 60, 0},
    [5] = {1920, 1080, 60, 1},   [6] = {1440, 480, 60, 1},    [7] = {1440, 480, 60, 1},    [14] = {1440, 480, 60, 0},
    [15] = {1440, 480, 60, 0},   [16] = {1920, 1080, 60, 0},  [17] = {720, 576, 50, 0},    [18] = {720, 576, 50, 0},
    [19] = {1280, 720, 50, 0},   [20] = {1920, 1080, 50, 1},  [21] = {1440, 576, 50, 1},   [22] = {1440, 576, 50, 1},
    [29] = {1440, 576, 50, 0},   [30] = {1440, 576, 50, 0},   [31] = {1920, 1080, 50, 0},  [32] = {1920, 1080, 24, 0},
    [33] = {1920, 1080, 25, 0},  [34] = {1920, 1080, 30, 0},  [35] = {2880, 480, 60, 0},   [36] = {2880, 480, 60, 0},
    [37] = {2880, 576, 50, 0},   [38] = {2880, 576, 50, 0},   [39] = {1920, 1080, 50, 1},  [40] = {1920, 1080, 100, 1},
    [41] = {1280, 720, 100, 0},  [42] = {720, 576, 100, 0},   [43] = {720, 576, 100, 0},   [46] = {1920, 1080, 120, 1},
    [47] = {1280, 720, 120, 0},  [48] = {720, 480, 120, 0},   [49] = {720, 480, 120, 0},   [52] = {720, 576, 200, 0},
    [53] = {720, 576, 200, 0},   [56] = {720, 480, 240, 0},   [57] = {720, 480, 240, 0},   [60] = {1280, 720, 24, 0},
    [61] = {1280, 720, 25, 0},   [62] = {1280, 720, 30, 0},   [63] = {1920, 1080, 120, 0}, [64] = {1920, 1080, 100, 0},
    [65] = {1280, 720, 24, 0},   [66] = {1280, 720, 25, 0},   [67] = {1280, 720, 30, 0},   [68] = {1280, 720, 50, 0},
    [69] = {1280, 720, 60, 0},   [70] = {1280, 720, 100, 0},  [71] = {1280, 720, 120, 0},  [72] = {1920, 1080, 24, 0},
    [73] = {1920, 1080, 25, 0},  [74] = {1920, 1080, 30, 0},  [75] = {1920, 1080, 50, 0},  [76] = {1920, 1080, 60, 0},
    [77] = {1920, 1080, 100, 0}, [78] = {1920, 1080, 120, 0}, [79] = {1680, 720, 24, 0},   [80] = {1680, 720, 25, 0},
    [81] = {1680, 720, 30, 0},   [82] = {1680, 720, 50, 0},   [83] = {1680, 720, 60, 0},   [84] = {1680, 720, 100, 0},
    [85] = {1680, 720, 120, 0},  [86] = {2560, 1080, 24, 0},  [87] = {2560, 1080, 25, 0},  [88] = {2560, 1080, 30, 0},
    [89] = {2560, 1080, 50, 0},  [90] = {2560, 1080, 60, 0},  [91] = {2560, 1080, 100, 0}, [92] = {2560, 1080, 120, 0},
    [93] = {3840, 2160, 24, 0},  [94] = {3840, 2160, 25, 0},  [95] = {3840, 2160, 30, 0},  [96] = {3840, 2160, 50, 0},
    [97] = {3840, 2160, 60, 0},  [98] = {4096, 2160, 24, 0},  [99] = {4096, 2160, 25, 0},  [100] = {4096, 2160, 30, 0},
    [101] = {4096, 2160, 50, 0}, [102] = {4096, 2160, 60, 0}, [103] = {3840, 2160, 24, 0}, [104] = {3840, 2160, 25, 0},
    [105] = {3840, 2160, 30, 0}, [106] = {3840, 2160, 50, 0}, [107] = {3840, 2160, 60, 0}, [108] = {1280, 720, 48, 0},
    [109] = {1280, 720, 48, 0},  [110] = {1680, 720, 48, 0},  [111] = {1920, 1080, 48, 0}, [112] = {1920, 1080, 48, 0},
    [113] = {2560, 1080, 48, 0}, [114] = {3840, 2160, 48, 0}, [115] = {4096, 2160, 48, 0}, [116] = {3840, 2160, 48, 0},
    [117] = {3840, 2160, 100, 0}, [118] = {3840, 2160, 120, 0}, [119] = {3840, 2160, 100, 0}, [120] = {3840, 2160, 120, 0},
};
#define NVICS ((int)(sizeof vics / sizeof vics[0]))
// HDMI 1.4 VSDB formats (HDMI_VIC 1..4)
static const vic_t hdmi_vics[] = {{0, 0, 0, 0}, {3840, 2160, 30, 0}, {3840, 2160, 25, 0}, {3840, 2160, 24, 0}, {4096, 2160, 24, 0}};

static int sum_ok(const uint8_t *b) { unsigned s = 0; for (int i = 0; i < 128; i++) s += b[i]; return (s & 0xff) == 0; }
static int rate_mhz(long clock_khz, long ht, long vt) { return ht > 0 && vt > 0 ? (int)((clock_khz * 1000000LL + ht * vt / 2) / (ht * vt)) : 0; }

static void add(edid_info_t *e, int w, int h, int mhz, int clk, int ht, int vt, int src, int il, int native, int y420) {
    if (w <= 0 || h <= 0 || mhz <= 0) return;
    for (int i = 0; i < e->nmodes; i++) {                      // (the same format twice: kept once, the first source)
        edid_mode_t *m = &e->mode[i];
        if (m->w == w && m->h == h && m->interlaced == il && abs(m->mhz - mhz) <= 2) {
            if (native) m->native = 1;
            if (!y420) m->y420only = 0;
            if (!m->clock_khz && clk) { m->clock_khz = clk; m->htotal = ht; m->vtotal = vt; m->mhz = mhz; }
            const int timing = src == ED_SRC_DTD || src == ED_SRC_CTA_DTD || src == ED_SRC_DISPLAYID;
            if (timing && !(m->src == ED_SRC_DTD || m->src == ED_SRC_CTA_DTD || m->src == ED_SRC_DISPLAYID)) m->src = (uint8_t)src;   // (the timing's own source)
            return;
        }
    }
    if (e->nmodes >= EDID_MAX_MODES) return;
    edid_mode_t *m = &e->mode[e->nmodes++];
    m->w = w; m->h = h; m->mhz = mhz; m->clock_khz = clk; m->htotal = ht; m->vtotal = vt;
    m->src = (uint8_t)src; m->interlaced = (uint8_t)il; m->native = (uint8_t)native; m->y420only = (uint8_t)y420;
}
// an 18-byte detailed timing descriptor
static void dtd(edid_info_t *e, const uint8_t *d, int src, int native) {
    const int clk = (d[0] | d[1] << 8) * 10;
    if (!clk) return;
    const int ha = d[2] | (d[4] & 0xf0) << 4, hb = d[3] | (d[4] & 0x0f) << 8;
    const int va = d[5] | (d[7] & 0xf0) << 4, vb = d[6] | (d[7] & 0x0f) << 8;
    const int il = (d[17] & 0x80) != 0;
    const int ht = ha + hb, vt = il ? 2 * va + 2 * vb + 1 : va + vb;   // (interlaced: the field's lines are given)
    int mhz = rate_mhz(clk, ht, vt);
    if (il) mhz *= 2;
    add(e, ha, il ? 2 * va : va, mhz, clk, ht, vt, src, il, native, 0);
}
static void vic_add(edid_info_t *e, int v, int native, int y420) {
    if (v <= 0 || v >= NVICS || !vics[v].w) return;
    add(e, vics[v].w, vics[v].h, vics[v].hz * 1000, 0, 0, 0, ED_SRC_VIC, vics[v].il, native, y420);
}
static void descriptor(edid_info_t *e, const uint8_t *d, int first) {
    if (d[0] || d[1]) { dtd(e, d, ED_SRC_DTD, first); return; }
    switch (d[3]) {
        case 0xfc: {                                             // monitor name
            int k = 0; for (; k < 13 && d[5 + k] != 0x0a && d[5 + k]; k++) e->name[k] = (char)(d[5 + k] >= 0x20 && d[5 + k] < 0x7f ? d[5 + k] : '?');
            while (k > 0 && e->name[k - 1] == ' ') k--;
            e->name[k] = 0;
            break;
        }
        case 0xfd: {                                             // range limits
            const int f = e->version == 1 && e->revision >= 4 ? d[4] : 0;
            e->has_range = 1;
            e->vmin_hz = d[5] + (f & 1 ? 255 : 0); e->vmax_hz = d[6] + (f & 2 ? 255 : 0);
            e->hmin_khz = d[7] + (f & 4 ? 255 : 0); e->hmax_khz = d[8] + (f & 8 ? 255 : 0);
            e->max_clock_mhz = d[9] * 10;
            break;
        }
        case 0xfa:                                               // more standard timings
            for (int i = 0; i < 6; i++) {
                const uint8_t a = d[5 + 2 * i], b = d[6 + 2 * i];
                if (a <= 1 && b <= 1) continue;
                const int w = (a + 31) * 8, asp = b >> 6, hz = (b & 0x3f) + 60;
                const int h = asp == 0 ? (e->revision >= 3 ? w * 10 / 16 : w) : asp == 1 ? w * 3 / 4 : asp == 2 ? w * 4 / 5 : w * 9 / 16;
                add(e, w, h, hz * 1000, 0, 0, 0, ED_SRC_STD, 0, 0, 0);
            }
            break;
        default: break;
    }
}
static void base(edid_info_t *e, const uint8_t *b) {
    const unsigned mk = (unsigned)b[8] << 8 | b[9];
    e->mfg[0] = (char)('@' + (mk >> 10 & 31)); e->mfg[1] = (char)('@' + (mk >> 5 & 31)); e->mfg[2] = (char)('@' + (mk & 31)); e->mfg[3] = 0;
    e->product = (unsigned)b[10] | (unsigned)b[11] << 8;
    e->week = b[16]; e->year = b[17] ? 1990 + b[17] : 0; e->version = b[18]; e->revision = b[19];
    e->digital = (b[20] & 0x80) != 0;
    e->continuous = e->revision >= 4 && (b[24] & 1);
    static const struct { uint16_t w, h; uint8_t hz; } est[17] = {
        {720, 400, 70}, {720, 400, 88}, {640, 480, 60}, {640, 480, 67}, {640, 480, 72}, {640, 480, 75}, {800, 600, 56}, {800, 600, 60},
        {800, 600, 72}, {800, 600, 75}, {832, 624, 75}, {1024, 768, 0}, {1024, 768, 60}, {1024, 768, 70}, {1024, 768, 75}, {1280, 1024, 75},
        {1152, 870, 75}};
    for (int i = 0; i < 17; i++)
        if (b[35 + i / 8] & (0x80 >> (i % 8)) && est[i].hz) add(e, est[i].w, est[i].h, est[i].hz * 1000, 0, 0, 0, ED_SRC_EST, 0, 0, 0);
    for (int i = 0; i < 8; i++) {
        const uint8_t a = b[38 + 2 * i], c = b[39 + 2 * i];
        if (a <= 1 && c <= 1) continue;
        const int w = (a + 31) * 8, asp = c >> 6, hz = (c & 0x3f) + 60;
        const int h = asp == 0 ? (e->revision >= 3 ? w * 10 / 16 : w) : asp == 1 ? w * 3 / 4 : asp == 2 ? w * 4 / 5 : w * 9 / 16;
        add(e, w, h, hz * 1000, 0, 0, 0, ED_SRC_STD, 0, 0, 0);
    }
    // the four descriptors: the version / revision first (the range descriptor's flags depend on it)
    for (int i = 0; i < 4; i++) descriptor(e, b + 54 + 18 * i, i == 0);
}
static void cta(edid_info_t *e, const uint8_t *b) {
    e->cta = 1; e->cta_rev = b[1];
    int d = b[2];
    if (d < 4 || d > 127) d = d == 0 ? 4 : 127;                 // (0: no data blocks, no timings)
    for (int i = 4; i < d && i < 127;) {
        const int tag = b[i] >> 5, len = b[i] & 31; const uint8_t *p = b + i + 1;
        if (i + 1 + len > d) break;
        if (tag == 2) {                                          // video data block
            for (int k = 0; k < len; k++) {
                int v = p[k], native = 0;
                if (v >= 129 && v <= 192) { v -= 128; native = 1; }
                if (e->nvic < EDID_MAX_VICS) e->vic[e->nvic++] = (uint8_t)v;
                vic_add(e, v, native, 0);
            }
        } else if (tag == 3 && len >= 3) {                       // vendor specific
            const unsigned oui = (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16;
            if (oui == 0x000c03) {                               // HDMI 1.x
                e->hdmi = 1;
                if (len >= 7) e->hdmi_max_tmds_mhz = p[6] * 5;
                if (len >= 8) {
                    int k = 8; const int fl = p[7];
                    if (fl & 0x80) k += 2;                       // latencies
                    if (fl & 0x40) k += 2;                       // interlaced latencies
                    if ((fl & 0x20) && k + 1 < len) {            // HDMI video present: the 4K formats
                        const int nv = p[k + 1] >> 5; k += 2;
                        for (int j = 0; j < nv && k + j < len; j++) {
                            const int hv = p[k + j];
                            if (hv >= 1 && hv <= 4) add(e, hdmi_vics[hv].w, hdmi_vics[hv].h, hdmi_vics[hv].hz * 1000, 0, 0, 0, ED_SRC_HDMI_VIC, 0, 0, 0);
                        }
                    }
                }
            } else if (oui == 0xc45dd8) {                        // HDMI Forum
                e->hf = 1;
                if (len >= 5) e->hf_max_tmds_mhz = p[4] * 5;
                if (len >= 11) {
                    e->vrr_min_hz = p[9] & 0x3f;
                    e->vrr_max_hz = (p[9] >> 6) << 8 | p[10];
                    if (e->vrr_max_hz <= e->vrr_min_hz) e->vrr_min_hz = e->vrr_max_hz = 0;
                }
            } else if (oui == 0x00001a && len >= 7) {            // AMD (FreeSync): version, then min / max refresh
                e->freesync = 1; e->fs_min_hz = p[5]; e->fs_max_hz = p[6];
                if (e->fs_max_hz <= e->fs_min_hz) e->fs_min_hz = e->fs_max_hz = 0, e->freesync = 0;
            }
        } else if (tag == 7 && len >= 1 && p[0] == 0x0e) {       // YCbCr 4:2:0 video data block (these formats only as 4:2:0)
            for (int k = 1; k < len; k++) { const int v = p[k]; vic_add(e, v >= 129 && v <= 192 ? v - 128 : v, 0, 1); }
        }
        i += 1 + len;
    }
    for (int i = d; i + 18 <= 127 && (b[i] || b[i + 1]); i += 18) dtd(e, b + i, ED_SRC_CTA_DTD, 0);
}
// DisplayID 1.x / 2.x section in an extension block (tag 0x70): type I (0x03) and type VII (0x22) detailed timings
static void displayid(edid_info_t *e, const uint8_t *b) {
    e->displayid = 1;
    const int len = b[2]; int i = 5;
    while (i + 3 <= 5 + len && i + 3 <= 127) {
        const int tag = b[i], blen = b[i + 2]; const uint8_t *p = b + i + 3;
        if (i + 3 + blen > 127) break;
        if (tag == 0x03 || tag == 0x22) {
            for (int k = 0; k + 20 <= blen; k += 20) {
                const uint8_t *t = p + k;
                const long clk = ((long)t[0] | (long)t[1] << 8 | (long)t[2] << 16) + 1;
                const long clk_khz = tag == 0x03 ? clk * 10 : clk;
                const int ha = (t[4] | t[5] << 8) + 1, hb = (t[6] | t[7] << 8) + 1, va = (t[12] | t[13] << 8) + 1, vb = (t[14] | t[15] << 8) + 1;
                const int il = (t[3] & 0x10) != 0;
                add(e, ha, va, rate_mhz(clk_khz, ha + hb, va + vb) * (il ? 2 : 1), (int)clk_khz, ha + hb, va + vb, ED_SRC_DISPLAYID, il, (t[3] & 0x80) != 0, 0);
            }
        }
        if (!tag && !blen) break;
        i += 3 + blen;
    }
}
int edid_parse(const uint8_t *b, size_t n, edid_info_t *e) {
    memset(e, 0, sizeof *e);
    static const uint8_t hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    if (!b || n < 128 || memcmp(b, hdr, 8)) return -1;
    e->valid = 1; e->nblocks = 1;
    if (!sum_ok(b)) e->bad_checksum++;
    base(e, b);
    const size_t nb = n / 128;
    for (size_t k = 1; k < nb && k <= (size_t)b[126] + 0 && k < 32; k++) {
        const uint8_t *x = b + 128 * k;
        e->nblocks++;
        if (!sum_ok(x)) e->bad_checksum++;
        if (x[0] == 0x02) cta(e, x);
        else if (x[0] == 0x70) displayid(e, x);
    }
    return 0;
}
static int near(int a, int b, int tol_per_10k) { return (long)abs(a - b) * 10000 <= (long)b * tol_per_10k; }
int edid_lists(const edid_info_t *e, int w, int h, int mhz, int il) {
    int best = ED_NONE;
    if (!e || !e->valid) return ED_NONE;
    for (int i = 0; i < e->nmodes && best < ED_EXACT; i++) {
        const edid_mode_t *m = &e->mode[i];
        if (m->w != w || m->h != h || !m->interlaced != !il) continue;
        const int tol = m->src == ED_SRC_EST || m->src == ED_SRC_STD ? 5 : 3;    // (0.05 % / 0.03 %)
        if (near(mhz, m->mhz, tol)) { best = ED_EXACT; break; }
        const int down = (int)((long long)m->mhz * 1000 / 1001), up = (int)((long long)m->mhz * 1001 / 1000);
        if (near(mhz, down, 3) || near(mhz, up, 3)) best = ED_TWIN;
    }
    return best;
}
int edid_range_covers(const edid_info_t *e, int mhz) {
    if (!e || !e->has_range || e->vmax_hz <= 0) return 0;
    return (long)e->vmin_hz * 1000 * 1000 <= (long)mhz * 995 && (long)e->vmax_hz * 1000 * 1000 >= (long)mhz * 1005;
}
int edid_vrr_range(const edid_info_t *e, int *mn, int *mx) {
    int a = 0, b = 0;
    if (e && e->freesync && e->fs_max_hz > e->fs_min_hz) { a = e->fs_min_hz; b = e->fs_max_hz; }
    if (e && e->vrr_max_hz > e->vrr_min_hz && e->vrr_min_hz > 0 && e->vrr_max_hz - e->vrr_min_hz > b - a) { a = e->vrr_min_hz; b = e->vrr_max_hz; }
    if (mn) *mn = a;
    if (mx) *mx = b;
    return b > a;
}
int edid_preferred(const edid_info_t *e) {
    if (!e || !e->valid) return -1;
    for (int i = 0; i < e->nmodes; i++) if (e->mode[i].native && (e->mode[i].src == ED_SRC_DTD || e->mode[i].src == ED_SRC_DISPLAYID)) return i;
    for (int i = 0; i < e->nmodes; i++) if (e->mode[i].src == ED_SRC_DTD || e->mode[i].src == ED_SRC_CTA_DTD || e->mode[i].src == ED_SRC_DISPLAYID) return i;
    return e->nmodes ? 0 : -1;
}
const char *edid_ident(const edid_info_t *e, char *b, size_t n) {
    if (!e || !e->valid) snprintf(b, n, "no EDID");
    else snprintf(b, n, "%s%s%s 0x%04x%s%.0d%s", e->name[0] ? e->name : "", e->name[0] ? ", " : "", e->mfg, e->product, e->year ? " (" : "", e->year, e->year ? ")" : "");
    return b;
}
static const char *src_name(int s) {
    static const char *const n[] = {"DTD", "CTA DTD", "VIC", "standard", "established", "HDMI VIC", "DisplayID"};
    return s >= 0 && s < 7 ? n[s] : "?";
}
size_t edid_summary(const edid_info_t *e, char *b, size_t n) {
    size_t o = 0;
#define SP(...) do { if (o < n) { const int k_ = snprintf(b + o, n - o, __VA_ARGS__); if (k_ > 0) o += (size_t)k_; if (o >= n) o = n ? n - 1 : 0; } } while (0)
    if (!n) return 0;
    b[0] = 0;
    if (!e || !e->valid) { SP("no EDID\n"); return o; }
    char id[64];
    SP("screen: %s\n", edid_ident(e, id, sizeof id));
    SP("EDID %d.%d, %d block%s%s, %s input%s\n", e->version, e->revision, e->nblocks, e->nblocks == 1 ? "" : "s", e->bad_checksum ? " (bad checksum)" : "", e->digital ? "digital" : "analog",
       e->continuous ? ", continuous frequency" : "");
    if (e->has_range) SP("range limits: vertical %d-%d Hz, horizontal %d-%d kHz, pixel clock up to %d MHz\n", e->vmin_hz, e->vmax_hz, e->hmin_khz, e->hmax_khz, e->max_clock_mhz);
    else SP("range limits: none\n");
    if (e->cta) {
        SP("CTA-861 rev %d, VICs:", e->cta_rev);
        for (int i = 0; i < e->nvic; i++) SP(" %d", e->vic[i]);
        SP("\n");
    }
    if (e->hdmi) SP("HDMI 1.x VSDB, max TMDS %d MHz\n", e->hdmi_max_tmds_mhz);
    if (e->hf) SP("HDMI Forum VSDB, max TMDS %d MHz, VRR %d-%d Hz\n", e->hf_max_tmds_mhz, e->vrr_min_hz, e->vrr_max_hz);
    if (e->freesync) SP("AMD FreeSync VSDB, %d-%d Hz\n", e->fs_min_hz, e->fs_max_hz);
    if (e->displayid) SP("DisplayID extension\n");
    SP("listed modes (%d):\n", e->nmodes);
    for (int i = 0; i < e->nmodes; i++) {
        const edid_mode_t *m = &e->mode[i];
        SP("  %dx%d%s %.3f Hz  %s%s%s", m->w, m->h, m->interlaced ? "i" : "", m->mhz / 1000.0, src_name(m->src), m->native ? ", native" : "", m->y420only ? ", 4:2:0 only" : "");
        if (m->clock_khz) SP(", %d kHz, %d x %d", m->clock_khz, m->htotal, m->vtotal);
        SP("\n");
    }
#undef SP
    return o;
}
int edid_strip_serial(uint8_t *b, size_t n) {
    int changed = 0;
    for (size_t k = 0; k + 128 <= n && k < 32 * 128; k += 128) {
        uint8_t *x = b + k; int ch = 0;
        if (k == 0) {
            if (x[12] | x[13] | x[14] | x[15]) { memset(x + 12, 0, 4); ch = 1; }
            for (int d = 54; d <= 108; d += 18)
                if (!x[d] && !x[d + 1] && !x[d + 2] && x[d + 3] == 0xff) {
                    uint8_t blank[13]; memset(blank, ' ', 13); blank[0] = 0x0a;
                    if (memcmp(x + d + 5, blank, 13)) { memcpy(x + d + 5, blank, 13); ch = 1; }
                }
        } else if (x[0] == 0x70) {                               // DisplayID product id block: its serial
            const int len = x[2]; int i = 5;
            while (i + 3 <= 5 + len && i + 3 <= 127) {
                const int tag = x[i], blen = x[i + 2];
                if (i + 3 + blen > 127) break;
                if ((tag == 0x00 || tag == 0x20) && blen >= 12 && (x[i + 8] | x[i + 9] | x[i + 10] | x[i + 11])) { memset(x + i + 3 + 5, 0, 4); ch = 1; }
                if (!tag && !blen) break;
                i += 3 + blen;
            }
        }
        if (ch) {
            if (x[0] == 0x70) {                                  // the section checksum (byte 5 + len) and the block's
                const int len = x[2]; if (5 + len < 127) { unsigned s = 0; for (int j = 1; j < 5 + len; j++) s += x[j]; x[5 + len] = (uint8_t)(0x100 - (s & 0xff)); }
            }
            unsigned s = 0; for (int j = 0; j < 127; j++) s += x[j];
            x[127] = (uint8_t)(0x100 - (s & 0xff));
            changed++;
        }
    }
    return changed;
}
