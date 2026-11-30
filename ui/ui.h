// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* AnalogAscention on-screen UI (analog 5.8 GHz receiver mode for the Caddx Ascent VRX Pro).
 *
 * The library draws into a full-screen ARGB8888 premultiplied surface (uint32_t 0xAARRGGBB,
 * DRM_FORMAT_ARGB8888 on little endian), 0x00000000 where there is no UI. It keeps the
 * settings (defaults, ranges, names, file) and the key/state machine. Single-threaded:
 * call ui_key, ui_tick and ui_draw from one thread.
 *
 * Typical loop in the receiver:
 *     on key:        ui_key(ui, key, now_ms);
 *     every ~50 ms:  if (ui_tick(ui, &state, now_ms)) { ui_draw(ui, &backbuffer); flip(); }
 * ui_key never draws; the next ui_tick returns 1 when the key changed what is visible.
 */
#ifndef ANALOGASCENTION_UI_H
#define ANALOGASCENTION_UI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui ui_t;

typedef struct { uint32_t *px; int w, h, pitch_px; } ui_surface_t;        /* ARGB8888 premultiplied */

typedef enum { UI_KEY_UP, UI_KEY_DOWN, UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_OK, UI_KEY_ESC, UI_KEY_REC } ui_key_t;

/* Value used by settings that have an AUTO choice besides numbers (Fine tune, Gain). */
#define UI_AUTO (-99)

/* Frequency range the FREQUENCY editor allows, MHz. */
#define UI_FREQ_MIN_MHZ 4900
#define UI_FREQ_MAX_MHZ 6000

/* One id per menu row that holds a value. All values are int. Meanings:          default */
enum ui_setting_id {
    UI_SET_FREQ_MHZ,        /* last tuned frequency, MHz (saved; reported through ops->tune)  5740 */
    UI_SET_BAND,            /* derived from the frequency: band 0..10, -1 if off the table (not saved, never reported) */
    UI_SET_CHANNEL,         /* derived: channel 0..7, -1 if off the table (not saved, never reported) */
    UI_SET_FINE_TUNE,       /* UI_AUTO, or -3..+3 MHz                                       AUTO */
    UI_SET_SEARCH_BANDS,    /* 0 all 88 channels, 1 the 48 common ones (bands A B E F R L)   0 */
    UI_SET_STANDARD,        /* 0 auto, 1 NTSC, 2 PAL                                         0 */
    UI_SET_BRIGHTNESS,      /* -30..+30 output levels, steps of 5                            0 */
    UI_SET_CONTRAST,        /* 50..150 %, steps of 10                                        100 */
    UI_SET_SATURATION,      /* 0..200 %, steps of 10 (0 = black and white)                   100 */
    UI_SET_HUE,             /* -30..+30 degrees, steps of 5; NTSC only (the row hides on PAL) 0 */
    UI_SET_SHARPNESS,       /* 0 off, 1 low, 2 medium, 3 high                                2 */
    UI_SET_NOISE_REDUCTION, /* 0 off, 1 on                                                   1 */
    UI_SET_COLOUR,          /* 0 off (black and white), 1 on                                 1 */
    UI_SET_ASPECT,          /* 0 4:3 with side bars, 1 16:9 stretched, 2 zoom                0 */
    UI_SET_MIRROR,          /* 0 off, 1 on                                                   0 */
    UI_SET_FLIP,            /* 0 off, 1 on                                                   0 */
    UI_SET_NEGATIVE,        /* 0 off, 1 on                                                   0 */
    UI_SET_ANTENNA,         /* 0 auto, 1 A, 2 B                                              0 */
    UI_SET_GAIN,            /* UI_AUTO, or a fixed level 1..10                               AUTO */
    UI_SET_BANNER,          /* 0 off, 1 brief (4 s after a change), 2 always                 1 */
    UI_SET_READOUT,         /* signal readout: 0 bars, 1 dB, 2 bars + dB                     2 */
    UI_SET_NO_SIGNAL,       /* picture without signal: 0 static, 1 black, 2 last picture     0 */
    UI_SET_DISPLAY,         /* 0 tear-free, 1 lowest delay                                   0 */
    UI_SET_DVR_QUALITY,     /* 4, 6 or 8 (Mbit/s)                                            6 */
    UI_SET_DVR_ON_LOSS,     /* when signal is lost: 0 keep recording, 1 pause                0 */
    UI_SET_STARTUP,         /* 0 always HD, 1 remember the last mode                         0 */
    UI_SET_LOOK,            /* 0 fpvOS (the only look built)                                 0 */
    UI_SET_MENU_SIDE,       /* 0 left, 1 right                                               0 */
    UI_SET_DEBUG_LOG,       /* 0 off, 1 on                                                   0 */
    UI_SET_REC_MARK,        /* REC mark in live view while recording: 0 off, 1 on            1 */
    UI_SET_OUT_W,           /* display mode: width, 0 = auto (applied through ops->out_apply, never ops->setting)  0 */
    UI_SET_OUT_H,           /* display mode: height, 0 = auto                                0 */
    UI_SET_OUT_MILLIHZ,     /* display mode: refresh rate in mHz (59940 = 59.94 Hz), 0 = auto 0 */
    UI_SET_VSYNC_LOCK,      /* Refresh Sync: 0 off, 1 on (hold the screen's refresh in step with the camera)  0 */
    UI_SET_BLACK_LEVEL,     /* the camera's black (setup): -1 auto (NTSC 7.5 IRE, PAL 0), 0 = 0 IRE, 75 = 7.5 IRE  -1 */
    UI_SET_GAMMA,           /* -5..+5: the luma curve's exponent 2^(-g/10) (+ lighter mid-tones)  0 */
    UI_SET_HIGHLIGHTS,      /* above 100 IRE: 0 cut, 1 rolled off, 2 rolled off more         1 */
    UI_SET_PIC_SLOT,        /* the preset slot the Save / Load rows use: 1..3                1 */
    UI_SET_COUNT
};

enum ui_action_id {
    UI_ACT_SEARCH_START,
    UI_ACT_SEARCH_CANCEL,
    UI_ACT_RECORD_TOGGLE,
    UI_ACT_BACK_TO_HD,
    UI_ACT_RESET_PICTURE,    /* sent after the library has put the PICTURE settings back to their
                                defaults (each changed one is also reported through ops->setting) */
    UI_ACT_DIAG_CAPTURE      /* SYSTEM > Diagnostic capture: save a short raw capture and the receiver's state for a
                                bug report (the row shows only with ui_state_t.can_diag; progress in .diag) */
};

int  ui_get(const ui_t *ui, int id);
const char *ui_setting_key(int id);        /* key used in the settings file, NULL for derived ids */

/* One recording (DVR file), as reported by ops->rec_info. mtime: seconds since 1970; the UI shows
 * its date and time as is (through a gmtime-style conversion), so local time is the receiver's business. */
typedef struct { char name[64]; int seconds; int size_mb; long long mtime; } ui_rec_info_t;

/* One display mode the connected screen accepts (ops->out_modes lists every valid combination). */
typedef struct { int w, h, millihz; } ui_out_mode_t;    /* millihz: 59940 = 59.94 Hz */
#define UI_OUT_MAX_MODES 32                              /* ops->out_modes is asked for at most this many */

enum ui_player_cmd {          /* ops->player(user, cmd, arg) */
    UI_PLAYER_PAUSE,          /* arg 1 = pause, 0 = resume */
    UI_PLAYER_SEEK,           /* arg = seconds, relative (negative = back) */
    UI_PLAYER_STOP            /* arg unused */
};

typedef struct {                       /* what the UI asks the receiver to do (called from ui_key / ui_tick / ui_new) */
    void (*tune)(void *user, int khz);                 /* watch this frequency */
    void (*setting)(void *user, int id, int value);    /* a setting changed (called live while the user steps it) */
    void (*action)(void *user, int id);                /* enum ui_action_id */
    /* recordings; a NULL callback means the feature is absent and its rows / keys are hidden */
    int  (*rec_count)(void *user);                               /* number of recordings, newest first */
    int  (*rec_info)(void *user, int index, ui_rec_info_t *out); /* 0 = ok */
    int  (*rec_play)(void *user, int index);                     /* start playing it (the receiver shows it instead of the live picture);
                                                                    0 = started, non-zero = failed (the list says CANNOT PLAY THIS FILE) */
    void (*rec_delete)(void *user, int index);
    void (*player)(void *user, int cmd, int arg);                /* enum ui_player_cmd */
    /* display mode; both NULL (or either) = the Resolution and Refresh rate rows are hidden */
    int  (*out_modes)(void *user, ui_out_mode_t *list, int max); /* fill up to max modes the display offers, return the count;
                                                                    called on the first ui_tick and when st->out_modes_gen changes */
    int  (*out_apply)(void *user, int w, int h, int millihz);    /* set this mode; 0 in w,h = automatic resolution, 0 in millihz =
                                                                    automatic rate; return 0 when the mode was set. Called after every
                                                                    mode-list read with the stored mode (skip it if already in use),
                                                                    on OK in the menu, and to revert an unconfirmed mode */
} ui_ops_t;

typedef struct {                       /* live state from the receiver, passed to ui_tick (the library copies what it shows) */
    int khz;                           /* tuned frequency */
    int locked;                        /* 1 = picture locked */
    int cn_db;                         /* signal quality, dB (0..40) */
    int antenna;                       /* 0 = A, 1 = B */
    int pal;                           /* 0 NTSC, 1 PAL */
    int recording, rec_seconds;
    int searching, search_done, search_total, search_khz;     /* auto search progress */
    unsigned char search_level[96];    /* 0..100 per channel index (band*8 + channel), valid for index < search_done */
    int n_found; struct { int khz, cn_db, pal, has_picture; } found[8];   /* results, best first */
    int dvr_free_mb, temp_c; const char *radio_image, *version;
    int playing, play_paused, play_seconds, play_total_seconds;  /* playing: a recording is on screen */
    int rec_changed;                                             /* counts up whenever the list of recordings changed: re-read it */
    int can_force_antenna;             /* 1 = the radio can be held on antenna A or B: shows the Antenna row; 0 hides it */
    int out_modes_gen;                 /* counts up whenever the display's mode list changed (hot-plug): the UI re-reads it */
    int out_w, out_h, out_millihz;     /* display mode in use (0 = unknown); shown as the AUTO rows' hint and in Signal details */
    const char *display_hint;          /* one line shown under the Display row, NULL or "" = none */
    int can_vsync_lock;                /* 1 shows the Refresh Sync row */
    int can_diag;                      /* 1 shows SYSTEM > Diagnostic capture */
    int diag;                          /* its progress: 0 not asked, 1 capturing, 2 writing to the card, 3 saved, -1 failed */
    const char *diag_msg;              /* with 3: the file's name; with -1: why, a few words; NULL = none */
} ui_state_t;

/* Loads settings (missing/unreadable file = defaults), calls ops->setting once for every saved
 * setting except UI_SET_FREQ_MHZ, then ops->tune once with the saved frequency.
 * settings_path may be NULL (nothing is loaded or saved). */
ui_t *ui_new(const ui_ops_t *ops, void *user, const char *settings_path);
void  ui_key(ui_t *ui, ui_key_t key, unsigned now_ms);
int   ui_tick(ui_t *ui, const ui_state_t *st, unsigned now_ms);  /* 1 when the UI picture changed since the last ui_draw;
                                                                    also writes the settings file when due */
void  ui_draw(ui_t *ui, ui_surface_t *dst);                       /* full redraw into dst */
void  ui_free(ui_t *ui);                                          /* writes pending settings */

/* ------------------------------------------------------------------ themes
 * Everything that defines the look. Colours are straight (not premultiplied) 0xAARRGGBB.
 * Lengths are in design pixels (the layout is drawn for 1280x720 and scaled by height/720).
 * ui_set_theme copies the struct and the strings (up to 63 bytes each); the TTF data is used in
 * place and must stay valid while the theme is in use. Layout spacing follows Chakra Petch's
 * metrics (1.3 em line height, 0.992 em ascent); other fonts work but sit slightly differently. */
typedef struct {
    uint32_t ground;      /* full-screen background (start and search screens), dark text on key chips */
    uint32_t panel;       /* menu, channel panel, banner (translucent) */
    uint32_t sel;         /* selected row / cell / button */
    uint32_t text;        /* main text; also the background of key chips ("OK", "ESC") */
    uint32_t data;        /* values: frequencies, settings, the tuned marker */
    uint32_t accent;      /* top bars, selection outlines, tab underline, signal bars, progress */
    uint32_t quiet;       /* secondary text, borders */
    uint32_t dim;         /* empty signal segments, divider lines, progress track */
    uint32_t cell;        /* unselected grid cells and result cards */
    uint32_t warn;        /* "PRESS OK AGAIN", "NO PICTURE FOUND" */
    uint32_t bad;         /* the single segment shown for a very weak signal */
    uint32_t alarm;       /* NO SIGNAL header background (drawn with `text` on it) */
    uint32_t rec_dot;     /* recording square */
    uint32_t rec_text;    /* "REC 02:14" */
    const unsigned char *font_regular;  /* TTF data for normal text, NULL = built-in Chakra Petch SemiBold */
    int font_regular_size;              /* bytes */
    const unsigned char *font_bold;     /* TTF data for titles, tabs, key chips; NULL = built-in Chakra Petch Bold */
    int font_bold_size;
    float accent_bar;     /* height of the accent bar on top of panels and screens (3) */
    float outline;        /* selection outline thickness (3) */
    float border;         /* button and tag border thickness (2) */
    const char *product;        /* product name in running text, e.g. "AnalogAscention"; NULL = that.
                                   Upper-cased for the menu title and the search screen. */
    const char *product_title;  /* start screen title, '\n' splits it in two lines; NULL = product
                                   (for the default: "Analog\nAscention") */
    const char *tagline;        /* start screen line under the title; NULL = the default
                                   "Analog 5.8 GHz receiver for the Ascent VRX Pro" */
} ui_theme_t;

const ui_theme_t *ui_theme_default(void);                 /* the fpvOS-matching look (LOOK A) */
void  ui_set_theme(ui_t *ui, const ui_theme_t *theme);    /* copies it, redraw follows; NULL = default.
                                                             A font that stb_truetype cannot read falls
                                                             back to the built-in one. */
const ui_theme_t *ui_get_theme(const ui_t *ui);           /* the theme in use (strings point into ui) */

/* Extra queries (optional for the receiver). */
enum ui_screen { UI_SCREEN_START, UI_SCREEN_LIVE, UI_SCREEN_CHANNELS, UI_SCREEN_MENU, UI_SCREEN_SEARCH,
                 UI_SCREEN_RECORDINGS, UI_SCREEN_PLAYER };
int   ui_screen(const ui_t *ui);                /* enum ui_screen */
int   ui_picture_visible(const ui_t *ui);       /* 0 on the start and search screens (they cover the picture);
                                                   on the player screen the picture is the recording */
int   ui_save_now(ui_t *ui);                    /* write the settings file now if anything changed; 0 = ok */
void  ui_invalidate(ui_t *ui);                  /* the next ui_tick returns 1 (e.g. after the application changed the
                                                   size of the surface it passes to ui_draw; the layout follows the
                                                   surface size on every ui_draw, no other call is needed) */

/* Channel table (also used by the receiver): 11 bands x 8 channels, as in QuickPanel.dc.html. */
#define UI_BANDS 11
int   ui_channel_khz(int band, int ch);         /* band 0..10, ch 0..7; 0 if out of range */
const char *ui_band_name(int band);             /* "BOSCAM A", ...; "" if out of range */
char  ui_band_letter(int band);                 /* 'A', 'B', 'E', 'F', 'R', 'L', 'D', 'U', 'O', 'H', 'X' */
int   ui_channel_find(int khz, int *band, int *ch);  /* 1 if khz (to the nearest MHz) is a table channel;
                                                        the first match in table order wins */

#ifdef __cplusplus
}
#endif
#endif
