// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* AnalogAscention engine: analog 5.8 GHz FM video reception on an Artosyn AR8030 radio.
 *
 * The engine owns the radio link (the sample stream, tuning, gain, the search) and the demodulator (its worker
 * threads and the tracking thread). It hands over finished picture lines and fields through two callbacks and is
 * told what to do through the functions below. It knows nothing about displays, keys or menus: those are the
 * application's (see app/ for the reference application).
 *
 * One radio, one engine: the engine is a singleton. All functions may be called from any thread once aa_start()
 * has returned 0.
 */
#ifndef AA_ENGINE_H
#define AA_ENGINE_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AA_COLS 720                       /* pixels per picture line */
#define AA_MAX_FIELD_LINES 320

/* A finished field: `lines` rows of AA_COLS luma bytes at `luma` (row r = field line r; the active picture starts
 * at row 20 for NTSC, 22 for PAL and is 240 / 286 rows). Colour for the same rows: aa_field_chroma(), AA_COLS bytes
 * per row holding 360 (Cb, Cr) pairs, valid on even rows (an odd row shares the row above). Called on the engine's
 * tracking thread: return quickly (copy, do not block). */
typedef void (*aa_field_cb)(void *user, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t field_no);
/* Each finished line as it comes (for a lowest-delay display path); may be NULL. */
typedef void (*aa_line_cb)(void *user, int row, const uint8_t *px, int pal);
typedef struct { aa_field_cb field; aa_line_cb line; void *user; } aa_sink_t;

typedef struct {
    int stream_mode;          /* radio stream mode: 27 = line-locked + antenna diversity (default) */
    int sweep;                /* 1 = measurement-step receive (default; no tap freezes), 0 = the firmware's broadcast receive */
    uint32_t sweep_ticks;     /* length of the step, radio ticks (25912 = one NTSC field) */
    int sweep_lock;           /* 1 = keep the receiver's off-time parked in the vertical blanking */
    int workers;              /* demodulator threads, 1..4 (3) */
    int fixed_gain;           /* -1 = automatic, else the radio's gain value 0..127 */
    int bwcode;               /* radio bandwidth code (4 = 20 MHz, the default); -1 = leave it as loaded */
    int lo_offset_khz;        /* radio LO relative to the channel frequency (-3000) */
    int status_every_s;       /* print a status line to stderr every N seconds (0 = never, the default) */
    int verbose;              /* 1 = also the demodulator's debug messages and every gain change (0 = only start-up,
                                 lock acquired / lost, and errors: the default) */
    void (*poll)(void *user); /* called every 50 ms from a low-priority housekeeping thread (may be NULL) */
    void *user;
} aa_config_t;
void aa_config_default(aa_config_t *c);

/* Connects to the radio (which must already run the analog firmware image), sets it up and starts all threads.
 * 0 = running. */
int  aa_start(const aa_config_t *cfg, const aa_sink_t *sink);
void aa_stop(void);                       /* stops the stream and the threads */
int  aa_running(void);
void aa_request_stop(void);               /* from a signal handler: makes aa_running() 0 */

/* Tuning. Takes effect within one field; the demodulator acquires afresh. */
int  aa_tune(int khz);
int  aa_tuned_khz(void);
void aa_set_lo_offset(int khz);
void aa_set_gain(int gain);               /* -1 = automatic */
/* Receive chain: 0 = automatic (antenna diversity, the default), 1 = hold antenna A, 2 = hold antenna B. Takes
 * effect within 0.2 s without interrupting the stream, on a radio image that supports it (aa_can_force_antenna();
 * the choice is kept and sent once one does). */
void aa_set_antenna(int mode);
int  aa_can_force_antenna(void);          /* 1 = the loaded radio image can hold one chain (stream mode 27) */

/* Picture settings that live in the demodulator. */
void aa_set_sharpness(int level);         /* 0 soft .. 3 crisp (2) */
void aa_set_noise_reduction(int on);
void aa_set_colour(int on);
/* The picture (docs/COLOUR.md; the fields as ardsp_picture_t in ardsp.h): mode 0 = STANDARD (decoded by the TV
 * standard: black from the back porch plus the setup, white from the sync height, colour against the line's own burst),
 * 2 = LEGACY (0.1.0's look; for comparing old recordings, not in the menu); setup -1 = by the standard (NTSC 7.5 IRE,
 * PAL 0) or tenths of IRE; brightness -30..30 levels; contrast 50..150 %; saturation 0..200 %; hue -30..30 degrees
 * (NTSC); gamma -5..5; highlights 0 cut at 100 IRE, 1 rolled off (default), 2 rolled off more. All of it in the
 * decoder at no cost per pixel, so recordings get it too. */
typedef struct { int mode, setup, brightness, contrast, saturation, hue, gamma, highlights; } aa_picture_t;
void aa_set_picture(const aa_picture_t *p);
/* The colour decoder's view of the signal: subcarrier against the receiver's clock (Hz), the burst amplitude against
 * half the sync height in the colour path (1.0 = flat chain, standard burst), burst lock, black level in use (IRE). */
typedef struct { double sc_hz, chroma_gain, setup_ire; int burst_locked; } aa_colour_info_t;
void aa_colour_info(aa_colour_info_t *ci);
void aa_set_no_signal(int mode);         /* without a lock: 0 = snow, 1 = black, 2 = keep the last picture */
void aa_set_standard(int mode);           /* 0 = automatic NTSC / PAL, 1 = NTSC only, 2 = PAL only */
const uint8_t *aa_field_chroma(void);

typedef struct {
    int locked;               /* a real picture is locked (sync edges measured, levels found) */
    int pal;                  /* standard of the fields being delivered (the snow without a lock: 0, NTSC) */
    int antenna;              /* receive chain of the last frame: 0 = A, 1 = B */
    double cn_db;             /* carrier-to-noise estimate, dB */
    double amplitude;         /* carrier amplitude at the sample tap (about 20 .. 100 when the gain is right) */
    double clip_pct;
    int gain;                 /* current radio gain value */
    uint64_t frames, frames_lost, blocks_dropped, lock_losses, fields;
} aa_status_t;
void aa_get_status(aa_status_t *st);

/* Search: measures the carrier amplitude on every frequency of the list, finds where the carriers really are and
 * tests the strongest for a lockable picture. Runs in the engine; poll its state. */
#define AA_SEARCH_MAX 96
typedef struct { int index, khz, cn_db, pal, has_picture; } aa_search_hit_t;   /* index into the list, -1 = not a list frequency */
typedef struct {
    int active, finished;     /* finished: a search has run to its end since the last aa_search_start() */
    int done, total;          /* list entries measured so far / in the list */
    unsigned char level[AA_SEARCH_MAX];    /* 0..100 per list entry */
    int n_hits; aa_search_hit_t hit[8];    /* confirmed so far, in the end sorted: pictures first, best first */
} aa_search_t;
int  aa_search_start(const int *khz, int n);        /* n <= AA_SEARCH_MAX; the engine tunes back afterwards */
void aa_search_cancel(void);
void aa_search_get(aa_search_t *s);
void aa_search_print(void);                         /* debug: the measured table to stderr */

/* Diagnostic capture, for bug reports: the next `frames` stream frames exactly as the radio sends them (about 2600
 * frames = 1 s = 18 MB with a picture), copied into memory by the engine's reader thread; the format is the raw
 * recording that build/rxfile replays (records "AAR3", see engine/rxfile.c). aa_diag_start allocates and touches the
 * buffer first (frames x 8 KB, call it from a thread that may take a few tens of ms): 0 = capturing, -1 = one is
 * already held, or no memory. aa_diag_poll: 1 = complete (*buf, *len valid until aa_diag_release), 0 = capturing,
 * -1 = none. aa_diag_release frees it (also cancels one that is still capturing). aa_diag_info writes the engine's
 * state as text (levels, line period, standard, gain, C/N, line-synchronous parameters, counters, ARDSP_* / AA_*
 * variables) and returns its length. */
int  aa_diag_start(int frames);
int  aa_diag_poll(const uint8_t **buf, size_t *len);
void aa_diag_release(void);
int  aa_diag_info(char *buf, size_t n);

/* Debug hooks: files AA_HOOK "name" (/tmp/analogascention-name) that the engine (rec, req, gain) and the reference
 * application (cmd, key, snap, ...) look for while they run, a few times a second. Only with AA_DEBUG_HOOKS=1 in the
 * environment when aa_start() is called: a normal run does not poll /tmp. */
#define AA_HOOK "/tmp/analogascention-"
int  aa_debug_hooks(void);                /* 1 = the hooks are on */

/* Thread helpers the application may use for its own threads on the same box. */
void aa_pin(int core);
void aa_rt_prio(int prio);

#ifdef __cplusplus
}
#endif
#endif
