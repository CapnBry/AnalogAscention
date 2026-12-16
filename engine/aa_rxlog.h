// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Reception log (engine-internal; the application's interface is rxl_start / _stop / _active in aa_engine.h).
#ifndef AA_RXLOG_H
#define AA_RXLOG_H
#include <stdint.h>
#include <stddef.h>
// what the engine hands over at the end of each field (running totals; the log writes the differences)
typedef struct {
    uint64_t field, frames, lost, dropped, lines, linesb, held, hs_lines, hs_sync, coasted, hlost, disp_drop, disp_rep;
    int locked, pal, gain, weak, afc_khz; float cn_db, amp, sync_mhz;   // (sync_mhz: the tracked sync tip from the LO; afc_khz: the LO AFC)
    uint64_t held_rows; int miss_run, miss_run_line;    // (the fast decoder's columns, rxl_start2: rows the fade hold kept, a running total; the field's longest run of lines without a sync pulse found and the field line it began on, -1: none / not counted)
} aa_rxlog_snap_t;
typedef void (*aa_rxlog_opts_fn)(char *buf, size_t n);      // the options in use, as text (called by the writer)
void rxl_frame(const uint8_t *hdr);                     // reader thread: a stream frame's header (bytes 26, 36..41)
void rxl_dma53(unsigned sw, unsigned lev_a, unsigned lev_b);   // reader thread, STREAM mode 53: the radio's switches since the frame before, its chain levels
void rxl_field(const aa_rxlog_snap_t *s);               // tracking thread: end of a field (returns at once when off)
int  rxl_start(const char *path, const char *note, const char *version, aa_rxlog_opts_fn fn);   // the 27 columns of log format 1
// fast_cols: three more columns at the end of each line, for the fast decoder: held_rows (rows the fade hold kept in
// the field), sync_miss_run (the field's longest run of lines in a row without a sync pulse found) and sync_miss_line
// (the field line that run began on; -1: none, or the classic decoder, which does not count it)
int  rxl_start2(const char *path, const char *note, const char *version, aa_rxlog_opts_fn fn, int fast_cols);
void rxl_stop(void);
int  rxl_active(void);
void rxl_options_changed(void);
#endif
