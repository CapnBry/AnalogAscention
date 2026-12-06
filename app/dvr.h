// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* Recording and playback for the reference application: H.264 in fragmented MP4 through the box's hardware codec
 * (Rockchip MPP), the fields scaled by the 2D engine (RGA, librga.so.2, looked up at run time; without it the CPU
 * scales). A recording is what the receiver shows, as 640 x 480 square pixels (4:3) at the field rate (59.94 or 50
 * pictures a second), full-range BT.601 colours; a file cut off by a power cut or a full card plays up to its last
 * complete half second that reached the card (the file is synced once a second). Built in when the application is
 * compiled with AA_DVR. */
#ifndef AA_DVR_H
#define AA_DVR_H
#include <stddef.h>
#include <stdint.h>

#define DVR_W 640
#define DVR_H 480

typedef struct { char name[64]; int seconds; int size_mb; long long mtime; } dvr_file_t;   /* mtime: when the recording started (seconds since 1970) */

int  dvr_available(void);                       /* 0 when built without the codec */
void dvr_init(const char *dir);                 /* directory for the files */

/* recording */
int  dvr_rec_start(int mbit, int pal);          /* 0 = started. pal: the standard of the fields now coming (encoder rate,
                                                   colour description); each field's time in the file follows its own
                                                   row count (286 = PAL), and fields the recorder could not take
                                                   lengthen the picture before them, so the file always keeps time */
void dvr_rec_stop(void);                          /* waits for the recorder up to AA_DVR_STOP_MS (3000) ms; a recorder held
                                                   longer by the card closes its file on its own */
void dvr_rec_finish(void);                        /* the same, waiting for it to the end (at exit, before a restart) */
int  dvr_rec_active(void);
int  dvr_rec_seconds(void);
/* the file being recorded: its full path ("" until the recorder has opened it, and when not recording) */
void dvr_rec_path(char *buf, size_t n);
/* the picture settings mirror (left-right) and flip (upside down), applied to the recording as on the screen */
void dvr_rec_view(int mirror, int flip);
/* one displayed field: 240 (286 for PAL) rows of 720 luma, and its chroma rows (360 Cb,Cr pairs each; row r of the
 * chroma belongs to luma rows r and r + 1, r even). Copies and returns at once; called from the picture thread. */
void dvr_rec_field(const uint8_t *luma, int luma_pitch, const uint8_t *chroma, int chroma_pitch, int rows);

/* the files, newest first (the one being recorded is left out). A file that was not closed (power cut) is counted
 * once and its length written into its header, so the next list reads it in one small read like any other. */
int  dvr_list(dvr_file_t *out, int max);        /* returns how many */
int  dvr_delete(const char *name);
int  dvr_generation(void);                      /* counts up when the set of files changed */

/* playback: frames come out through the callback at their own pace (NV12, DVR_W x DVR_H, given strides) */
typedef void (*dvr_frame_cb)(void *user, const uint8_t *y, int y_pitch, const uint8_t *uv, int uv_pitch, int w, int h);
int  dvr_play_start(const char *name, dvr_frame_cb cb, void *user);
void dvr_play_stop(void);
void dvr_play_pause(int on);
void dvr_play_seek(int seconds_relative);
int  dvr_play_active(void);                     /* drops to 0 at the end of the file */
int  dvr_play_paused(void);
int  dvr_play_seconds(void);
int  dvr_play_total(void);
#endif
