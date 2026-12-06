// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Latency instrumentation (docs/LATENCY.md), only with AA_LATDBG=1. Off, every hook is one test of aa_lat_on.
// On: the threads put fixed-size records (CLOCK_MONOTONIC nanoseconds) into one array allocated and touched at the
// start (AA_LATDBG_MB, default 64 MB; records past its end are dropped and counted); at exit the array is written to
// /tmp/aa-lat.bin (AA_LATDBG_FILE) and a few percentiles are printed. Nothing is printed or written while it runs.
#ifndef AA_LATDBG_H
#define AA_LATDBG_H
#include <stdint.h>
#include <time.h>

typedef struct { int32_t kind, i; int64_t v[10]; } aa_lat_rec_t;
enum {
    AA_LAT_FRAME = 1,    // a block consumed by the tracking thread. i = grid samples; v: read, plan done, worker start,
                         // worker done, consume start, consume end (host ns), radio end stamp, radio start stamp (64-bit
                         // cycles of 400 MHz), ring start, seq | stream lines << 32 | worker << 48. (A fill block: host times 0.)
    AA_LAT_LINE = 2,     // a picture line handed to the line callback (rows 0, 60, 120, 180, 240, 259 only).
                         // i = field row; v: before the callback, after it, line start, line end (ring), samples in
                         // the ring when emitted, 1 locked / 0 snow, field number
    AA_LAT_FIELD = 3,    // the application's field callback. v: enter, copy done, ready for the display, field number,
                         // lines, lowest-delay mode, pictures dropped by it, buffer
    AA_LAT_FLIP = 4,     // the display thread's commits. v: woken at the deadline, ioctl start, ioctl end, vblank count and
                         // time after it, buffer, result
    AA_LAT_VBL = 5,      // every vblank (a thread waiting on them). v: count, vblank time, thread woken, lock's lines
    AA_LAT_MODE = 6,     // the display mode: v: clock kHz, hdisplay, htotal, vdisplay, vsync_start, vsync_end, vtotal,
                         // plane y, plane h (a later one: v[7] = the vblank time from which it holds)
    AA_LAT_VLOCK = 7,    // the display lock, per refresh: v: vblank count, vblank time, phase error (ns, median of 15),
                         // lines added, rate difference (lines x 1000), integral (x 1000), camera field period (ns), kind,
                         // refreshes per field | state << 8 (app/vlock.h VLK_*), display frame measured at the mode's
                         // length (ns)
    AA_LAT_USB = 8,      // only with AA_LATDBG=2: every frame as read (also those dropped later). i = stream lines;
                         // v: the driver's time of the USB transfer that completed it (struct arlink_sock_rec), read()
                         // returned, sequence number, radio end stamp, radio start stamp (32-bit cycles), bytes read
    AA_LAT_ROW = 9,      // the application's row callback with rows going straight to the screen (LOWEST DELAY, LOW DELAY;
                         // rows 0, 20, 60, 120, 180, 240, 259 and each field's first). i = decoder row; v: now, time until the
                         // beam is next at the row (ns, 0 .. a refresh), 0 flip / 1 lowest delay / 2 low delay racing, the
                         // vblank used, picture row, the median of the last fields' first rows (ns), first row of its field
    AA_LAT_RACE = 10,    // LOW DELAY, per field (the field callback). v: now, field number, raced, its first row's time to the
                         // beam (ns), the least over its rows (ns; negative: written after the beam passed), rows late, the
                         // median used, buffer
};
extern int aa_lat_on;                   // AA_LATDBG's level: 0 off, 1 the records above, 2 also AA_LAT_USB
void aa_lat_init(void);                 // reads AA_LATDBG (idempotent); called by ardsp_new()
aa_lat_rec_t *aa_lat_new(int kind);     // a record to fill, NULL when the array is full
static inline int64_t aa_lat_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec; }
#endif
