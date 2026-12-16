// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Choosing the display mode, the list the menu offers, and the one-line hint about the display settings. Pure
// functions over the connector's mode list (no DRM calls): tested on the PC (app/tests/modepick_test.c).
#ifndef MODEPICK_H
#define MODEPICK_H
#include <stddef.h>
#include <drm/drm_mode.h>
#include "edid.h"

typedef struct { int w, h, mhz; } mp_sel_t;     // a wish: 0 = automatic, each of size and rate on its own

typedef struct {
    int cam_mhz;          // the camera's field rate in millihertz: 59940 (NTSC), 50000 (PAL), or as measured
    int lowlat;           // the lowest-delay display (wants the screen's rate equal to the camera's, not a multiple)
    int by_std;           // 1: the automatic rate is the one nearest the camera's; 0 (AA_MODE_BY_STD=0): the sink's
                          // preferred mode's, else the first listed of that size (the behaviour before the standard)
    int max_clock_khz;    // pixel clocks above this are not used (0: 594000, HDMI 2.0, the most this box's port does)
    int auto_max_w, auto_max_h;   // the automatic choice takes no size above this (0 = no limit; the menu and -W/-H may):
                                  // on the VRX Pro every commit at 3840x2160 lands a refresh late (measured 2026-11-28)
    // From the screen's EDID (app/edid.c; main.c mp_flags): per mode of the list, MP_* below. NULL = no EDID: every
    // mode as listed by the kernel, the automatic choice as before 0.1.0-beta7.
    const unsigned char *flags;
    int fast;             // with flags: the automatic rate and size by the latency model (mp_model_us) instead of the
                          // camera's rate first (TEAR-FREE; LOW DELAY where its racing cannot run: no Refresh Sync)
    int lowest;           // LOWEST DELAY: the camera's own rate first in any case (rows go straight to the screen)
} mp_ctx_t;

// per mode, from the EDID
enum {
    MP_EXACT = 1,         // the EDID lists it
    MP_TWIN = 2,          // the 1000/1001 twin of one it lists (the kernel adds them: 59.94 for 60)
    MP_AUTO = 4,          // the automatic choice may take it (listed, or a twin on a screen that takes twins)
    MP_SYNC = 8           // Refresh Sync will run in it (the screen follows a changing frame length, or it is asked for)
};
// The flags for each of the n modes from the screen's EDID (e NULL or not valid: all 0, meaning "no EDID": pass NULL
// as mp_ctx_t.flags then). sync: the Refresh Sync setting, 0 off, 1 on, 2 automatic. Returns the screen's kind
// (MP_SINK_*) for the menu's reason line. The rules (docs/LATENCY.md "HDMI screens"):
//   - a mode the EDID lists exactly: the automatic choice may take it;
//   - its 1000/1001 twin (59.94 for 60): only on a screen that follows a changing frame length (FreeSync / HDMI VRR) or
//     syncs to a range of rates that spans 50 to 60 Hz and lists both a 50 and a 60 Hz format at that size (a monitor,
//     TV or capture device); AR glasses list 60 (90, 120) Hz only and some show nothing at 59.94;
//   - Refresh Sync (automatic) on the same screens, and where the EDID gives the camera's rate as a timing of its own
//     (a detailed timing at 59.94 or 50 Hz); elsewhere the frame length stays fixed.
enum { MP_SINK_NONE, MP_SINK_VRR, MP_SINK_MULTI, MP_SINK_STRICT };
int mp_flags(const struct drm_mode_modeinfo *m, int n, const edid_info_t *e, int sync, unsigned char *flags);
// The latency model: capture of a picture row half way down to its HDMI output, in microseconds, whole fields (flip),
// for a display at disp_mhz and a camera at cam_mhz, with the display lock (sync) or without (the field waits for the
// next refresh: half a refresh on average). Measured parts (docs/LATENCY.md, box 2026-12-05 / 12-06): receiver 4.0 ms,
// lock margin 4.4 ms, commit lead 0.7 ms; the rest is the field's and the refresh's time.
double mp_model_us(int disp_mhz, int cam_mhz, int sync);
// a rate that shows the camera's fields unevenly (not its rate or a whole multiple): judder
int mp_judder(int disp_mhz, int cam_mhz);
#define MP_JUDDER_US 6000.0   // the automatic choice takes judder only for more than this much less delay

int mp_mhz(const struct drm_mode_modeinfo *m);                         // refresh in millihertz
// usable here: progressive, not doubled, within the pixel clock and the display controller's 4096 x 2304, >= 47 Hz
int mp_usable(const struct drm_mode_modeinfo *m, const mp_ctx_t *c);
int mp_preferred(const struct drm_mode_modeinfo *m, int n);            // index of the sink's preferred mode, -1
// the camera rate class: within 0.2 % (59.94 and 60 for NTSC, 50 for PAL); k: the multiple (1, 2 = 119.88 / 120 ...)
int mp_in_class(int mhz, int cam_mhz, int k);
// The mode to use: an index into m, -1 when a wish cannot be met (a size or rate the sink does not offer). With all
// of the wish automatic: the sink's preferred (native) size if it has a mode in the camera's rate class there, else
// 1920x1080, else 1280x720, else any size that has one (largest first), else (PAL) the same with the NTSC class,
// else (not lowest delay) a multiple of the camera's rate, else the preferred mode. The rate at a size: the one nearest
// the camera's (59.94 before 60.00 for NTSC; an exact match wins), the preferred mode on a tie. A rate asked for
// matches within 20 mHz (59.94 takes a 59.951 mode, 60 does not); with the size automatic, the first size in the
// automatic order that has it.
int mp_pick(const struct drm_mode_modeinfo *m, int n, const mp_sel_t *sel, const mp_ctx_t *c);
// The menu's list: every usable mode at 1280x720, 1920x1080, 2560x1440, 3840x2160 or the preferred size, one per
// size and rate (rates within 20 mHz are one: the one nearest a camera rate kept), largest first, rates ascending.
// With EDID flags only the modes the EDID lists (or their twins).
int mp_list(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, mp_sel_t *out, int max);
// The automatic choice's candidates, best first (the HDMI test steps through them): one per size and rate, at most max.
// With EDID flags: the listed modes and their twins (the twins a strict screen may not take: for the user to try).
int mp_rank(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, int *idx, int max);
// The Display by the screen (no Display picked in the menu; docs/LATENCY.md): 1 LOW DELAY, 0 whole fields (TEAR-FREE).
// LOW DELAY only where Refresh Sync will run at the camera's rate: the screen's EDID read (edid_valid), the output rate
// automatic (rate_auto: not a fixed rate such as 120 Hz), the mode in use flagged MP_SYNC by mp_flags (which folds in
// the Refresh Sync setting: none with it OFF) and in the camera's rate class. A Display picked in the menu (chosen) is
// never changed: 0, the menu's choice applies.
int mp_by_screen(int edid_valid, int rate_auto, int chosen, unsigned char mode_flags, int disp_mhz, int cam_mhz);
// "59.94", "60", "119.88"
const char *mp_rate_str(char *b, size_t n, int mhz);
#endif
