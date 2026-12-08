// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
#ifndef DRMOUT_H
#define DRMOUT_H
#include <stdint.h>
#include <stddef.h>
#include <drm/drm_mode.h>
#define DRMOUT_NBUF 3                 /* picture buffers: on screen, committed for the next vblank, being filled */
#define DRMOUT_MAXMODES 64
#define DRMOUT_EDID_MAX 2048
typedef struct {
    int fd; uint32_t conn, crtc, fb, handle, pitch, w, h; size_t size;   // primary: XRGB8888 w x h (black), re-made on a size change
    struct drm_mode_modeinfo mode; int mode_set;           // the mode in use (mode_set: one has been set)
    uint8_t *px;                  // XRGB8888, pitch bytes per row
    uint32_t plane, pfb, ppitch; int pw, ph, pfmt; uint8_t *ppx;
    // menu / OSD plane: ARGB8888, premultiplied alpha, two buffers of ow x oh (the screen's size, or smaller and scaled
    // up by the plane: drmout_osd's cap), shown over the whole screen
    uint32_t oplane, ofb[2], opitch, ohandle[2]; int ow, oh; uint8_t *opx[2]; size_t osize;
    int ovis;                                              // the menu plane is on screen (drmout_osd_show) or off (drmout_osd_hide)
    uint32_t pfb2; uint8_t *ppx2;                          // second buffer for flipping   // optional scaled plane
    uint32_t pfbn[DRMOUT_NBUF]; uint8_t *ppxn[DRMOUT_NBUF]; int nbuf;   // all picture buffers (pfbn[0] = pfb, [1] = pfb2)
    int crtc_index;                                        // for vblank waits and the board's frame-length control
    struct drm_mode_modeinfo orig_mode; int orig_valid;    // the mode the CRTC had before we came (put back on close)
    struct drm_mode_modeinfo modes[DRMOUT_MAXMODES]; int nmodes;   // what the sink offers (as the kernel validated them)
    int dst_y;                                             // the video plane's top line on screen (as last shown)
    int dst_h, dst_zoom;                                   // ... its height on screen; rows of the source are cut (ZOOM)
    // the connector and the screen on it
    int connected, master, card_index; uint32_t conn_type, conn_type_id;
    char conn_name[32];                                    // sysfs name, e.g. "card0-HDMI-A-1"
    unsigned char edid_id[10]; int have_edid; char sink_name[16];   // EDID bytes 8..17 and the monitor name
    unsigned char edid[DRMOUT_EDID_MAX]; int edid_len;     // the EDID itself (the connector's EDID property), 0 = none
    int primary_off; uint32_t pplane;                      // take the (black) primary plane off after each modeset; its id
    uint32_t fbw, fbh; int obw, obh;                       // the primary and menu buffers' allocated sizes (kept for smaller modes)
} drmout_t;
// Open the card and find the connector (the first connected one, else the first HDMI one), with a forced probe (the
// kernel reads the screen again: GETCONNECTOR with no mode array, as DRM master). No mode is set. 0 = done (also with
// no screen connected: o->connected 0), -1 = no card.
int drmout_open(drmout_t *o, const char *card);
// Probe the connector again: force = 1 re-reads the screen (EDID over DDC; takes tens of ms and holds the kernel's
// connector lock: the picture's commits wait meanwhile), 0 = what the kernel has. Bit 0: connected, bit 1: the
// screen's identity or its mode list changed since the last probe; -1 = failed.
int drmout_probe(drmout_t *o, int force);
// Set this mode (a modeset: the screen blanks for a moment). A new size makes a new primary buffer; the video and menu
// planes are taken off for it and must be put back (drmout_plane_show, drmout_osd_resize). On failure the mode before
// is set again. 0 = set, -1 = refused.
int drmout_set_mode(drmout_t *o, const struct drm_mode_modeinfo *m);
int drmout_same_timing(const struct drm_mode_modeinfo *a, const struct drm_mode_modeinfo *b);
// A mode's refresh in millihertz.
int drmout_mode_mhz(const struct drm_mode_modeinfo *m);
// DRM vblank of our CRTC: rel 0 = the last one now (no wait), 1 = wait for the next. Its count and time
// (CLOCK_MONOTONIC, ns). 0 = done.
int drmout_vblank(const drmout_t *o, unsigned rel, uint32_t *seq, int64_t *t_ns);
void drmout_close(drmout_t *o);
int drmout_plane(drmout_t *o, int sw, int sh);
int drmout_plane_off(drmout_t *o);                            // take the video plane off the screen (for a size change)
int drmout_plane_show(drmout_t *o, int b, int sh);            // b: 0 .. nbuf - 1; blocks until the vblank that shows it
// the same with the width of the source rectangle given too (a recording played back is 640 wide)
int drmout_plane_show_src(drmout_t *o, int b, int sw, int sh);
// Menu / OSD layer: a second plane above the video, ARGB8888 with premultiplied per-pixel alpha, two buffers
// (o->opx[0..1], o->opitch bytes per row, o->ow x o->oh), shown over the whole screen. The buffers are the screen's
// size, or at most cap_w x cap_h (the screen's shape kept) and scaled up by the plane where the plane can scale (the
// menu's drawing and copying then cost no more on a bigger screen); 0 = no cap. drmout_osd_show(b) puts buffer b on
// screen. Call after drmout_plane(). Returns 0 when the layer exists.
int drmout_osd(drmout_t *o, int cap_w, int cap_h);
// after a mode change: buffers of the size for the new screen (the same plane), shown. 1 = new buffers (their contents
// are blank), 0 = the same buffers, -1 = no menu layer any more.
int drmout_osd_resize(drmout_t *o, int cap_w, int cap_h);
int drmout_osd_show(drmout_t *o, int b);
// the menu plane off the screen (nothing on it to show: the display then does not scan its buffer, ~0.2 GB/s at
// 1280x720 60 Hz); drmout_osd_show puts it back. 0 = done.
int drmout_osd_hide(drmout_t *o);
// Picture placement: 0 = 4:3 centred, 1 = stretched over the whole screen, 2 = zoom (the 4:3 picture fills the
// screen's width, cropped top and bottom: a 16:9 screen loses an eighth at each). Computed from the mode in use; takes
// effect with the next drmout_plane_show().
void drmout_aspect(drmout_t *o, int mode);
// Set a property by name on the HDMI connector (brightness, contrast, saturation, hue: 0..100). 0 = done.
int drmout_conn_prop(drmout_t *o, const char *name, uint64_t value);
#endif
