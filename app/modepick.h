// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Choosing the display mode, the list the menu offers, and the one-line hint about the display settings. Pure
// functions over the connector's mode list (no DRM calls): tested on the PC (app/tests/modepick_test.c).
#ifndef MODEPICK_H
#define MODEPICK_H
#include <stddef.h>
#include <drm/drm_mode.h>

typedef struct { int w, h, mhz; } mp_sel_t;     // a wish: 0 = automatic, each of size and rate on its own

typedef struct {
    int cam_mhz;          // the camera's field rate in millihertz: 59940 (NTSC), 50000 (PAL), or as measured
    int lowlat;           // the lowest-delay display (wants the screen's rate equal to the camera's, not a multiple)
    int by_std;           // 1: the automatic rate is the one nearest the camera's; 0 (AA_MODE_BY_STD=0): the sink's
                          // preferred mode's, else the first listed of that size (the behaviour before the standard)
    int max_clock_khz;    // pixel clocks above this are not used (0: 594000, HDMI 2.0, the most this box's port does)
    int auto_max_w, auto_max_h;   // the automatic choice takes no size above this (0 = no limit; the menu and -W/-H may):
                                  // on the VRX Pro every commit at 3840x2160 lands a refresh late (measured 2026-11-28)
} mp_ctx_t;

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
int mp_list(const struct drm_mode_modeinfo *m, int n, const mp_ctx_t *c, mp_sel_t *out, int max);
// "59.94", "60", "119.88"
const char *mp_rate_str(char *b, size_t n, int mhz);
#endif
