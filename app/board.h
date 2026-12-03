// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* What differs from box to box for the reference application: where the front keys are read, where files live.
 * One C file per board in app/boards/ defines `aa_board`. */
#ifndef AA_BOARD_H
#define AA_BOARD_H

enum { AA_KEY_UP, AA_KEY_DOWN, AA_KEY_LEFT, AA_KEY_RIGHT, AA_KEY_OK, AA_KEY_ESC, AA_KEY_REC, AA_KEY_COUNT };

/* The display controller's frame length, for holding the display's refresh in step with the camera (AA_VSYNC_LOCK).
 * SoC specific; NULL in the board file = not available. All return 0 on success. */
typedef struct {
    int  (*open)(int crtc_index);                /* map the register(s); -1 (and a reason on stderr) if not possible */
    int  (*take_mode)(int vtotal, int vsync_lines);  /* the register holds this mode's frame (or one we left nudged):
                                                    remember the mode's own value; -1 = not this mode, do not touch */
    void (*set_total)(int total);                /* lines in the frame being scanned out and the next ones */
    void (*restore)(void);                       /* the mode's own value back, as the driver had it */
} aa_frame_length_t;

/* The display's identity, for noticing a screen the kernel has not seen yet (a re-plug it missed: it then keeps the
 * old screen's EDID and modes). Board / OS specific; NULL members = not available. conn is the connector's sysfs
 * name, e.g. "card0-HDMI-A-1". */
typedef struct {
    int (*sink_id)(const char *conn, unsigned char id[10]);   /* EDID bytes 8..17 (maker, product, serial, week,
                                                                 year) read straight from the screen over DDC; 0 = read,
                                                                 -1 = no answer (no screen, standby, no access) */
    int (*redetect)(const char *conn);           /* make the kernel read the screen again even though it believes it
                                                    has it (sysfs status "off", then "detect"); 0 = done */
} aa_display_hooks_t;

typedef struct {
    const char *name;
    /* front keys on one ADC input (a resistor ladder): sysfs file with the raw count, count for full scale and the
     * full-scale voltage, the voltage of each key, the window around it, and the level at or below which no key
     * is down */
    const char *key_adc_path; int key_adc_max, key_adc_mv;
    int key_mv[AA_KEY_COUNT]; int key_window_mv, key_none_mv;
    const char *drm_card;            /* display device */
    const char *settings_path;       /* where the menu keeps its settings (must be writable, must not be NAND) */
    const char *dvr_path;            /* where recordings go (free space is shown in the menu) */
    const char *temp_path;           /* SoC temperature in millidegrees, or NULL */
    const char *back_to_hd;          /* command that leaves analog mode (run by "Back to HD"), or NULL */
    const char *restart;             /* the mode switch, run as "<restart> restart" to start the receiver again with the
                                        radio image a setting asks for (SIGNAL > Sample path), or NULL */
    const char *radio_image;         /* name shown on the menu's INFO rows */
    const aa_frame_length_t *frame_length;   /* display frame length control, or NULL */
    const aa_display_hooks_t *display;       /* display identity / re-detect, or NULL */
    int auto_max_w, auto_max_h;      /* the automatic display mode takes no size above this (0 = the application's own
                                        limit, 2560x1600); the menu and -W / -H still offer every mode */
    const char *audio_dev;           /* the HDMI output's PCM playback device (kernel PCM, e.g. /dev/snd/pcmC0D0p), fed
                                        silence (app/audio.c); NULL = none */
} aa_board_t;

extern const aa_board_t aa_board;
#endif
