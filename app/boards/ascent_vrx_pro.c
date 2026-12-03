// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* Caddx Ascent VRX Pro (RK3568 + AR8030 on internal USB), running fpvOS.
 * Keys: seven on a resistor ladder at SARADC channel 6, 10 bit, 1.8 V full scale; voltages and window as fpvOS's own
 * program reads them (kestrel-gnd bsp/vrx_pro.cpp). */
#include "../board.h"
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* RK3568 / RK3566 VOP2 frame length: VPn's DSP_VTOTAL_VS_END (VP0 at 0xfe040c50, each VP 0x100 further): vtotal in
 * bits 28..16, the sync end in 12..0, and an undocumented immediate bit 15 - a write with it set applies to the frame
 * being scanned out and holds until the next write. Written through /dev/mem, the way kestrel-gnd's Refresh Sync does
 * it (hal/rockchip/vop2_frame_length.cpp); the same checks: only on this SoC, only over a value that is the mode's
 * (vtotal - 1 .. 2 x vtotal, the mode's sync width), and the mode's own value put back with the bit clear. */
#define VOP2_BASE 0xfe040000u
#define VOP2_VTOTAL 0x0c50u
#define VOP2_IMD (1u << 15)
static void *vop_map; static volatile uint32_t *vop_reg; static uint32_t vop_orig;
static int vop2_open(int crtc_index) {
    char compat[512] = {0};
    FILE *f = fopen("/proc/device-tree/compatible", "r");
    if (f) { const size_t n = fread(compat, 1, sizeof compat - 1, f); fclose(f); for (size_t i = 0; i < n; i++) if (!compat[i]) compat[i] = ' '; }
    if (!strstr(compat, "rockchip,rk3568") && !strstr(compat, "rockchip,rk3566")) { fprintf(stderr, "app: display lock: not an RK3568 / RK3566\n"); return -1; }
    if (crtc_index < 0 || crtc_index > 3) return -1;
    const int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) { perror("app: display lock: /dev/mem"); return -1; }
    void *m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, VOP2_BASE);
    close(fd);
    if (m == MAP_FAILED) { perror("app: display lock: mmap"); return -1; }
    vop_map = m; vop_reg = (volatile uint32_t *)((uint8_t *)m + VOP2_VTOTAL + 0x100u * (unsigned)crtc_index);
    return 0;
}
static int vop2_take_mode(int vtotal, int vsync_lines) {
    if (!vop_reg) return -1;
    const uint32_t v = *vop_reg & ~VOP2_IMD; const int tot = (int)((v >> 16) & 0x1fff), sync = (int)(v & 0x1fff);
    if (sync != vsync_lines || tot < vtotal - 1 || tot > 2 * vtotal) {
        fprintf(stderr, "app: display lock: the display controller's frame (0x%08x) is not the mode's (%d lines, sync %d): off\n", v, vtotal, vsync_lines);
        return -1;
    }
    vop_orig = (v & ~(0x1fffu << 16)) | (uint32_t)vtotal << 16;
    return 0;
}
static void vop2_set_total(int total) { if (vop_reg && vop_orig) *vop_reg = (vop_orig & ~(0x1fffu << 16)) | ((uint32_t)total & 0x1fffu) << 16 | VOP2_IMD; }
static void vop2_restore(void) { if (vop_reg && vop_orig) *vop_reg = vop_orig; }
static const aa_frame_length_t vop2_frame_length = {vop2_open, vop2_take_mode, vop2_set_total, vop2_restore};
/* (The register holds the mode's vtotal and sync width for any mode, as the driver writes them: 0x02EE0005 at 720p
 * (750 lines, sync 5) read back on the box; 2560x1440 at 59.951 Hz would be 0x05C90005 (1481, CVT-RB sync 5);
 * 1080p 0x04650005. Nothing here is specific to one mode.) */

/* The screen's identity straight over DDC, and a forced re-read by the kernel. On this box the kernel kept a screen's
 * EDID and modes for an hour after the cable went to another one (the re-plug was missed): neither a restart of the
 * receiver (a forced probe through DRM) nor "detect" in sysfs refreshed it, a direct DDC read showed the new screen,
 * and only "off" then "detect" made the kernel read it. The DDC bus is the connector's (sysfs link "ddc" where the
 * kernel has it), else i2c-6, the one that answered on the box (i2ctransfer -y 6 w1@0x50 0 r256). */
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <time.h>
static int ddc_bus(const char *conn) {
    char p[128], l[256]; snprintf(p, sizeof p, "/sys/class/drm/%s/ddc", conn);
    const ssize_t n = readlink(p, l, sizeof l - 1);
    if (n > 0) { l[n] = 0; const char *b = strrchr(l, '/'); b = b ? b + 1 : l; if (!strncmp(b, "i2c-", 4)) return atoi(b + 4); }
    return 6;
}
static int vrx_sink_id(const char *conn, unsigned char id[10]) {
    char dev[32]; snprintf(dev, sizeof dev, "/dev/i2c-%d", ddc_bus(conn));
    const int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned char off = 0, b[18];
    struct i2c_msg m[2] = {{.addr = 0x50, .flags = 0, .len = 1, .buf = &off}, {.addr = 0x50, .flags = I2C_M_RD, .len = sizeof b, .buf = b}};
    struct i2c_rdwr_ioctl_data x = {m, 2};
    const int r = ioctl(fd, I2C_RDWR, &x);
    close(fd);
    static const unsigned char hdr[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
    if (r != 2 || memcmp(b, hdr, 8)) return -1;
    memcpy(id, b + 8, 10);
    return 0;
}
static int write_status(const char *conn, const char *what) {
    char p[128]; snprintf(p, sizeof p, "/sys/class/drm/%s/status", conn);
    const int fd = open(p, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t n = write(fd, what, strlen(what));
    close(fd);
    return n == (ssize_t)strlen(what) ? 0 : -1;
}
static int vrx_redetect(const char *conn) {
    const struct timespec t = {0, 300000000};
    if (write_status(conn, "off")) { perror("app: display: status off"); return -1; }
    nanosleep(&t, NULL);
    if (write_status(conn, "detect")) { perror("app: display: status detect"); return -1; }
    return 0;
}
static const aa_display_hooks_t vrx_display = {vrx_sink_id, vrx_redetect};

const aa_board_t aa_board = {
    .name = "Caddx Ascent VRX Pro",
    .key_adc_path = "/sys/bus/iio/devices/iio:device0/in_voltage6_raw", .key_adc_max = 1023, .key_adc_mv = 1800,
    .key_mv = {[AA_KEY_REC] = 390, [AA_KEY_UP] = 800, [AA_KEY_LEFT] = 1000, [AA_KEY_RIGHT] = 1200, [AA_KEY_OK] = 1400, [AA_KEY_DOWN] = 1600, [AA_KEY_ESC] = 1780},
    .key_window_mv = 79, .key_none_mv = 134,
    .drm_card = "/dev/dri/card0",
    .settings_path = "/etc/analogascention.conf",
    .dvr_path = "/media/dvr",
    .temp_path = "/sys/class/thermal/thermal_zone0/temp",
    .back_to_hd = "/usr/sbin/analogascention-ctl stop",
    .restart = "/usr/sbin/analogascention-ctl",
    .radio_image = "analogascention.img",
    .frame_length = &vop2_frame_length,
    .display = &vrx_display,
    .audio_dev = "/dev/snd/pcmC0D0p",                       /* card 0 "rockchip,hdmi" (card 1 is the RK809 codec) */
    /* AUTO stops at 1920x1080 (TV timings, 148.5 MHz): 2560x1440 at 241.5 MHz was unreliable on the tested monitor
       (no picture after one start, noise lines after another; 2026-11-30); the menu still offers it */
    .auto_max_w = 1920, .auto_max_h = 1080,
};
