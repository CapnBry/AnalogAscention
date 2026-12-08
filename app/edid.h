// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The screen's EDID, read: what it lists (its own timings, CTA-861 video formats, DisplayID timings), the range it
// says it syncs to, and whether it can follow a changing frame length (AMD FreeSync, HDMI 2.1 VRR). Pure functions over
// the bytes (no DRM calls): tested on the PC (app/tests/edid_test.c). The mode choice (app/modepick.c) uses it to keep
// to the modes the screen itself asks for: some screens (AR glasses) go black on a rate they do not list, although the
// kernel lists it (it adds the 1000/1001 twin of every CTA format: 59.94 for a 60 Hz one).
#ifndef EDID_H
#define EDID_H
#include <stddef.h>
#include <stdint.h>

#define EDID_MAX_MODES 96
#define EDID_MAX_VICS 64

enum { ED_SRC_DTD, ED_SRC_CTA_DTD, ED_SRC_VIC, ED_SRC_STD, ED_SRC_EST, ED_SRC_HDMI_VIC, ED_SRC_DISPLAYID };
typedef struct {
    int w, h, mhz;            // active size, refresh in millihertz (a field rate for interlaced)
    int clock_khz;            // pixel clock (0: not known, e.g. a standard timing)
    int htotal, vtotal;       // (0: not known)
    uint8_t src, interlaced, native, y420only;   // ED_SRC_*; the screen's native / preferred format; 4:2:0 only (CTA)
} edid_mode_t;

typedef struct {
    int valid;                // a base block with the header was found (bad checksums are counted, not refused)
    int bad_checksum;         // blocks whose checksum is wrong
    int nblocks;              // 128-byte blocks read
    char mfg[4];              // PNP id, e.g. "ACI"
    unsigned product;         // product code
    int year, week, version, revision;
    char name[14];            // monitor name descriptor (0xFC), "" = none
    int digital, continuous;  // digital input; EDID 1.4 "continuous frequency" (the range below is a promise)
    // range limits descriptor (0xFD)
    int has_range, vmin_hz, vmax_hz, hmin_khz, hmax_khz, max_clock_mhz;
    // CTA-861 extension
    int cta, cta_rev, nvic; uint8_t vic[EDID_MAX_VICS];   // the video data block's VICs, in order
    int hdmi;                 // HDMI 1.x VSDB (OUI 00-0C-03): an HDMI sink
    int hdmi_max_tmds_mhz;    // from it (0: not given)
    int hf;                   // HDMI Forum VSDB (OUI C4-5D-D8)
    int hf_max_tmds_mhz;
    int vrr_min_hz, vrr_max_hz;    // HDMI 2.1 VRR range from the HF-VSDB (0 = none)
    int freesync, fs_min_hz, fs_max_hz;   // AMD VSDB (OUI 00-00-1A): FreeSync over HDMI
    int displayid;            // a DisplayID extension block was read
    edid_mode_t mode[EDID_MAX_MODES]; int nmodes;
} edid_info_t;

// Parse n bytes (128 per block). 0 = parsed (e->valid), -1 = not an EDID.
int edid_parse(const uint8_t *b, size_t n, edid_info_t *e);

// How the EDID lists a mode (size, refresh in mHz, interlaced):
enum {
    ED_NONE = 0,              // not listed (the kernel's own addition, or another screen's)
    ED_TWIN = 1,              // the 1000/1001 twin of a listed rate (59.94 for 60, 119.88 for 120, 60 for 59.94): CTA-861
                              // says a sink takes both, some do not
    ED_EXACT = 2              // listed (to 0.03 %)
};
int edid_lists(const edid_info_t *e, int w, int h, int mhz, int interlaced);
// The range limits descriptor covers this rate with room for the display lock's frame length (+-0.5 %).
int edid_range_covers(const edid_info_t *e, int mhz);
// The screen says it follows a changing frame length (FreeSync, HDMI 2.1 VRR): its range, 0 = none.
int edid_vrr_range(const edid_info_t *e, int *min_hz, int *max_hz);
// The preferred (first) timing, -1 = none.
int edid_preferred(const edid_info_t *e);
// The monitor's identity without its serial number: "ACI 0x27a8 VG27AQ5A (2022)".
const char *edid_ident(const edid_info_t *e, char *b, size_t n);
// A readable summary (several lines: identity, ranges, every listed mode); returns the length written.
size_t edid_summary(const edid_info_t *e, char *b, size_t n);
// The EDID with its serial numbers taken out (the 32-bit serial, the serial string descriptor blanked, checksums
// fixed): the bytes to keep in a diagnostic capture. In place; returns the blocks changed.
int edid_strip_serial(uint8_t *b, size_t n);
#endif
