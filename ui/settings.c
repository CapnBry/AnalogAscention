// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* Settings: descriptors (defaults, ranges, names) and the "key: value" settings file. */
#define _POSIX_C_SOURCE 200809L
#include "ui_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

static const ui_choice_t c_offon[]     = { { 0, "OFF" }, { 1, "ON" } };
static const ui_choice_t c_search[]    = { { 0, "ALL 88" }, { 1, "COMMON 48" } };
static const ui_choice_t c_standard[]  = { { 0, "AUTO" }, { 1, "NTSC" }, { 2, "PAL" } };
static const ui_choice_t c_sharp[]     = { { 0, "OFF" }, { 1, "LOW" }, { 2, "MEDIUM" }, { 3, "HIGH" } };
static const ui_choice_t c_aspect[]    = { { 0, "4:3" }, { 1, "16:9" }, { 2, "ZOOM" } };
static const ui_choice_t c_antenna[]   = { { 0, "AUTO" }, { 1, "A" }, { 2, "B" } };
static const ui_choice_t c_banner[]    = { { 0, "OFF" }, { 1, "BRIEF" }, { 2, "ALWAYS" } };
static const ui_choice_t c_readout[]   = { { 0, "BARS" }, { 1, "dB" }, { 2, "BARS + dB" } };
static const ui_choice_t c_nosig[]     = { { 0, "STATIC" }, { 1, "BLACK" }, { 2, "LAST PICTURE" } };
static const ui_choice_t c_display[]   = { { 0, "TEAR-FREE" }, { 1, "LOWEST DELAY" } };
static const ui_choice_t c_quality[]   = { { 4, "4 Mbit/s" }, { 6, "6 Mbit/s" }, { 8, "8 Mbit/s" } };
static const ui_choice_t c_onloss[]    = { { 0, "KEEP" }, { 1, "PAUSE" } };
static const ui_choice_t c_startup[]   = { { 0, "ALWAYS HD" }, { 1, "REMEMBER" } };
static const ui_choice_t c_look[]      = { { 0, "FPVOS" } };
static const ui_choice_t c_side[]      = { { 0, "LEFT" }, { 1, "RIGHT" } };

#define CH(arr) arr, (int)(sizeof arr / sizeof arr[0])
#define NUM(min, max) min, max, NULL, 0

/*  key                 name                def   range / choices         wrap auto unit    sign pic */
const ui_setdesc_t ui_setdesc[UI_SET_COUNT] = {
    [UI_SET_FREQ_MHZ]        = { "frequency_mhz",   "Frequency",       5740, NUM(UI_FREQ_MIN_MHZ, UI_FREQ_MAX_MHZ), 0, 0, " MHz", 0, 0 },
    [UI_SET_BAND]            = { "band",            "Band",            3,    NUM(0, UI_BANDS - 1), 0, 0, NULL, 0, 0 },
    [UI_SET_CHANNEL]         = { "channel",         "Channel",         0,    NUM(0, 7),            0, 0, NULL, 0, 0 },
    [UI_SET_FINE_TUNE]       = { "fine_tune",       "Fine tune",       UI_AUTO, NUM(-3, 3),        0, 1, " MHz", 1, 0 },
    [UI_SET_SEARCH_BANDS]    = { "search_bands",    "Search bands",    0, 0, 0, CH(c_search),   1, 0, NULL, 0, 0 },
    [UI_SET_STANDARD]        = { "standard",        "Standard",        0, 0, 0, CH(c_standard), 1, 0, NULL, 0, 0 },
    [UI_SET_BRIGHTNESS]      = { "brightness",      "Brightness",      50,   NUM(0, 100),          0, 0, NULL, 0, 1 },
    [UI_SET_CONTRAST]        = { "contrast",        "Contrast",        50,   NUM(0, 100),          0, 0, NULL, 0, 1 },
    [UI_SET_SATURATION]      = { "saturation",      "Saturation",      50,   NUM(0, 100),          0, 0, NULL, 0, 1 },
    [UI_SET_HUE]             = { "hue",             "Hue",             0,    NUM(-30, 30),         0, 0, NULL, 1, 1 },
    [UI_SET_SHARPNESS]       = { "sharpness",       "Sharpness",       2, 0, 0, CH(c_sharp),    1, 0, NULL, 0, 1 },
    [UI_SET_NOISE_REDUCTION] = { "noise_reduction", "Noise reduction", 1, 0, 0, CH(c_offon),    1, 0, NULL, 0, 1 },
    [UI_SET_COLOUR]          = { "colour",          "Colour",          1, 0, 0, CH(c_offon),    1, 0, NULL, 0, 1 },
    [UI_SET_ASPECT]          = { "aspect",          "Aspect",          0, 0, 0, CH(c_aspect),   1, 0, NULL, 0, 1 },
    [UI_SET_MIRROR]          = { "mirror",          "Mirror",          0, 0, 0, CH(c_offon),    1, 0, NULL, 0, 1 },
    [UI_SET_FLIP]            = { "flip",            "Flip",            0, 0, 0, CH(c_offon),    1, 0, NULL, 0, 1 },
    [UI_SET_NEGATIVE]        = { "negative",        "Negative",        0, 0, 0, CH(c_offon),    1, 0, NULL, 0, 1 },
    [UI_SET_ANTENNA]         = { "antenna",         "Antenna",         0, 0, 0, CH(c_antenna),  1, 0, NULL, 0, 0 },
    [UI_SET_GAIN]            = { "gain",            "Gain",            UI_AUTO, NUM(1, 10),        0, 1, NULL, 0, 0 },
    [UI_SET_BANNER]          = { "banner",          "Banner",          1, 0, 0, CH(c_banner),   1, 0, NULL, 0, 0 },
    [UI_SET_READOUT]         = { "signal_readout",  "Signal readout",  2, 0, 0, CH(c_readout),  1, 0, NULL, 0, 0 },
    [UI_SET_NO_SIGNAL]       = { "without_signal",  "Without signal",  0, 0, 0, CH(c_nosig),    1, 0, NULL, 0, 0 },
    [UI_SET_DISPLAY]         = { "display",         "Display",         0, 0, 0, CH(c_display),  1, 0, NULL, 0, 0 },
    [UI_SET_DVR_QUALITY]     = { "dvr_quality",     "Quality",         6, 0, 0, CH(c_quality),  1, 0, NULL, 0, 0 },
    [UI_SET_DVR_ON_LOSS]     = { "dvr_on_loss",     "When signal is lost", 0, 0, 0, CH(c_onloss), 1, 0, NULL, 0, 0 },
    [UI_SET_STARTUP]         = { "startup",         "Start-up",        0, 0, 0, CH(c_startup),  1, 0, NULL, 0, 0 },
    [UI_SET_LOOK]            = { "look",            "Look",            0, 0, 0, CH(c_look),     1, 0, NULL, 0, 0 },
    [UI_SET_MENU_SIDE]       = { "menu_side",       "Menu side",       0, 0, 0, CH(c_side),     1, 0, NULL, 0, 0 },
    [UI_SET_DEBUG_LOG]       = { "debug_log",       "Debug log",       0, 0, 0, CH(c_offon),    1, 0, NULL, 0, 0 },
    [UI_SET_REC_MARK]        = { "rec_mark",        "Recording mark",  1, 0, 0, CH(c_offon),    1, 0, NULL, 0, 0 },
    [UI_SET_OUT_W]           = { "out_w",           "Resolution",      0,    NUM(0, 16384),        0, 0, NULL, 0, 0 },
    [UI_SET_OUT_H]           = { "out_h",           "Resolution",      0,    NUM(0, 16384),        0, 0, NULL, 0, 0 },
    [UI_SET_OUT_MILLIHZ]     = { "out_millihz",     "Refresh rate",    0,    NUM(0, 1000000),      0, 0, NULL, 0, 0 },
    [UI_SET_VSYNC_LOCK]      = { "vsync_lock",      "Refresh Sync",    0, 0, 0, CH(c_offon),    1, 0, NULL, 0, 0 },
};

const char *ui_setting_key(int id)
{
    if (id < 0 || id >= UI_SET_COUNT) return NULL;
    return ui_setdesc[id].key;
}

static int choice_index(const ui_setdesc_t *d, int v)
{
    for (int i = 0; i < d->nchoices; i++)
        if (d->choices[i].value == v) return i;
    return -1;
}

int set_valid(int id, int v)
{
    const ui_setdesc_t *d = &ui_setdesc[id];
    if (d->choices) return choice_index(d, v) >= 0;
    if (d->has_auto && v == UI_AUTO) return 1;
    return v >= d->min && v <= d->max;
}

int set_step(int id, int v, int up)
{
    const ui_setdesc_t *d = &ui_setdesc[id];
    if (d->choices) {                        /* list drawn top to bottom in order: UP = previous */
        int i = choice_index(d, v);
        if (i < 0) return d->def;
        i += up ? -1 : 1;
        if (i < 0) i = d->wrap ? d->nchoices - 1 : 0;
        if (i >= d->nchoices) i = d->wrap ? 0 : d->nchoices - 1;
        return d->choices[i].value;
    }
    /* numbers: the higher value is drawn above, AUTO sits below the minimum */
    if (d->has_auto && v == UI_AUTO) return up ? d->min : UI_AUTO;
    if (up) return v < d->max ? v + 1 : d->max;
    if (v > d->min) return v - 1;
    return d->has_auto ? UI_AUTO : d->min;
}

void set_label(int id, int v, char *buf, int n)
{
    const ui_setdesc_t *d = &ui_setdesc[id];
    if (d->choices) {
        int i = choice_index(d, v);
        snprintf(buf, (size_t)n, "%s", i >= 0 ? d->choices[i].label : "?");
        return;
    }
    if (d->has_auto && v == UI_AUTO) {
        snprintf(buf, (size_t)n, "AUTO");
        return;
    }
    snprintf(buf, (size_t)n, (d->sign && v > 0) ? "+%d%s" : "%d%s", v, d->unit ? d->unit : "");
}

void set_defaults(int *val)
{
    for (int i = 0; i < UI_SET_COUNT; i++) val[i] = ui_setdesc[i].def;
}

int set_load(const char *path, int *val)
{
    if (!path) return -1;
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        char *k = line;
        while (*k == ' ' || *k == '\t') k++;
        char *e = colon;
        while (e > k && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        char *end;
        long v = strtol(colon + 1, &end, 10);
        if (end == colon + 1) continue;
        for (int i = 0; i < UI_SET_COUNT; i++) {
            if (ui_setdesc[i].key && strcmp(ui_setdesc[i].key, k) == 0) {
                if (set_valid(i, (int)v)) val[i] = (int)v;
                break;
            }
        }
    }
    fclose(f);
    return 0;
}

int set_save(const char *path, const int *val)
{
    if (!path) return -1;
    size_t n = strlen(path);
    char *tmp = malloc(n + 5);
    if (!tmp) return -1;
    memcpy(tmp, path, n);
    memcpy(tmp + n, ".tmp", 5);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        free(tmp);
        return -1;
    }
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        free(tmp);
        return -1;
    }
    fprintf(f, "# AnalogAscention settings\n");
    for (int i = 0; i < UI_SET_COUNT; i++)
        if (ui_setdesc[i].key) fprintf(f, "%s: %d\n", ui_setdesc[i].key, val[i]);
    int ok = fflush(f) == 0;
    ok = ok && fsync(fd) == 0;
    ok = (fclose(f) == 0) && ok;
    if (ok) ok = rename(tmp, path) == 0;
    if (ok) {
        /* make the rename itself durable (a power cut right after a change must not lose it):
         * fsync the directory that holds the file; errors are ignored */
        char *slash = strrchr(tmp, '/');
        if (slash == tmp) slash[1] = 0;
        else if (slash) *slash = 0;
        int dfd = open(slash ? tmp : ".", O_RDONLY | O_DIRECTORY);
        if (dfd >= 0) {
            (void)fsync(dfd);
            close(dfd);
        }
    }
    free(tmp);
    return ok ? 0 : -1;
}
