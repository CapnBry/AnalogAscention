// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// drmout: minimal KMS output (raw ioctls, no libdrm). A black XRGB8888 primary buffer of the screen's size, an NV12
// plane for the picture scaled by the display hardware, an ARGB8888 plane above it for the menu.
#include "drmout.h"
#include "edid.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>

static int xioctl(int fd, unsigned long req, void *arg) {
    int r;
    do r = ioctl(fd, req, arg); while (r == -1 && (errno == EINTR || errno == EAGAIN));
    return r;
}

int drmout_mode_mhz(const struct drm_mode_modeinfo *m) {
    return m->htotal && m->vtotal ? (int)(((uint64_t)m->clock * 1000000u + (uint64_t)m->htotal * m->vtotal / 2) / ((uint64_t)m->htotal * m->vtotal)) : 0;
}
int drmout_same_timing(const struct drm_mode_modeinfo *a, const struct drm_mode_modeinfo *b) {
    return a->clock == b->clock && a->hdisplay == b->hdisplay && a->vdisplay == b->vdisplay && a->htotal == b->htotal && a->vtotal == b->vtotal &&
           a->hsync_start == b->hsync_start && a->vsync_start == b->vsync_start && a->flags == b->flags;
}
static const char *conn_type_name(uint32_t t) {
    static const char *const n[] = {"Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO", "LVDS", "Component", "DIN", "DP", "HDMI-A", "HDMI-B", "TV", "eDP", "Virtual", "DSI", "DPI", "Writeback"};
    return t < sizeof n / sizeof n[0] ? n[t] : "Unknown";
}

// ---- the connector, probed --------------------------------------------------------------------------------------
// GETCONNECTOR with count_modes 0 makes the kernel probe (detect, and read the EDID over DDC when connected): only for
// the DRM master on kernels since 5.x (others get what the kernel has). With a mode array of one entry it only reports.
// The screen's EDID comes with the connector's "EDID" property (a blob).
static int read_edid(drmout_t *o, const uint32_t *pids, const uint64_t *pvals, uint32_t np, unsigned char id[10], char name[16], unsigned char *raw, int *nraw) {
    for (uint32_t i = 0; i < np; i++) {
        struct drm_mode_get_property pr = {.prop_id = pids[i]};
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPROPERTY, &pr) || strcmp(pr.name, "EDID") || !pvals[i]) continue;
        struct drm_mode_get_blob gb = {.blob_id = (uint32_t)pvals[i]};           // (the kernel copies only at the exact length: ask it first)
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb) || gb.length < 128 || gb.length > 4096) return 0;
        unsigned char *b = calloc(1, gb.length);
        if (!b) return 0;
        gb.data = (uintptr_t)b;
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPROPBLOB, &gb)) { free(b); return 0; }
        memcpy(id, b + 8, 10);
        *nraw = gb.length < DRMOUT_EDID_MAX ? (int)gb.length : DRMOUT_EDID_MAX; memcpy(raw, b, (size_t)*nraw);
        name[0] = 0;
        for (int d = 54; d <= 108; d += 18)                      // the monitor name descriptor (0xFC)
            if (!b[d] && !b[d + 1] && !b[d + 2] && b[d + 3] == 0xfc) {
                int k = 0; for (; k < 13 && b[d + 5 + k] != 0x0a && b[d + 5 + k]; k++) name[k] = (char)b[d + 5 + k];
                while (k > 0 && name[k - 1] == ' ') k--;
                name[k] = 0;
            }
        free(b);
        return 1;
    }
    return 0;
}
// Bench: AA_EDID_FILE=PATH puts that EDID in place of the screen's (what the mode choice and the menu see), and adds the
// progressive modes it lists that the kernel's list lacks, each made from a kernel mode of the same size: the same
// totals where the EDID gives them (a detailed timing), else the one whose rate divides the wanted rate (1080p120 from
// 1080p60 at twice the clock, 1080p100 from 1080p50), with the 1000/1001 twin of a multiple of 6 Hz when the EDID has
// a CTA block (as the kernel adds). For trying a strict screen's EDID on the bench screen: the VRX Pro's vendor kernel
// accepts the debugfs edid_override but its HDMI driver does not use it (2026-12-08). Not for flying.
static int sim_edid(unsigned char *raw, int *nraw, unsigned char id[10], char name[16], struct drm_mode_modeinfo *modes, int n, int max) {
    const char *path = getenv("AA_EDID_FILE");
    FILE *f = path && *path ? fopen(path, "rb") : NULL;
    if (!f) return n;
    unsigned char b[DRMOUT_EDID_MAX]; const int nb = (int)fread(b, 1, sizeof b, f); fclose(f);
    edid_info_t e;
    if (nb < 128 || edid_parse(b, (size_t)nb, &e) < 0 || !e.valid) { fprintf(stderr, "drm: AA_EDID_FILE %s: not an EDID\n", path); return n; }
    memcpy(raw, b, (size_t)nb); *nraw = nb; memcpy(id, b + 8, 10);
    snprintf(name, 16, "%s", e.name);
    const int n0 = n;
    for (int k = 0; k < e.nmodes && n < max; k++) {
        const edid_mode_t *em = &e.mode[k];
        if (em->interlaced || em->y420only || em->mhz <= 0 || em->src == ED_SRC_EST || em->src == ED_SRC_STD) continue;   // (the kernel has those as DMT modes)
        for (int tw = 0; tw < 2 && n < max; tw++) {
            if (tw && !(e.cta && (em->src == ED_SRC_VIC || em->src == ED_SRC_HDMI_VIC) && em->mhz % 6000 == 0)) break;   // (twins: of CTA VICs, as the kernel)
            const long want = tw ? (long)em->mhz * 1000 / 1001 : em->mhz;
            int have = 0, src = -1; double best = 1e9;
            for (int i = 0; i < n; i++) {
                const struct drm_mode_modeinfo *m = &modes[i];
                if (m->hdisplay != em->w || m->vdisplay != em->h || (m->flags & DRM_MODE_FLAG_INTERLACE)) continue;
                const long r = drmout_mode_mhz(m);
                if (labs(r - want) * 2000 <= want) { have = 1; break; }       // (within 0.05 %)
                if (i >= n0 || r <= 0) continue;
                const double q = (double)want / r, kq = q > 0.5 ? round(q) : 0;
                const double score = em->htotal && em->htotal == m->htotal && em->vtotal == m->vtotal ? 0 : fabs(q - kq) < 1e-3 * q ? kq : 100 + fabs(q - 1);
                if (score < best) { best = score; src = i; }
            }
            if (have || src < 0) continue;
            struct drm_mode_modeinfo m = modes[src];
            const long r = drmout_mode_mhz(&m);
            m.clock = (uint32_t)llround((double)m.clock * want / r); m.vrefresh = (uint32_t)lround(want / 1000.0);
            m.type &= ~(uint32_t)DRM_MODE_TYPE_PREFERRED;
            snprintf(m.name, sizeof m.name, "%ux%u", m.hdisplay, m.vdisplay);
            modes[n++] = m;
            fprintf(stderr, "drm: AA_EDID_FILE: %ux%u at %.3f Hz added (%u kHz, %u x %u total)\n", m.hdisplay, m.vdisplay, drmout_mode_mhz(&m) / 1000.0, m.clock, m.htotal, m.vtotal);
        }
    }
    return n;
}
int drmout_probe(drmout_t *o, int force) {
    for (int attempt = 0; attempt < 3; attempt++) {
        struct drm_mode_modeinfo one;
        struct drm_mode_get_connector gc = {.connector_id = o->conn};
        if (!force) { gc.count_modes = 1; gc.modes_ptr = (uintptr_t)&one; }
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc)) return -1;
        const uint32_t nm = gc.count_modes, np = gc.count_props, ne = gc.count_encoders;
        struct drm_mode_modeinfo *modes = calloc((nm ? nm : 1) + 64, sizeof *modes);   // (+64: AA_EDID_FILE's)
        uint32_t *pids = calloc(np ? np : 1, 4), *eids = calloc(ne ? ne : 1, 4); uint64_t *pvals = calloc(np ? np : 1, 8);
        if (!modes || !pids || !eids || !pvals) { free(modes); free(pids); free(eids); free(pvals); return -1; }
        struct drm_mode_get_connector g2 = {.connector_id = o->conn, .modes_ptr = (uintptr_t)modes, .count_modes = nm ? nm : 1,
                                            .props_ptr = (uintptr_t)pids, .prop_values_ptr = (uintptr_t)pvals, .count_props = np,
                                            .encoders_ptr = (uintptr_t)eids, .count_encoders = ne};
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETCONNECTOR, &g2)) { free(modes); free(pids); free(eids); free(pvals); return -1; }
        if (g2.count_modes > (nm ? nm : 1) || g2.count_props > np || g2.count_encoders > ne) { free(modes); free(pids); free(eids); free(pvals); force = 0; continue; }   // (changed meanwhile)
        const int connected = g2.connection == 1; int n = connected ? (int)(nm < DRMOUT_MAXMODES ? nm : DRMOUT_MAXMODES) : 0;
        unsigned char id[10] = {0}; char name[16] = ""; static unsigned char raw[DRMOUT_EDID_MAX]; int nraw = 0;
        int have = connected && read_edid(o, pids, pvals, g2.count_props, id, name, raw, &nraw);
        if (connected && getenv("AA_EDID_FILE")) { const int n1 = sim_edid(raw, &nraw, id, name, modes, n, nm + 64 < DRMOUT_MAXMODES ? (int)nm + 64 : DRMOUT_MAXMODES); if (nraw) have = 1; n = n1; }
        int changed = connected != o->connected || n != o->nmodes || have != o->have_edid || (have && memcmp(id, o->edid_id, 10)) ||
                      (have ? nraw : 0) != o->edid_len || (have && memcmp(raw, o->edid, (size_t)nraw));   // (an override of the same screen's EDID too)
        o->edid_len = have ? nraw : 0; if (have) memcpy(o->edid, raw, (size_t)nraw);
        for (int i = 0; i < n && !changed; i++) if (!drmout_same_timing(&modes[i], &o->modes[i])) changed = 1;
        o->connected = connected; o->nmodes = n; memcpy(o->modes, modes, sizeof *modes * (size_t)n);
        o->have_edid = have; memcpy(o->edid_id, id, 10); snprintf(o->sink_name, sizeof o->sink_name, "%s", name);
        o->conn_type = g2.connector_type; o->conn_type_id = g2.connector_type_id;
        snprintf(o->conn_name, sizeof o->conn_name, "card%d-%s-%u", o->card_index, conn_type_name(g2.connector_type), g2.connector_type_id);
        if (!o->crtc) {                                            // the CRTC: the encoder's, else one it can drive
            struct drm_mode_card_res res = {0}; uint32_t crtcs[16];
            if (!xioctl(o->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) && res.count_crtcs <= 16) {
                res.crtc_id_ptr = (uintptr_t)crtcs; res.count_connectors = res.count_encoders = res.count_fbs = 0;
                if (!xioctl(o->fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) {
                    const uint32_t enc = g2.encoder_id ? g2.encoder_id : (ne ? eids[0] : 0);
                    struct drm_mode_get_encoder ge = {.encoder_id = enc}; uint32_t crtc = 0;
                    if (enc && !xioctl(o->fd, DRM_IOCTL_MODE_GETENCODER, &ge)) {
                        crtc = ge.crtc_id;
                        if (!crtc) for (uint32_t k = 0; k < res.count_crtcs; k++) if (ge.possible_crtcs & (1u << k)) { crtc = crtcs[k]; break; }
                    }
                    if (!crtc && res.count_crtcs) crtc = crtcs[0];
                    o->crtc = crtc;
                    for (uint32_t k = 0; k < res.count_crtcs; k++) if (crtcs[k] == crtc) o->crtc_index = (int)k;
                }
            }
        }
        free(modes); free(pids); free(eids); free(pvals);
        return (connected ? 1 : 0) | (changed ? 2 : 0);
    }
    return -1;
}
int drmout_open(drmout_t *o, const char *card) {
    memset(o, 0, sizeof *o);
    o->fd = open(card, O_RDWR | O_CLOEXEC);
    if (o->fd < 0) { perror("drm open"); return -1; }
    o->master = xioctl(o->fd, DRM_IOCTL_SET_MASTER, NULL) == 0;
    if (!o->master) fprintf(stderr, "drm: not the display's master (%s): the kernel will not read the screen again for us\n", strerror(errno));
    { const char *p = card + strlen(card); while (p > card && p[-1] >= '0' && p[-1] <= '9') p--; o->card_index = atoi(p); }
    struct drm_mode_card_res res = {0};
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("GETRESOURCES"); return -1; }
    uint32_t crtcs[16], conns[16], encs[16];
    if (res.count_crtcs > 16 || res.count_connectors > 16 || res.count_encoders > 16) return -1;
    res.crtc_id_ptr = (uintptr_t)crtcs; res.connector_id_ptr = (uintptr_t)conns; res.encoder_id_ptr = (uintptr_t)encs;
    res.count_fbs = 0; res.fb_id_ptr = 0;
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) { perror("GETRESOURCES2"); return -1; }
    uint32_t pick = 0, hdmi = 0;
    for (uint32_t c = 0; c < res.count_connectors && !pick; c++) {   // a forced probe of each until one is connected
        struct drm_mode_get_connector gc = {.connector_id = conns[c]};
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETCONNECTOR, &gc)) continue;
        if (!hdmi && (gc.connector_type == DRM_MODE_CONNECTOR_HDMIA || gc.connector_type == DRM_MODE_CONNECTOR_HDMIB)) hdmi = conns[c];
        if (gc.connection == 1 && gc.count_modes) pick = conns[c];
    }
    if (!pick) pick = hdmi ? hdmi : (res.count_connectors ? conns[0] : 0);
    if (!pick) { fprintf(stderr, "drm: no connector\n"); return -1; }
    o->conn = pick;
    if (drmout_probe(o, 0) < 0) { fprintf(stderr, "drm: connector %u: %s\n", pick, strerror(errno)); return -1; }
    if (o->crtc) {                                             // the mode the CRTC has now (fpvOS's program set it): put back on close
        struct drm_mode_crtc gcr = {.crtc_id = o->crtc};
        if (!xioctl(o->fd, DRM_IOCTL_MODE_GETCRTC, &gcr) && gcr.mode_valid) { o->orig_mode = gcr.mode; o->orig_valid = 1; }
    }
    fprintf(stderr, "drm: %s: %s%s%s, %d modes\n", o->conn_name, o->connected ? "connected" : "nothing connected", o->sink_name[0] ? ", " : "", o->sink_name, o->nmodes);
    return 0;
}

// ---- buffers ----------------------------------------------------------------------------------------------------
typedef struct { uint32_t fb, handle, pitch; size_t size; uint8_t *px; } dbuf_t;
static int dbuf_new(const drmout_t *o, int w, int h, uint32_t fmt, dbuf_t *b) {
    memset(b, 0, sizeof *b);
    struct drm_mode_create_dumb cd = {.width = (uint32_t)w, .height = (uint32_t)h, .bpp = 32};
    if (xioctl(o->fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) return -1;
    b->handle = cd.handle; b->pitch = cd.pitch; b->size = cd.size;
    struct drm_mode_fb_cmd2 fb = {.width = (uint32_t)w, .height = (uint32_t)h, .pixel_format = fmt};
    fb.handles[0] = cd.handle; fb.pitches[0] = cd.pitch;
    struct drm_mode_map_dumb md = {.handle = cd.handle};
    if (xioctl(o->fd, DRM_IOCTL_MODE_ADDFB2, &fb) || xioctl(o->fd, DRM_IOCTL_MODE_MAP_DUMB, &md)) goto fail;
    b->fb = fb.fb_id;
    b->px = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, o->fd, md.offset);
    if (b->px == MAP_FAILED) { b->px = NULL; goto fail; }
    memset(b->px, 0, cd.size);
    return 0;
fail:
    if (b->fb) xioctl(o->fd, DRM_IOCTL_MODE_RMFB, &b->fb);
    { struct drm_mode_destroy_dumb dd = {.handle = b->handle}; xioctl(o->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd); }
    memset(b, 0, sizeof *b);
    return -1;
}
static void dbuf_free(const drmout_t *o, dbuf_t *b) {
    if (b->px) munmap(b->px, b->size);
    if (b->fb) xioctl(o->fd, DRM_IOCTL_MODE_RMFB, &b->fb);
    if (b->handle) { struct drm_mode_destroy_dumb dd = {.handle = b->handle}; xioctl(o->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd); }
    memset(b, 0, sizeof *b);
}
#define XR24 0x34325258u
#define AR24 0x34325241u
#define NV12 0x3231564eu

// ---- the mode ---------------------------------------------------------------------------------------------------
static int setcrtc(drmout_t *o, uint32_t fb, const struct drm_mode_modeinfo *m) {
    struct drm_mode_crtc sc = {.crtc_id = o->crtc, .fb_id = fb, .set_connectors_ptr = (uintptr_t)&o->conn, .count_connectors = 1, .mode = *m, .mode_valid = 1};
    return xioctl(o->fd, DRM_IOCTL_MODE_SETCRTC, &sc);
}
// The primary plane only shows the black primary buffer (the picture and the menu are planes of their own), yet it is
// scanned out at the screen's size: 0.9 GB/s at 1440p60, 2 GB/s at 2160p60. Off after a modeset (o->primary_off):
// the CRTC's background is black too. The plane is the one that scans our primary buffer.
static void primary_plane_off(drmout_t *o) {
    struct drm_set_client_cap cap = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1};
    xioctl(o->fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
    if (!o->pplane) {
        struct drm_mode_get_plane_res pr = {0}; uint32_t planes[32];
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) || pr.count_planes > 32) return;
        pr.plane_id_ptr = (uintptr_t)planes;
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) return;
        for (uint32_t i = 0; i < pr.count_planes && !o->pplane; i++) {
            struct drm_mode_get_plane gp = {.plane_id = planes[i]};
            if (!xioctl(o->fd, DRM_IOCTL_MODE_GETPLANE, &gp) && gp.crtc_id == o->crtc && gp.fb_id == o->fb) o->pplane = planes[i];
        }
        if (!o->pplane) { fprintf(stderr, "drm: primary plane not found: left on\n"); o->primary_off = 0; return; }
    }
    struct drm_mode_set_plane sp = {.plane_id = o->pplane};
    if (xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp)) { fprintf(stderr, "drm: primary plane %u off: %s (left on)\n", o->pplane, strerror(errno)); o->primary_off = 0; }
}
int drmout_set_mode(drmout_t *o, const struct drm_mode_modeinfo *m) {
    if (!o->crtc) return -1;
    if (o->mode_set && drmout_same_timing(m, &o->mode)) return 0;
    const int resize = !o->fb || m->hdisplay != o->w || m->vdisplay != o->h;
    if (!resize) {
        if (setcrtc(o, o->fb, m)) { fprintf(stderr, "drm: mode %ux%u at %.3f Hz: %s\n", m->hdisplay, m->vdisplay, drmout_mode_mhz(m) / 1000.0, strerror(errno)); return -1; }
    } else if (o->fb && m->hdisplay <= o->fbw && m->vdisplay <= o->fbh) {
        // smaller than the primary buffer we have: that one is kept (black; the mode scans its top left). A new one
        // for each size cost the receiver ~45 dropped blocks per change on the box (allocating and freeing ~10 MB).
        if (o->plane) drmout_plane_off(o);                     // (the planes are placed for the old size: off for the change)
        if (o->oplane) { struct drm_mode_set_plane sp = {.plane_id = o->oplane}; xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp); o->ovis = 0; }
        if (setcrtc(o, o->fb, m)) {
            fprintf(stderr, "drm: mode %ux%u at %.3f Hz: %s\n", m->hdisplay, m->vdisplay, drmout_mode_mhz(m) / 1000.0, strerror(errno));
            if (o->mode_set && setcrtc(o, o->fb, &o->mode)) fprintf(stderr, "drm: and the mode before: %s\n", strerror(errno));
            return -1;
        }
        o->w = m->hdisplay; o->h = m->vdisplay;
    } else {
        dbuf_t nb;
        if (dbuf_new(o, m->hdisplay, m->vdisplay, XR24, &nb)) { fprintf(stderr, "drm: no %ux%u buffer: %s\n", m->hdisplay, m->vdisplay, strerror(errno)); return -1; }
        if (o->plane) drmout_plane_off(o);                     // (the planes are placed for the old size: off for the change)
        if (o->oplane) { struct drm_mode_set_plane sp = {.plane_id = o->oplane}; xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp); o->ovis = 0; }
        if (setcrtc(o, nb.fb, m)) {
            fprintf(stderr, "drm: mode %ux%u at %.3f Hz: %s\n", m->hdisplay, m->vdisplay, drmout_mode_mhz(m) / 1000.0, strerror(errno));
            dbuf_free(o, &nb);
            if (o->mode_set && setcrtc(o, o->fb, &o->mode)) fprintf(stderr, "drm: and the mode before: %s\n", strerror(errno));
            return -1;
        }
        dbuf_t old = {o->fb, o->handle, o->pitch, o->size, o->px};
        dbuf_free(o, &old);
        o->fb = nb.fb; o->handle = nb.handle; o->pitch = nb.pitch; o->size = nb.size; o->px = nb.px;
        o->w = m->hdisplay; o->h = m->vdisplay; o->fbw = o->w; o->fbh = o->h;
    }
    o->mode = *m; o->mode_set = 1;
    if (o->primary_off) primary_plane_off(o);
    fprintf(stderr, "drm: %ux%u at %.3f Hz (pixel clock %u kHz, %u x %u total) on %s\n", o->w, o->h, drmout_mode_mhz(m) / 1000.0, m->clock, m->htotal, m->vtotal, o->conn_name);
    return 0;
}
int drmout_vblank(const drmout_t *o, unsigned rel, uint32_t *seq, int64_t *t_ns) {
    const int ci = o->crtc_index;
    const unsigned hc = ci == 0 ? 0u : ci == 1 ? (unsigned)_DRM_VBLANK_SECONDARY : ((unsigned)ci << _DRM_VBLANK_HIGH_CRTC_SHIFT) & _DRM_VBLANK_HIGH_CRTC_MASK;
    union drm_wait_vblank vb; memset(&vb, 0, sizeof vb);
    vb.request.type = (enum drm_vblank_seq_type)(_DRM_VBLANK_RELATIVE | hc); vb.request.sequence = rel;
    if (ioctl(o->fd, DRM_IOCTL_WAIT_VBLANK, &vb)) return -1;
    *seq = vb.reply.sequence; *t_ns = (int64_t)vb.reply.tval_sec * 1000000000 + (int64_t)vb.reply.tval_usec * 1000;
    return 0;
}

void drmout_close(drmout_t *o) {
    if (o->orig_valid && o->fb && o->mode_set && !drmout_same_timing(&o->orig_mode, &o->mode)) {   // the mode we found, back
        int offered = 0;                                       // (only if the screen there now offers it)
        for (int i = 0; i < o->nmodes; i++) if (drmout_same_timing(&o->modes[i], &o->orig_mode)) offered = 1;
        dbuf_t t = {0}; uint32_t fb = o->fb;
        if (offered && (o->orig_mode.hdisplay > o->fbw || o->orig_mode.vdisplay > o->fbh)) { if (dbuf_new(o, o->orig_mode.hdisplay, o->orig_mode.vdisplay, XR24, &t) == 0) fb = t.fb; else offered = 0; }
        if (offered) {
            if (o->oplane) { struct drm_mode_set_plane sp = {.plane_id = o->oplane}; xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp); }
            if (o->plane) drmout_plane_off(o);
            fprintf(stderr, "drm: back to %ux%u at %.3f Hz: %s\n", o->orig_mode.hdisplay, o->orig_mode.vdisplay, drmout_mode_mhz(&o->orig_mode) / 1000.0,
                    setcrtc(o, fb, &o->orig_mode) ? strerror(errno) : "ok");
        }
        if (t.fb) dbuf_free(o, &t);
    }
    if (o->px) munmap(o->px, o->size);
    if (o->fb) xioctl(o->fd, DRM_IOCTL_MODE_RMFB, &o->fb);
    if (o->handle) { struct drm_mode_destroy_dumb dd = {.handle = o->handle}; xioctl(o->fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd); }
    if (o->fd > 0) close(o->fd);
}

// Set a DRM property by name on an object (plane, connector, CRTC). Returns 0 when set, -1 when the object has no
// such property or the driver refused.
static int set_prop(const drmout_t *o, uint32_t obj, uint32_t type, const char *name, uint64_t value) {
    uint32_t ids[96]; uint64_t vals[96];
    struct drm_mode_obj_get_properties g = {.obj_id = obj, .obj_type = type, .count_props = 96, .props_ptr = (uintptr_t)ids, .prop_values_ptr = (uintptr_t)vals};
    if (xioctl(o->fd, DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &g)) return -1;
    for (uint32_t i = 0; i < g.count_props && i < 96; i++) {
        struct drm_mode_get_property pr = {.prop_id = ids[i]};
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPROPERTY, &pr) || strcmp(pr.name, name)) continue;
        if (vals[i] == value) return 0;
        struct drm_mode_obj_set_property sp = {.value = value, .prop_id = ids[i], .obj_id = obj, .obj_type = type};
        const int r = xioctl(o->fd, DRM_IOCTL_MODE_OBJ_SETPROPERTY, &sp);
        fprintf(stderr, "drm: %s %llu -> %llu on object %u: %s\n", name, (unsigned long long)vals[i], (unsigned long long)value, obj, r ? strerror(errno) : "ok");
        return r ? -1 : 0;
    }
    return -1;
}
// Colour handling of the video plane and the HDMI output. The picture is written as BT.601 YCbCr, full range (what
// the decoder's U/V factors assume); the plane's default on this board is BT.709, which turned the oranges redder
// and stronger. AA_CSC=709 keeps that; AA_YRANGE=limited|full (default full); AA_QUANT=default|limit|full sets the
// HDMI connector's quantisation range (left alone when not given).
static void colour_setup(const drmout_t *o) {
    const char *c = getenv("AA_CSC"), *r = getenv("AA_YRANGE"), *q = getenv("AA_QUANT");
    set_prop(o, o->plane, DRM_MODE_OBJECT_PLANE, "COLOR_ENCODING", c && !strcmp(c, "709") ? 1 : 0);
    set_prop(o, o->plane, DRM_MODE_OBJECT_PLANE, "COLOR_RANGE", r && !strcmp(r, "limited") ? 0 : 1);
    if (q) set_prop(o, o->conn, DRM_MODE_OBJECT_CONNECTOR, "quant_range", !strcmp(q, "limit") ? 1 : !strcmp(q, "full") ? 2 : 0);
    // The picture settings are the decoder's (aa_set_picture); the connector's own controls go to neutral, since a
    // value set by version 0.1.0 (which used them) stays in the kernel across a restart. (Absent on other boards: fine.)
    static const char *const bcsh[4] = {"brightness", "contrast", "saturation", "hue"};
    for (int i = 0; i < 4; i++) set_prop(o, o->conn, DRM_MODE_OBJECT_CONNECTOR, bcsh[i], 50);
}
// Where the picture goes on the screen, from the mode in use (square pixels): analog video is 4:3, so it gets the
// largest 4:3 rectangle, centred (on a 1280 x 720 output: 960 x 720 with black bars left and right; 2560 x 1440: 1920
// x 1440). Filling a 16:9 screen made everything a third too wide. AA_ASPECT=full: fill the screen.
static int aspect_mode = -1;                 // -1: from AA_ASPECT (full) or 4:3
void drmout_aspect(drmout_t *o, int mode) { (void)o; aspect_mode = mode; }
static int stretched(void) { const char *a = getenv("AA_ASPECT"); return aspect_mode == 1 || (aspect_mode < 0 && a && !strcmp(a, "full")); }
// zoom: the rows of the source cut at the top (and as many at the bottom) so that the 4:3 picture fills the screen's
// width: (1 - (4/3) / (w/h)) / 2 of them (an eighth on 16:9, a twelfth on 16:10); 0 on a screen 4:3 or narrower
static uint32_t zoom_crop(const drmout_t *o, int sh) {
    if (aspect_mode != 2 || !o->w || 3 * o->w <= 4 * o->h) return 0;
    return (uint32_t)(((uint64_t)sh * (3 * o->w - 4 * o->h)) / (6 * (uint64_t)o->w));
}
// AA_SCAN_MATCH=1 (off by default; a trade-off, docs/LATENCY.md "Further reductions"): in the 4:3 placement, the
// picture's height on screen is chosen so that the display scans it in the time the camera sends it (240 rows of
// 63.56 us = 15.25 ms NTSC, 286 of 64 us PAL: 686 lines of a 720p mode instead of 720), and its width keeps 4:3. Then
// in the lowest-delay mode with the display lock every row is written the same short time before it is scanned out;
// at full height the scan runs 5 % slower than the camera and the bottom row waits 0.75 ms longer than the top
// (0.37 ms on average over the rows). The price: a picture 5 % smaller (914 x 686, centred).
static int scan_match = -1;
static void dst_rect(drmout_t *o, int32_t *x, int32_t *y, uint32_t *w, uint32_t *h) {
    *x = 0; *y = 0; *w = o->w; *h = o->h;
    o->dst_h = (int)o->h; o->dst_zoom = zoom_crop(o, 576) != 0;
    if (stretched() || o->dst_zoom) { o->dst_y = 0; return; }
    if (scan_match < 0) scan_match = getenv("AA_SCAN_MATCH") && atoi(getenv("AA_SCAN_MATCH")) > 0;
    if (scan_match && o->mode.clock && o->mode.htotal) {
        const double line_us = o->mode.htotal * 1000.0 / o->mode.clock, vis_us = drmout_mode_mhz(&o->mode) > 55000 ? 240 * 63.5556 : 286 * 64.0;
        uint32_t dh = (uint32_t)(vis_us / line_us + 0.5) & ~1u; if (dh > o->h) dh = o->h;
        uint32_t dw = (dh * 4 / 3) & ~1u; if (dw > o->w) dw = o->w & ~1u;
        *w = dw; *h = dh; *x = (int32_t)((o->w - dw) / 2); *y = (int32_t)((o->h - dh) / 2); o->dst_y = *y; o->dst_h = (int)dh;
        return;
    }
    const uint32_t dw = (o->h * 4 / 3) & ~1u;
    if (dw <= o->w) { *w = dw; *x = (int32_t)((o->w - dw) / 2); }
    else { const uint32_t dh = (o->w * 3 / 4) & ~1u; *h = dh; *y = (int32_t)((o->h - dh) / 2); }
    o->dst_y = *y; o->dst_h = (int)*h;
}
int drmout_conn_prop(drmout_t *o, const char *name, uint64_t value) { return set_prop(o, o->conn, DRM_MODE_OBJECT_CONNECTOR, name, value); }

// ---- the video plane --------------------------------------------------------------------------------------------
static int plane_show(drmout_t *o, int b, int sw, int sh) {
    if (b < 0 || b >= o->nbuf || !o->plane) return -1;
    int32_t dx_, dy_; uint32_t dw_, dh_; dst_rect(o, &dx_, &dy_, &dw_, &dh_);
    const uint32_t c = zoom_crop(o, sh);
    struct drm_mode_set_plane sp = {.plane_id = o->plane, .crtc_id = o->crtc, .fb_id = o->pfbn[b],
        .crtc_x = dx_, .crtc_y = dy_, .crtc_w = dw_, .crtc_h = dh_,
        .src_x = 0, .src_y = c << 16, .src_w = (uint32_t)sw << 16, .src_h = ((uint32_t)sh - 2 * c) << 16};
    return xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp);
}
// show buffer b on the plane; legacy SETPLANE latches at the next vblank on VOP2
int drmout_plane_show(drmout_t *o, int b, int sh) { return plane_show(o, b, o->pw, sh); }
int drmout_plane_show_src(drmout_t *o, int b, int sw, int sh) { return plane_show(o, b, sw, sh); }
int drmout_plane_off(drmout_t *o) { struct drm_mode_set_plane sp = {.plane_id = o->plane}; return o->plane ? xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp) : -1; }

static int our_crtc_index(const drmout_t *o) {
    struct drm_mode_card_res res = {0}; uint32_t crtcs[16]; int ci = 0;
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETRESOURCES, &res) || res.count_crtcs > 16) return 0;
    res.crtc_id_ptr = (uintptr_t)crtcs; res.count_connectors = res.count_encoders = res.count_fbs = 0;
    if (!xioctl(o->fd, DRM_IOCTL_MODE_GETRESOURCES, &res)) for (uint32_t k = 0; k < res.count_crtcs; k++) if (crtcs[k] == o->crtc) ci = (int)k;
    return ci;
}
// Hardware-scaled small plane, shown full-screen by the display controller. Prefers NV12 (the grey
// picture is the luma plane: 1 byte/pixel, chroma fixed at 128), else ARGB8888.
// Sets o->pfmt (0 = NV12, 1 = ARGB8888), o->ppx (luma or ARGB rows), o->ppitch.
int drmout_plane(drmout_t *o, int sw, int sh) {
    struct drm_set_client_cap cap = {.capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1};
    xioctl(o->fd, DRM_IOCTL_SET_CLIENT_CAP, &cap);
    struct drm_mode_get_plane_res pr = {0};
    uint32_t planes[32];
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) || pr.count_planes > 32) return -1;
    pr.plane_id_ptr = (uintptr_t)planes;
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) return -1;
    const int ci = our_crtc_index(o);
    for (int want = 0; want < 2; want++)
    for (uint32_t i = 0; i < pr.count_planes; i++) {
        uint32_t fmts[64];
        struct drm_mode_get_plane gp = {.plane_id = planes[i], .format_type_ptr = (uintptr_t)fmts, .count_format_types = 64};
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANE, &gp) || gp.count_format_types > 64) continue;
        if (!(gp.possible_crtcs & (1u << ci)) || gp.crtc_id) continue;     // free plane on our crtc
        uint32_t fmt = want == 0 ? NV12 : AR24; int has = 0;
        for (uint32_t f = 0; f < gp.count_format_types; f++) if (fmts[f] == fmt) has = 1;
        if (!has) continue;
        struct drm_mode_create_dumb cd = {.width = sw, .height = want == 0 ? sh * 3 / 2 : sh, .bpp = want == 0 ? 8 : 32};
        if (xioctl(o->fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd)) continue;
        struct drm_mode_fb_cmd2 fb = {.width = sw, .height = sh, .pixel_format = fmt};
        fb.handles[0] = cd.handle; fb.pitches[0] = cd.pitch; fb.offsets[0] = 0;
        if (want == 0) { fb.handles[1] = cd.handle; fb.pitches[1] = cd.pitch; fb.offsets[1] = cd.pitch * sh; }
        if (xioctl(o->fd, DRM_IOCTL_MODE_ADDFB2, &fb)) { fprintf(stderr, "drm: ADDFB2 %s: %s\n", want ? "AR24" : "NV12", strerror(errno)); continue; }
        struct drm_mode_map_dumb md = {.handle = cd.handle};
        if (xioctl(o->fd, DRM_IOCTL_MODE_MAP_DUMB, &md)) continue;
        uint8_t *px = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, o->fd, md.offset);
        if (px == MAP_FAILED) continue;
        if (want == 0) { memset(px, 0, (size_t)cd.pitch * sh); memset(px + (size_t)cd.pitch * sh, 128, (size_t)cd.pitch * sh / 2); }
        else memset(px, 0, cd.size);
        int32_t dx_, dy_; uint32_t dw_, dh_; dst_rect(o, &dx_, &dy_, &dw_, &dh_);
        struct drm_mode_set_plane sp = {.plane_id = planes[i], .crtc_id = o->crtc, .fb_id = fb.fb_id,
            .crtc_x = dx_, .crtc_y = dy_, .crtc_w = dw_, .crtc_h = dh_,
            .src_x = 0, .src_y = 0, .src_w = (uint32_t)sw << 16, .src_h = (uint32_t)sh << 16};
        if (xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp) == 0) {
            o->plane = planes[i]; o->pfb = fb.fb_id; o->pw = sw; o->ph = sh; o->ppitch = cd.pitch; o->ppx = px; o->pfmt = want;
            o->pfbn[0] = fb.fb_id; o->ppxn[0] = px; o->nbuf = 1;
            if (want == 0) colour_setup(o);
            // more buffers of the same format for tear-free flipping (one on screen, one committed, one being filled)
            for (int k = 1; k < DRMOUT_NBUF; k++) {
                struct drm_mode_create_dumb cd2 = cd; cd2.handle = 0; cd2.pitch = 0; cd2.size = 0;
                struct drm_mode_fb_cmd2 fb2 = fb; fb2.fb_id = 0;
                if (xioctl(o->fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd2)) break;
                fb2.handles[0] = cd2.handle; fb2.pitches[0] = cd2.pitch;
                if (want == 0) { fb2.handles[1] = cd2.handle; fb2.pitches[1] = cd2.pitch; fb2.offsets[1] = cd2.pitch * sh; }
                struct drm_mode_map_dumb md2 = {.handle = cd2.handle};
                if (xioctl(o->fd, DRM_IOCTL_MODE_ADDFB2, &fb2) || xioctl(o->fd, DRM_IOCTL_MODE_MAP_DUMB, &md2)) break;
                uint8_t *px2 = mmap(NULL, cd2.size, PROT_READ | PROT_WRITE, MAP_SHARED, o->fd, md2.offset);
                if (px2 == MAP_FAILED) break;
                memcpy(px2, px, cd.size);
                o->pfbn[k] = fb2.fb_id; o->ppxn[k] = px2; o->nbuf = k + 1;
            }
            if (o->nbuf > 1) { o->pfb2 = o->pfbn[1]; o->ppx2 = o->ppxn[1]; }
            fprintf(stderr, "drm: plane %u (%s, %d buffers) scales %dx%d -> %ux%u at (%d, %d)\n", planes[i], want ? "ARGB8888" : "NV12", o->nbuf, sw, sh, dw_, dh_, dx_, dy_);
            return 0;
        }
        fprintf(stderr, "drm: plane %u SETPLANE (%s): %s\n", planes[i], want ? "AR24" : "NV12", strerror(errno));
    }
    fprintf(stderr, "drm: no plane accepted a scaled %dx%d buffer\n", sw, sh);
    return -1;
}

// ---- the menu plane ---------------------------------------------------------------------------------------------
// On this board (VOP2): Esmart0 = primary (zpos 0), Esmart1 = our video, Smart0 / Cluster0 are free and take
// ARGB8888. The video plane goes to zpos 1 and the menu to zpos 2 (fpvOS's own program does the same).
static void menu_size(const drmout_t *o, int cap_w, int cap_h, int *w, int *h) {
    *w = (int)o->w; *h = (int)o->h;
    if (cap_w <= 0 || cap_h <= 0 || (*w <= cap_w && *h <= cap_h)) return;
    const double s = (double)cap_w / o->w < (double)cap_h / o->h ? (double)cap_w / o->w : (double)cap_h / o->h;
    *w = (int)(o->w * s) & ~1; *h = (int)(o->h * s) & ~1;
}
static void osd_free(drmout_t *o) {
    for (int b = 0; b < 2; b++) { dbuf_t d = {o->ofb[b], o->ohandle[b], o->opitch, o->osize, o->opx[b]}; dbuf_free(o, &d); o->ofb[b] = o->ohandle[b] = 0; o->opx[b] = NULL; }
    o->ow = o->oh = o->obw = o->obh = 0;
}
// menu buffers of w x h: the ones there if they are as large (cleared; the plane shows their top left w x h), else new
static int osd_alloc(drmout_t *o, int w, int h) {
    if (o->opx[0] && w <= o->obw && h <= o->obh) {
        for (int b = 0; b < 2; b++) memset(o->opx[b], 0, o->osize);
        o->ow = w; o->oh = h;
        return 0;
    }
    osd_free(o);
    for (int b = 0; b < 2; b++) {
        dbuf_t d;
        if (dbuf_new(o, w, h, AR24, &d)) { osd_free(o); return -1; }
        o->ofb[b] = d.fb; o->ohandle[b] = d.handle; o->opitch = d.pitch; o->osize = d.size; o->opx[b] = d.px;
    }
    o->ow = w; o->oh = h; o->obw = w; o->obh = h;
    return 0;
}
static int osd_set(drmout_t *o, uint32_t plane, int b) {
    struct drm_mode_set_plane sp = {.plane_id = plane, .crtc_id = o->crtc, .fb_id = o->ofb[b & 1],
        .crtc_x = 0, .crtc_y = 0, .crtc_w = o->w, .crtc_h = o->h, .src_x = 0, .src_y = 0, .src_w = (uint32_t)o->ow << 16, .src_h = (uint32_t)o->oh << 16};
    const int r = xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp);
    if (!r) o->ovis = 1;
    return r;
}
// buffers of the size for the screen on the plane, shown; a plane that does not scale gets the screen's size
static int osd_fit(drmout_t *o, uint32_t plane, int cap_w, int cap_h) {
    int w, h; menu_size(o, cap_w, cap_h, &w, &h);
    for (int pass = 0; pass < 2; pass++) {
        if ((w != o->ow || h != o->oh) && osd_alloc(o, w, h)) return -1;
        if (osd_set(o, plane, 0) == 0) return 0;
        if (w == (int)o->w && h == (int)o->h) { fprintf(stderr, "drm: menu plane %u: %s\n", plane, strerror(errno)); return -1; }
        fprintf(stderr, "drm: menu plane %u does not take %dx%d scaled to %ux%u (%s): at the screen's size\n", plane, w, h, o->w, o->h, strerror(errno));
        w = (int)o->w; h = (int)o->h;
    }
    return -1;
}
int drmout_osd(drmout_t *o, int cap_w, int cap_h) {
    if (!o->plane) return -1;
    struct drm_mode_get_plane_res pr = {0}; uint32_t planes[32];
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr) || pr.count_planes > 32) return -1;
    pr.plane_id_ptr = (uintptr_t)planes;
    if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pr)) return -1;
    const int ci = our_crtc_index(o);
    for (uint32_t i = 0; i < pr.count_planes; i++) {
        uint32_t fmts[64];
        struct drm_mode_get_plane gp = {.plane_id = planes[i], .format_type_ptr = (uintptr_t)fmts, .count_format_types = 64};
        if (xioctl(o->fd, DRM_IOCTL_MODE_GETPLANE, &gp) || gp.count_format_types > 64) continue;
        if (!(gp.possible_crtcs & (1u << ci)) || gp.crtc_id || planes[i] == o->plane) continue;
        int has = 0; for (uint32_t f = 0; f < gp.count_format_types; f++) if (fmts[f] == AR24) has = 1;
        if (!has) continue;
        if (osd_fit(o, planes[i], cap_w, cap_h)) { osd_free(o); continue; }
        o->oplane = planes[i];
        set_prop(o, o->plane, DRM_MODE_OBJECT_PLANE, "zpos", 1);
        set_prop(o, o->oplane, DRM_MODE_OBJECT_PLANE, "zpos", 2);
        set_prop(o, o->oplane, DRM_MODE_OBJECT_PLANE, "pixel blend mode", 0);          // premultiplied
        fprintf(stderr, "drm: menu plane %u (ARGB8888 %dx%d%s) above the video\n", planes[i], o->ow, o->oh, o->ow != (int)o->w ? ", scaled to the screen" : "");
        return 0;
    }
    return -1;
}
int drmout_osd_resize(drmout_t *o, int cap_w, int cap_h) {
    if (!o->oplane) return -1;
    const int w0 = o->ow, h0 = o->oh;
    if (osd_fit(o, o->oplane, cap_w, cap_h)) { osd_free(o); o->oplane = 0; return -1; }
    if (o->ow != w0 || o->oh != h0) { fprintf(stderr, "drm: menu plane now %dx%d%s\n", o->ow, o->oh, o->ow != (int)o->w ? ", scaled to the screen" : ""); return 1; }
    return 0;
}
int drmout_osd_show(drmout_t *o, int b) { return o->oplane ? osd_set(o, o->oplane, b) : -1; }
int drmout_osd_hide(drmout_t *o) {
    if (!o->oplane) return -1;
    struct drm_mode_set_plane sp = {.plane_id = o->oplane};
    const int r = xioctl(o->fd, DRM_IOCTL_MODE_SETPLANE, &sp);
    if (!r) o->ovis = 0;
    return r;
}
