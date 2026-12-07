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
} aa_rxlog_snap_t;
typedef void (*aa_rxlog_opts_fn)(char *buf, size_t n);      // the options in use, as text (called by the writer)
void rxl_frame(const uint8_t *hdr);                     // reader thread: a stream frame's header (bytes 26, 36..41)
void rxl_dma53(unsigned sw, unsigned lev_a, unsigned lev_b);   // reader thread, STREAM mode 53: the radio's switches since the frame before, its chain levels
void rxl_field(const aa_rxlog_snap_t *s);               // tracking thread: end of a field (returns at once when off)
int  rxl_start(const char *path, const char *note, const char *version, aa_rxlog_opts_fn fn);
void rxl_stop(void);
int  rxl_active(void);
void rxl_options_changed(void);
#endif
