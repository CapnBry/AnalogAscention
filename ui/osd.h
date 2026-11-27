// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* Software drawing into an ARGB8888 premultiplied surface: fills, outlines and anti-aliased text
 * (Chakra Petch through stb_truetype, glyphs cached per font x pixel size x codepoint).
 * Colours passed in are straight (not premultiplied) 0xAARRGGBB. */
#ifndef ANALOGASCENTION_OSD_H
#define ANALOGASCENTION_OSD_H

#include <stdint.h>
#include "ui.h"

typedef struct osd osd_t;

enum { OSD_SEMIBOLD = 0, OSD_BOLD = 1, OSD_NFONTS = 2 };

/* Vertical metrics of Chakra Petch (both faces), in em: line-height "normal" = 1.3 em,
 * baseline 0.992 em below the top of a normal line box. */
#define OSD_ASC   0.992f
#define OSD_DESC  0.308f

osd_t *osd_new(void);
void   osd_free(osd_t *o);

/* Replace a face (OSD_SEMIBOLD or OSD_BOLD) with TTF data used in place; NULL = the built-in Chakra
 * Petch face. size is the data length in bytes (0 = unknown, then the data is trusted). Clears the
 * glyph cache when the face changes. Returns -1 (and uses the built-in face) if the data cannot be read. */
int osd_set_font(osd_t *o, int which, const unsigned char *ttf, int size);

/* Clip rectangle in surface pixels (x0,y0 inclusive, x1,y1 exclusive); always also clipped to the surface. */
void osd_clip(osd_t *o, int x0, int y0, int x1, int y1);
void osd_noclip(osd_t *o);

void osd_clear(ui_surface_t *s, uint32_t argb);                      /* set every pixel (no blending) */
void osd_fill(osd_t *o, ui_surface_t *s, int x, int y, int w, int h, uint32_t argb);   /* source-over */
void osd_frame(osd_t *o, ui_surface_t *s, int x, int y, int w, int h, int t, uint32_t argb); /* inner outline, t px */
/* Right-pointing triangle (play symbol): left edge from (x,y) to (x,y+h), tip at (x+w, y+h/2);
 * pixel coordinates, anti-aliased along the slanted edges. */
void osd_triangle_right(osd_t *o, ui_surface_t *s, float x, float y, float w, float h, uint32_t argb);

/* Text: UTF-8, px = font size in pixels (em), ls = letter spacing in pixels added after every glyph
 * except the last. x is the left edge of the pen, y the baseline. Returns the pen x after the text. */
float osd_text(osd_t *o, ui_surface_t *s, int font, float px, float ls, float x, float y, uint32_t argb, const char *str);
float osd_text_width(osd_t *o, int font, float px, float ls, const char *str);
/* Width of the first n bytes of str. */
float osd_text_width_n(osd_t *o, int font, float px, float ls, const char *str, int n);

/* Cache statistics (for tests). */
void osd_cache_stats(const osd_t *o, int *glyphs, int *bytes, int *flushes);

#endif
