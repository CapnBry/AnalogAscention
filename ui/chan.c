// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* Channel table: 11 bands x 8 channels, names and frequencies as in QuickPanel.dc.html. */
#include "ui.h"

static const struct { char letter; const char *name; short mhz[8]; } bands[UI_BANDS] = {
    { 'A', "BOSCAM A", { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 } },
    { 'B', "BOSCAM B", { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 } },
    { 'E', "BOSCAM E", { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 } },
    { 'F', "FATSHARK", { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 } },
    { 'R', "RACEBAND", { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 } },
    { 'L', "LOWRACE",  { 5362, 5399, 5436, 5473, 5510, 5547, 5584, 5621 } },
    { 'D', "LOW 2",    { 5333, 5373, 5413, 5453, 5493, 5533, 5573, 5613 } },
    { 'U', "EXT U",    { 5325, 5348, 5366, 5384, 5402, 5420, 5438, 5456 } },
    { 'O', "EXT O",    { 5474, 5492, 5510, 5528, 5546, 5564, 5582, 5600 } },
    { 'H', "EXT H",    { 5653, 5693, 5733, 5773, 5813, 5853, 5893, 5933 } },
    { 'X', "EXT X",    { 4990, 5020, 5050, 5080, 5110, 5140, 5170, 5200 } },
};

int ui_channel_khz(int band, int ch)
{
    if (band < 0 || band >= UI_BANDS || ch < 0 || ch >= 8) return 0;
    return bands[band].mhz[ch] * 1000;
}

const char *ui_band_name(int band)
{
    if (band < 0 || band >= UI_BANDS) return "";
    return bands[band].name;
}

char ui_band_letter(int band)
{
    if (band < 0 || band >= UI_BANDS) return '?';
    return bands[band].letter;
}

int ui_channel_find(int khz, int *band, int *ch)
{
    int mhz = (khz + 500) / 1000;
    for (int b = 0; b < UI_BANDS; b++)
        for (int c = 0; c < 8; c++)
            if (bands[b].mhz[c] == mhz) {
                if (band) *band = b;
                if (ch) *ch = c;
                return 1;
            }
    return 0;
}
