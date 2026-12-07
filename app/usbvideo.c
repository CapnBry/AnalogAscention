// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// USB video (see usbvideo.h): the camera function added to the box's USB gadget by a guard process, and a thread
// that answers the host's camera requests and sends it the pictures.
//
// The gadget (Linux configfs, /sys/kernel/config/usb_gadget): fpvOS sets up one gadget with its network and serial
// functions in one configuration and binds it to the USB-C port's controller (DWC3, peripheral, high speed). A
// function can only join a gadget that is not bound, so adding the camera takes the gadget off the bus for a moment
// (the USB network drops and comes back: the host sees the device again, now with a camera too), and so does
// taking it out. The camera is function "uvc.aa", one frame size (UV_W x UV_H), two formats:
//   1. MJPEG, 59.94 / 50 (every field) or 29.97 / 25 pictures a second, from the box's hardware JPEG encoder (MPP;
//      only in a build with the codec, and only when the encoder opens: then it is the first format, the one hosts
//      take by default). ~40 - 120 kB a picture: a few MB/s.
//   2. uncompressed YUY2, 29.97 / 25 pictures a second (one field of two): 18.4 MB/s.
// Isochronous, 3 x 1024 bytes a microframe (24.5 MB/s; AA_UVC_MAXPACKET=1024 / 2048 for a host or hub that cannot
// take that; AA_UVC_BULK=1: a bulk endpoint instead, Rockchip's kernel only. DO NOT USE: on the box (2026-12-07) the
// host's probe requests then timed out and the whole gadget, network included, stayed off the bus afterwards). AA_UVC_MJPEG=0: YUY2 only.
//
// The host's requests: the kernel's function passes the class requests (the stream's probe and commit, the camera's
// controls) on to the program that has the camera open (UVC_EVENT_SETUP / UVC_EVENT_DATA), and asks it to start and
// stop the stream (UVC_EVENT_STREAMON / STREAMOFF, when the host picks the stream's bandwidth setting).
//
// The pictures: the picture thread offers every field (usbvideo_field); while a host streams, every field (MJPEG at
// the field rate) or one of every two (the same parity, so the picture does not bob) is copied into one of three
// slots (0.15 ms, as for the recorder); this thread scales the newest to UV_W x UV_H (and has it encoded) into a free
// buffer of the camera device and queues it; the kernel sends it from there. This thread runs in the idle scheduling
// class (only when a core has nothing else to do), like the recorder: the receiver always goes first.
#define _GNU_SOURCE
#include "usbvideo.h"
// (configfs paths are short; one cut off by snprintf would only fail to open. GCC cannot see that)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <net/if.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/usb/ch9.h>
#include <linux/usb/g_uvc.h>
#include <linux/usb/video.h>
#include <linux/videodev2.h>
#ifdef AA_DVR
#include <rk_mpi.h>
#endif

extern char **environ;

#define CFS "/sys/kernel/config/usb_gadget"
#define FN "uvc.aa"
#define YUYV_BYTES (UV_W * UV_H * 2)
#define NV12_BYTES (UV_W * UV_H * 3 / 2)
#define JPEG_MAX NV12_BYTES            // the largest JPEG picture taken (snow at quality 80 stays well below)
#define IV_60 166833                   // 100 ns units: 59.94 pictures a second
#define IV_50 200000
#define IV_30 333667
#define IV_25 400000
#define NBUF 3
#define SLOT_ROWS 288
#define GUARD_WAIT_S 15                // the guard puts the gadget back if the camera is not opened within this

static double mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static double cpu_s(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

// ---- the picture: a field to UV_W x UV_H ---------------------------------------------------------------------
// 720 -> 640 across (9 -> 8, linear; as the recorder's CPU fallback), then each output row interpolated between the
// two nearest field rows (its centre mapped onto the field's). YUY2: full range to limited (Y 16..235, Cb Cr
// 16..240), what hosts take uncompressed video for; NV12 (for the JPEG encoder): full range, as JPEG is.
static void squeeze_y(uint8_t *d, const uint8_t *s) {
    for (int x = 0; x < UV_W; x += 8, s += 9, d += 8) {
        d[0] = s[0]; d[1] = (uint8_t)((7 * s[1] + s[2] + 4) >> 3); d[2] = (uint8_t)((6 * s[2] + 2 * s[3] + 4) >> 3); d[3] = (uint8_t)((5 * s[3] + 3 * s[4] + 4) >> 3);
        d[4] = (uint8_t)((4 * s[4] + 4 * s[5] + 4) >> 3); d[5] = (uint8_t)((3 * s[5] + 5 * s[6] + 4) >> 3); d[6] = (uint8_t)((2 * s[6] + 6 * s[7] + 4) >> 3); d[7] = (uint8_t)((s[7] + 7 * s[8] + 4) >> 3);
    }
}
static void squeeze_c(uint8_t *d, const uint8_t *s) {                 // 360 -> 320 Cb,Cr pairs
    for (int x = 0; x < UV_W / 2; x += 8, s += 18, d += 16)
        for (int k = 0; k < 8; k++) { d[2 * k] = (uint8_t)(((8 - k) * s[2 * k] + k * s[2 * k + 2] + 4) >> 3); d[2 * k + 1] = (uint8_t)(((8 - k) * s[2 * k + 1] + k * s[2 * k + 3] + 4) >> 3); }
}
static void mirror_row(uint8_t *d, int n, int pair) {
    if (!pair) { for (int i = 0, j = n - 1; i < j; i++, j--) { const uint8_t t = d[i]; d[i] = d[j]; d[j] = t; } return; }
    for (int i = 0, j = n - 2; i < j; i += 2, j -= 2) { uint8_t t = d[i]; d[i] = d[j]; d[j] = t; t = d[i + 1]; d[i + 1] = d[j + 1]; d[j + 1] = t; }
}
// the field squeezed into tmp: rows of UV_W luma, then rows / 2 rows of UV_W / 2 Cb,Cr pairs
static void prep(uint8_t *tmp, const uint8_t *y, int yp, const uint8_t *c, int cp, int rows, int mir) {
    uint8_t *ty = tmp, *tc = tmp + (size_t)UV_W * (size_t)rows;
    for (int r = 0; r < rows; r++) { squeeze_y(ty + (size_t)r * UV_W, y + (size_t)r * (size_t)yp); if (mir) mirror_row(ty + (size_t)r * UV_W, UV_W, 0); }
    for (int k = 0; k < rows / 2; k++) { squeeze_c(tc + (size_t)k * UV_W, c + (size_t)k * (size_t)cp); if (mir) mirror_row(tc + (size_t)k * UV_W, UV_W, 1); }
}
// an output position (in 1/512 of an output row from the top: 2 R + 1 is row R's centre) -> the two field luma rows
// and the two chroma rows around it, and the weights (/256)
typedef struct { int r0, f, k0, g; } pos_t;
static pos_t place(int c512, int rows) {
    pos_t o; const int crows = rows / 2;
    int p = c512 * rows * 128 / UV_H - 128;                             // in field rows, 1/256
    if (p < 0) p = 0;
    o.r0 = p >> 8; o.f = p & 255;
    if (o.r0 >= rows - 1) { o.r0 = rows - 1; o.f = 0; }
    int q = (p - 128) / 2;                                              // chroma row k sits at field row 2k + 0.5
    if (q < 0) q = 0;
    o.k0 = q >> 8; o.g = q & 255;
    if (o.k0 >= crows - 1) { o.k0 = crows - 1; o.g = 0; }
    return o;
}
void usbvideo_convert(uint8_t *dst, int dp, const uint8_t *y, int yp, const uint8_t *c, int cp, int rows, int mir, int flp, uint8_t *tmp) {
    if (rows < 2) rows = 2;
    prep(tmp, y, yp, c, cp, rows, mir);
    const uint8_t *ty = tmp, *tc = tmp + (size_t)UV_W * (size_t)rows;
    for (int R = 0; R < UV_H; R++) {
        const int Rs = flp ? UV_H - 1 - R : R;
        const pos_t o = place(2 * Rs + 1, rows);
        const uint8_t *a = ty + (size_t)o.r0 * UV_W, *b = o.f ? a + UV_W : a;
        const uint8_t *ca = tc + (size_t)o.k0 * UV_W, *cb = o.g ? ca + UV_W : ca;
        const int f = o.f, f0 = 256 - f, g = o.g, g0 = 256 - g;
        uint8_t *d = dst + (size_t)R * (size_t)dp;
        for (int x = 0; x < UV_W; x++) {                               // Y0 Cb Y1 Cr: the squeezed chroma row is Cb,Cr pairs already
            const int lv = (a[x] * f0 + b[x] * f) >> 8, cv = (ca[x] * g0 + cb[x] * g) >> 8;
            d[2 * x] = (uint8_t)(((lv * 220 + 128) >> 8) + 16);
            d[2 * x + 1] = (uint8_t)(((cv * 224 + 128) >> 8) + 16);
        }
    }
}
void usbvideo_convert_nv12(uint8_t *dy, uint8_t *duv, int dp, const uint8_t *y, int yp, const uint8_t *c, int cp, int rows, int mir, int flp, uint8_t *tmp) {
    if (rows < 2) rows = 2;
    prep(tmp, y, yp, c, cp, rows, mir);
    const uint8_t *ty = tmp, *tc = tmp + (size_t)UV_W * (size_t)rows;
    for (int R = 0; R < UV_H; R++) {
        const pos_t o = place(2 * (flp ? UV_H - 1 - R : R) + 1, rows);
        const uint8_t *a = ty + (size_t)o.r0 * UV_W, *b = o.f ? a + UV_W : a;
        const int f = o.f, f0 = 256 - f;
        uint8_t *d = dy + (size_t)R * (size_t)dp;
        for (int x = 0; x < UV_W; x++) d[x] = (uint8_t)((a[x] * f0 + b[x] * f) >> 8);
    }
    for (int j = 0; j < UV_H / 2; j++) {                               // chroma row j: output rows 2j and 2j + 1, centre 2j + 1
        const int js = flp ? UV_H / 2 - 1 - j : j;
        const pos_t o = place(4 * js + 2, rows);
        const uint8_t *ca = tc + (size_t)o.k0 * UV_W, *cb = o.g ? ca + UV_W : ca;
        const int g = o.g, g0 = 256 - g;
        uint8_t *d = duv + (size_t)j * (size_t)dp;
        for (int x = 0; x < UV_W; x++) d[x] = (uint8_t)((ca[x] * g0 + cb[x] * g) >> 8);
    }
}

// ---- the hardware JPEG encoder (MPP) -----------------------------------------------------------------------------
typedef struct {
#ifdef AA_DVR
    MppCtx ctx; MppApi *mpi; MppBufferGroup grp; MppBuffer fb;
#endif
    int ok, quality;
} jenc_t;
#ifdef AA_DVR
static void jenc_close(jenc_t *j) {
    if (j->fb) mpp_buffer_put(j->fb);
    if (j->grp) mpp_buffer_group_put(j->grp);
    if (j->ctx) mpp_destroy(j->ctx);
    memset(j, 0, sizeof *j);
}
static int jenc_open(jenc_t *j) {
    memset(j, 0, sizeof *j);
    const char *e = getenv("AA_UVC_JPEG_Q"); j->quality = e && atoi(e) >= 10 && atoi(e) <= 99 ? atoi(e) : 85;
    if (mpp_create(&j->ctx, &j->mpi) || mpp_init(j->ctx, MPP_CTX_ENC, MPP_VIDEO_CodingMJPEG)) { jenc_close(j); return -1; }
    MppEncCfg cfg = NULL; mpp_enc_cfg_init(&cfg); j->mpi->control(j->ctx, MPP_ENC_GET_CFG, cfg);
    mpp_enc_cfg_set_s32(cfg, "prep:width", UV_W); mpp_enc_cfg_set_s32(cfg, "prep:height", UV_H);
    mpp_enc_cfg_set_s32(cfg, "prep:hor_stride", UV_W); mpp_enc_cfg_set_s32(cfg, "prep:ver_stride", UV_H);
    mpp_enc_cfg_set_s32(cfg, "prep:format", MPP_FMT_YUV420SP);
    mpp_enc_cfg_set_s32(cfg, "prep:range", MPP_FRAME_RANGE_JPEG);
    mpp_enc_cfg_set_s32(cfg, "rc:mode", MPP_ENC_RC_MODE_FIXQP);
    mpp_enc_cfg_set_s32(cfg, "codec:type", MPP_VIDEO_CodingMJPEG);
    mpp_enc_cfg_set_s32(cfg, "jpeg:q_factor", j->quality); mpp_enc_cfg_set_s32(cfg, "jpeg:qf_max", 99); mpp_enc_cfg_set_s32(cfg, "jpeg:qf_min", 1);
    const int r = j->mpi->control(j->ctx, MPP_ENC_SET_CFG, cfg);
    mpp_enc_cfg_deinit(cfg);
    if (r) { jenc_close(j); return -1; }
    if (mpp_buffer_group_get_internal(&j->grp, MPP_BUFFER_TYPE_DRM) || mpp_buffer_get(j->grp, &j->fb, NV12_BYTES)) { jenc_close(j); return -1; }
    j->ok = 1;
    return 0;
}
// a picture (NV12, UV_W x UV_H, in ordinary memory) to JPEG in out; its length, or -1. (The encoder's buffer is
// uncached: the picture is copied over in one go rather than made there.)
static int jenc_run(jenc_t *j, const uint8_t *nv12, uint8_t *out, size_t cap) {
    memcpy(mpp_buffer_get_ptr(j->fb), nv12, NV12_BYTES);
    MppFrame frame = NULL; mpp_frame_init(&frame);
    mpp_frame_set_width(frame, UV_W); mpp_frame_set_height(frame, UV_H); mpp_frame_set_hor_stride(frame, UV_W); mpp_frame_set_ver_stride(frame, UV_H);
    mpp_frame_set_fmt(frame, MPP_FMT_YUV420SP); mpp_frame_set_buffer(frame, j->fb); mpp_frame_set_eos(frame, 0);
    MppPacket pkt = NULL; int n = -1;
    if (j->mpi->encode_put_frame(j->ctx, frame) == MPP_OK && j->mpi->encode_get_packet(j->ctx, &pkt) == MPP_OK && pkt) {
        const size_t len = mpp_packet_get_length(pkt);
        if (len <= cap) { memcpy(out, mpp_packet_get_pos(pkt), len); n = (int)len; }
        mpp_packet_deinit(&pkt);
    }
    mpp_frame_deinit(&frame);
    return n;
}
#else
static void jenc_close(jenc_t *j) { memset(j, 0, sizeof *j); }
static int jenc_open(jenc_t *j) { memset(j, 0, sizeof *j); return -1; }
static int jenc_run(jenc_t *j, const uint8_t *nv12, uint8_t *out, size_t cap) { (void)j; (void)nv12; (void)out; (void)cap; return -1; }
#endif

// ---- configfs ----------------------------------------------------------------------------------------------------
static int wr(const char *path, const char *v) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    const ssize_t n = write(fd, v, strlen(v)); const int e = errno;
    close(fd); errno = e;
    return n == (ssize_t)strlen(v) ? 0 : -1;
}
static int rd(const char *path, char *b, size_t n) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { b[0] = 0; return -1; }
    const ssize_t k = read(fd, b, n - 1); close(fd);
    b[k > 0 ? k : 0] = 0;
    while (k > 0 && strlen(b) && (b[strlen(b) - 1] == '\n' || b[strlen(b) - 1] == ' ')) b[strlen(b) - 1] = 0;
    return k >= 0 ? 0 : -1;
}
static int isdir(const char *p) { struct stat s; return stat(p, &s) == 0 && S_ISDIR(s.st_mode); }
static void pj(char *d, size_t n, const char *a, const char *b) { snprintf(d, n, "%s/%s", a, b); }

// The gadget: the one that has the camera already, else the bound one, else the first. 0 = found.
static int find_gadget(char *g, size_t n) {
    DIR *d = opendir(CFS); if (!d) return -1;
    struct dirent *e; char best[3][512] = {"", "", ""}, p[1024], u[256];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char gp[512]; snprintf(gp, sizeof gp, CFS "/%s", e->d_name);
        if (!isdir(gp)) continue;
        snprintf(p, sizeof p, "%s/functions/" FN, gp);
        if (isdir(p) && !best[0][0]) snprintf(best[0], sizeof best[0], "%s", gp);
        snprintf(p, sizeof p, "%s/UDC", gp); rd(p, u, sizeof u);
        if (u[0] && !best[1][0]) snprintf(best[1], sizeof best[1], "%s", gp);
        if (!best[2][0]) snprintf(best[2], sizeof best[2], "%s", gp);
    }
    closedir(d);
    for (int i = 0; i < 3; i++) if (best[i][0]) { snprintf(g, n, "%s", best[i]); return 0; }
    return -1;
}
static int first_entry(const char *dir, char *out, size_t n) {
    DIR *d = opendir(dir); if (!d) return -1;
    struct dirent *e; int r = -1;
    while ((e = readdir(d)) != NULL) if (e->d_name[0] != '.') { snprintf(out, n, "%s", e->d_name); r = 0; break; }
    closedir(d); return r;
}
// the network functions' interfaces up again after a rebind (the address stays with the interface)
static void net_up(const char *g) {
    char fd_[1024], ifn[64]; pj(fd_, sizeof fd_, g, "functions");
    DIR *d = opendir(fd_); if (!d) return;
    const int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char p[1536]; snprintf(p, sizeof p, "%s/%s/ifname", fd_, e->d_name);
        if (rd(p, ifn, sizeof ifn) || !ifn[0] || ifn[0] == '(' || s < 0) continue;
        struct ifreq r; memset(&r, 0, sizeof r); snprintf(r.ifr_name, sizeof r.ifr_name, "%.15s", ifn);
        if (ioctl(s, SIOCGIFFLAGS, &r) == 0 && !(r.ifr_flags & IFF_UP)) { r.ifr_flags |= IFF_UP; ioctl(s, SIOCSIFFLAGS, &r); fprintf(stderr, "usbvideo: %s up again\n", ifn); }
    }
    if (s >= 0) close(s);
    closedir(d);
}
static int bind_udc(const char *g, const char *udc) {
    char p[1024], u[256]; pj(p, sizeof p, g, "UDC");
    if (udc && udc[0]) snprintf(u, sizeof u, "%s", udc);
    else if (first_entry("/sys/class/udc", u, sizeof u)) return -1;
    for (int i = 0; i < 20; i++) { if (wr(p, u) == 0) return 0; usleep(100000); }   // (the controller can be busy a moment)
    return -1;
}

// The camera out of the gadget (whatever part of it is there), the gadget bound again. 0 = done, 1 = none there.
static int uvc_remove(const char *g) {
    char p[1024], f[1024], udc[256], cfgs[1024];
    pj(p, sizeof p, g, "UDC"); rd(p, udc, sizeof udc);
    snprintf(f, sizeof f, "%s/functions/" FN, g);
    if (!isdir(f)) return 1;
    wr(p, "\n");                                                       // (unbound)
    pj(cfgs, sizeof cfgs, g, "configs");
    DIR *d = opendir(cfgs); struct dirent *e;
    if (d) { while ((e = readdir(d)) != NULL) if (e->d_name[0] != '.') { snprintf(p, sizeof p, "%s/%s/" FN, cfgs, e->d_name); unlink(p); } closedir(d); }
    static const char *const links[] = {"control/class/fs/h", "control/class/ss/h", "streaming/class/fs/h", "streaming/class/hs/h",
                                        "streaming/class/ss/h", "streaming/header/h/m", "streaming/header/h/u"};
    for (size_t i = 0; i < sizeof links / sizeof links[0]; i++) { snprintf(p, sizeof p, "%s/%s", f, links[i]); unlink(p); }
    static const char *const dirs[] = {"streaming/mjpeg/m/480p", "streaming/mjpeg/m", "streaming/uncompressed/u/480p", "streaming/uncompressed/u",
                                       "streaming/header/h", "control/header/h", ""};
    int bad = 0;
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        if (dirs[i][0]) snprintf(p, sizeof p, "%s/%s", f, dirs[i]); else snprintf(p, sizeof p, "%s", f);
        if (rmdir(p) && errno != ENOENT) { fprintf(stderr, "usbvideo: rmdir %s: %s\n", p, strerror(errno)); bad = 1; }
    }
    const int b = bind_udc(g, udc);
    net_up(g);
    fprintf(stderr, "usbvideo: camera taken out of %s%s%s\n", g, bad ? " (not all of it)" : "", b ? "; binding the gadget again FAILED" : ", gadget bound again");
    return b ? -1 : 0;
}

static int maxpacket(void) {
    const char *e = getenv("AA_UVC_MAXPACKET"); const int v = e ? atoi(e) : 3072;
    return v == 1024 || v == 2048 || v == 3072 ? v : 3072;
}
static int want_bulk(void) { const char *e = getenv("AA_UVC_BULK"); return e && atoi(e) > 0; }

static int uvc_add(const char *g, int mjpeg) {
    char p[1024], f[1024], udc[256], cfg[256], c[1536];
    pj(p, sizeof p, g, "UDC"); rd(p, udc, sizeof udc);
    { char cd[1024]; pj(cd, sizeof cd, g, "configs"); if (first_entry(cd, cfg, sizeof cfg)) { fprintf(stderr, "usbvideo: %s has no configuration\n", g); return -1; } }
    snprintf(f, sizeof f, "%s/functions/" FN, g);
    if (isdir(f)) uvc_remove(g);                                       // (a camera left over: afresh)
    pj(p, sizeof p, g, "UDC"); rd(p, udc, sizeof udc);
    if (udc[0]) wr(p, "\n");
#define W(rel, v) do { snprintf(p, sizeof p, "%s/%s", f, rel); if (wr(p, v)) { fprintf(stderr, "usbvideo: %s = %s: %s\n", p, v, strerror(errno)); goto fail; } } while (0)
#define WOPT(rel, v) do { snprintf(p, sizeof p, "%s/%s", f, rel); wr(p, v); } while (0)
#define MK(rel) do { snprintf(p, sizeof p, "%s/%s", f, rel); if (mkdir(p, 0755) && errno != EEXIST) { fprintf(stderr, "usbvideo: mkdir %s: %s\n", p, strerror(errno)); goto fail; } } while (0)
#define LN(to, at) do { snprintf(c, sizeof c, "%s/%s", f, to); snprintf(p, sizeof p, "%s/%s", f, at); if (symlink(c, p) && errno != EEXIST) { fprintf(stderr, "usbvideo: link %s: %s\n", p, strerror(errno)); goto fail; } } while (0)
    if (mkdir(f, 0755) && errno != EEXIST) { fprintf(stderr, "usbvideo: mkdir %s: %s (no UVC function in this kernel?)\n", f, strerror(errno)); bind_udc(g, udc); return -1; }
    {
        char v[32]; snprintf(v, sizeof v, "%d", want_bulk() ? 512 : maxpacket());
        WOPT("streaming_bulk", want_bulk() ? "1" : "0");
        W("streaming_maxpacket", v);
        W("streaming_interval", "1");
        WOPT("function_name", "AnalogAscention");
    }
    MK("control/header/h");
    LN("control/header/h", "control/class/fs/h");
    LN("control/header/h", "control/class/ss/h");
    char v[64];
    if (mjpeg) {
        MK("streaming/mjpeg/m");
        MK("streaming/mjpeg/m/480p");
        snprintf(v, sizeof v, "%d", UV_W); W("streaming/mjpeg/m/480p/wWidth", v);
        snprintf(v, sizeof v, "%d", UV_H); W("streaming/mjpeg/m/480p/wHeight", v);
        snprintf(v, sizeof v, "%d", JPEG_MAX); W("streaming/mjpeg/m/480p/dwMaxVideoFrameBufferSize", v);
        snprintf(v, sizeof v, "%d", 40000 * 8 * 25); W("streaming/mjpeg/m/480p/dwMinBitRate", v);
        snprintf(v, sizeof v, "%d", JPEG_MAX * 8 * 60); W("streaming/mjpeg/m/480p/dwMaxBitRate", v);
        snprintf(v, sizeof v, "%d", IV_60); W("streaming/mjpeg/m/480p/dwDefaultFrameInterval", v);
        snprintf(v, sizeof v, "%d\n%d\n%d\n%d\n", IV_60, IV_50, IV_30, IV_25); W("streaming/mjpeg/m/480p/dwFrameInterval", v);
    }
    MK("streaming/uncompressed/u");
    MK("streaming/uncompressed/u/480p");
    snprintf(v, sizeof v, "%d", UV_W); W("streaming/uncompressed/u/480p/wWidth", v);
    snprintf(v, sizeof v, "%d", UV_H); W("streaming/uncompressed/u/480p/wHeight", v);
    snprintf(v, sizeof v, "%d", YUYV_BYTES); W("streaming/uncompressed/u/480p/dwMaxVideoFrameBufferSize", v);
    snprintf(v, sizeof v, "%d", YUYV_BYTES * 8 * 25); W("streaming/uncompressed/u/480p/dwMinBitRate", v);
    snprintf(v, sizeof v, "%d", YUYV_BYTES * 8 * 30); W("streaming/uncompressed/u/480p/dwMaxBitRate", v);
    snprintf(v, sizeof v, "%d", IV_30); W("streaming/uncompressed/u/480p/dwDefaultFrameInterval", v);
    snprintf(v, sizeof v, "%d\n%d\n", IV_30, IV_25); W("streaming/uncompressed/u/480p/dwFrameInterval", v);
    MK("streaming/header/h");
    if (mjpeg) LN("streaming/mjpeg/m", "streaming/header/h/m");        // (the formats in this order: MJPEG is format 1)
    LN("streaming/uncompressed/u", "streaming/header/h/u");
    LN("streaming/header/h", "streaming/class/fs/h");
    LN("streaming/header/h", "streaming/class/hs/h");
    LN("streaming/header/h", "streaming/class/ss/h");
    snprintf(p, sizeof p, "%s/configs/%s/" FN, g, cfg);
    if (symlink(f, p) && errno != EEXIST) { fprintf(stderr, "usbvideo: link %s: %s\n", p, strerror(errno)); goto fail; }
    if (bind_udc(g, udc)) { fprintf(stderr, "usbvideo: binding the gadget with the camera failed: %s\n", strerror(errno)); goto fail; }
    net_up(g);
    fprintf(stderr, "usbvideo: camera added to %s (config %s, %s, %s %d)\n", g, cfg, mjpeg ? "MJPEG + YUY2" : "YUY2", want_bulk() ? "bulk" : "isochronous", want_bulk() ? 512 : maxpacket());
    return 0;
fail:
    uvc_remove(g);
    if (!isdir(f)) { pj(p, sizeof p, g, "UDC"); rd(p, c, sizeof c); if (!c[0]) bind_udc(g, udc); }
    return -1;
#undef W
#undef WOPT
#undef MK
#undef LN
}

static int lock_open(void) {
    int fd = open("/run/analogascention-usbvideo.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) fd = open("/tmp/analogascention-usbvideo.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd >= 0) flock(fd, LOCK_EX);
    return fd;
}
static void lock_close(int fd) { if (fd >= 0) { flock(fd, LOCK_UN); close(fd); } }

// ---- the guard ---------------------------------------------------------------------------------------------------
// fd 3: a socket to the receiver. Sends 'A' (camera added) or 'E' (could not), then waits: 'C' from the receiver
// (it has the camera open); the end of the socket (the receiver closed it or is gone) or no 'C' within GUARD_WAIT_S:
// the camera out again, the gadget as it was, 'R', exit.
int usbvideo_guard_main(int mjpeg) {
    signal(SIGINT, SIG_IGN); signal(SIGTERM, SIG_IGN); signal(SIGHUP, SIG_IGN); signal(SIGPIPE, SIG_IGN);
    { struct sched_param sp; memset(&sp, 0, sizeof sp); sched_setscheduler(0, SCHED_OTHER, &sp); }
#ifdef SYS_close_range
    if (syscall(SYS_close_range, 4U, ~0U, 0) != 0)
#endif
        for (int i = 4; i < 1024; i++) close(i);                      // (the receiver's files: the radio's included)
    const int s = 3;
    char g[512];
    int lk = lock_open();
    const int ok = find_gadget(g, sizeof g) == 0 && uvc_add(g, mjpeg) == 0;
    lock_close(lk);
    if (!ok) { fprintf(stderr, "usbvideo: no camera: %s\n", isdir(CFS) ? "the gadget could not take it" : "no USB gadget (configfs)"); send(s, "E", 1, MSG_NOSIGNAL); return 1; }
    send(s, "A", 1, MSG_NOSIGNAL);
    int connected = 0; const double t0 = mono();
    for (;;) {
        struct pollfd pf = {s, POLLIN, 0};
        const int r = poll(&pf, 1, connected ? -1 : 500);
        if (r < 0 && errno == EINTR) continue;
        if (r == 0) {
            if (mono() - t0 > GUARD_WAIT_S) { fprintf(stderr, "usbvideo: the camera was not opened within %d s: putting the gadget back\n", GUARD_WAIT_S); break; }
            continue;
        }
        char ch; const ssize_t n = recv(s, &ch, 1, 0);
        if (n <= 0) break;                                             // the receiver is done (or gone)
        if (ch == 'C') connected = 1;
    }
    lk = lock_open();
    const int r = find_gadget(g, sizeof g) == 0 ? uvc_remove(g) : -1;
    lock_close(lk);
    send(s, r >= 0 ? "R" : "F", 1, MSG_NOSIGNAL);
    return r >= 0 ? 0 : 1;
}

int usbvideo_off_main(void) {
    char g[512];
    const int lk = lock_open();
    int r = 1;
    if (find_gadget(g, sizeof g) == 0) r = uvc_remove(g);
    lock_close(lk);
    if (r == 1) fprintf(stderr, "usbvideo: no camera in the gadget\n");
    return r < 0 ? 1 : 0;
}

// ---- the receiver's side -----------------------------------------------------------------------------------------
static struct {
    pthread_mutex_t m;
    int th_on;                         // the thread exists (detached)
    volatile int want, state, mirror, flip, streaming, every;
    uint8_t *slot[3]; int rows[3]; int ready, busy; unsigned skip;
    int efd;
    unsigned long long frames, staged, bytes; double conv_s;
} uv = {.m = PTHREAD_MUTEX_INITIALIZER, .ready = -1, .busy = -1, .efd = -1, .every = 2};

void usbvideo_view(int mirror, int flip) { uv.mirror = mirror != 0; uv.flip = flip != 0; }
int  usbvideo_state(void) { return uv.state; }
void usbvideo_stats(unsigned long long *frames, unsigned long long *skipped, double *conv_ms) {
    if (frames) *frames = uv.frames;
    if (skipped) *skipped = uv.staged > uv.frames ? uv.staged - uv.frames : 0;
    if (conv_ms) *conv_ms = uv.frames ? uv.conv_s * 1000.0 / (double)uv.frames : 0;
}

void usbvideo_field(const uint8_t *luma, int lp, const uint8_t *chroma, int cp, int rows, int odd) {
    if (!uv.streaming) return;
    uv.skip++;
    if (uv.every > 1 && !(uv.skip >= 3 || (odd && uv.skip >= 2))) return;   // one field of two, the odd ones (any, if parity is stuck)
    uv.skip = 0;
    if (rows > SLOT_ROWS) rows = SLOT_ROWS;
    rows &= ~1;
    pthread_mutex_lock(&uv.m);
    int s = 0; while (s == uv.ready || s == uv.busy) s++;              // (three slots: one is always free)
    pthread_mutex_unlock(&uv.m);
    uint8_t *y = uv.slot[s], *c = y + 720 * SLOT_ROWS;
    for (int r = 0; r < rows; r++) memcpy(y + r * 720, luma + (size_t)r * (size_t)lp, 720);
    for (int r = 0; r < rows / 2; r++) memcpy(c + r * 720, chroma + (size_t)(2 * r) * (size_t)cp, 720);
    pthread_mutex_lock(&uv.m);
    uv.rows[s] = rows; uv.ready = s; uv.staged++;
    pthread_mutex_unlock(&uv.m);
    const uint64_t one = 1; if (write(uv.efd, &one, 8) < 0) { /* (a full counter: the thread is behind; it takes the newest anyway) */ }
}

typedef struct {
    int fd, ctl_if, str_if, bcd;
    int fi_m, fi_u;                    // the formats' indexes (0: not offered)
    struct uvc_streaming_control probe, commit;
    int pending;                       // the control whose SET_CUR data comes next: 1 probe, 2 commit, 3 another
    void *buf[NBUF]; size_t blen[NBUF]; int queued[NBUF], nbuf;
    int jpeg;                          // the stream is MJPEG
    unsigned brightness;
    uint8_t *tmp, *nv12;
    jenc_t je;
    double t_log; unsigned long long f_log, b_log;
} cam_t;

static int ctrl_len(const cam_t *k) { return k->bcd >= 0x0110 ? 34 : 26; }
static int is_jpeg(const cam_t *k, int fi) { return k->fi_m && fi == k->fi_m; }
// a stream control for format fi (an unknown one: the first) and the offered interval nearest iv
static void fill_ctrl(const cam_t *k, struct uvc_streaming_control *c, int fi, uint32_t iv) {
    if (fi != k->fi_m && fi != k->fi_u) fi = k->fi_m ? k->fi_m : k->fi_u;
    const int j = is_jpeg(k, fi);
    static const uint32_t ivs[4] = {IV_60, IV_50, IV_30, IV_25};
    uint32_t best = j ? IV_60 : IV_30;
    if (iv) { uint32_t bd = ~0u; for (int i = j ? 0 : 2; i < 4; i++) { const uint32_t d = iv > ivs[i] ? iv - ivs[i] : ivs[i] - iv; if (d < bd) { bd = d; best = ivs[i]; } } }
    memset(c, 0, sizeof *c);
    c->bmHint = 1; c->bFormatIndex = (uint8_t)fi; c->bFrameIndex = 1;
    c->dwFrameInterval = best;
    c->dwMaxVideoFrameSize = j ? JPEG_MAX : YUYV_BYTES;
    c->dwMaxPayloadTransferSize = want_bulk() ? c->dwMaxVideoFrameSize : (uint32_t)maxpacket();
    c->bmFramingInfo = 3; c->bPreferedVersion = 1; c->bMinVersion = 1; c->bMaxVersion = 1;
}

// host: the host asked (STREAMOFF event, a new STREAMON): the kernel waits for VIDIOC_STREAMOFF to finish its
// request. Otherwise (the setting going OFF) the buffers are only unmapped: closing the device stops the stream
// (a STREAMOFF nobody asked for makes the kernel warn, composite.c usb_composite_setup_continue).
static void stream_stop_(cam_t *k, int host) {
    if (!uv.streaming && !k->nbuf) return;
    uv.streaming = 0;
    int t = V4L2_BUF_TYPE_VIDEO_OUTPUT; if (host) ioctl(k->fd, VIDIOC_STREAMOFF, &t);
    for (int i = 0; i < k->nbuf; i++) if (k->buf[i]) munmap(k->buf[i], k->blen[i]);
    struct v4l2_requestbuffers rb; memset(&rb, 0, sizeof rb); rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT; rb.memory = V4L2_MEMORY_MMAP; rb.count = 0;
    if (host) ioctl(k->fd, VIDIOC_REQBUFS, &rb);
    k->nbuf = 0;
    fprintf(stderr, "usbvideo: stream stopped (%llu pictures sent)\n", uv.frames);
}
static int stream_start(cam_t *k) {
    if (uv.streaming) stream_stop_(k, 1);
    k->jpeg = is_jpeg(k, k->commit.bFormatIndex) && k->je.ok;
    if (is_jpeg(k, k->commit.bFormatIndex) && !k->je.ok) fprintf(stderr, "usbvideo: MJPEG asked but no encoder: YUY2 pictures (the host will not show them)\n");
    struct v4l2_format fm; memset(&fm, 0, sizeof fm);
    fm.type = V4L2_BUF_TYPE_VIDEO_OUTPUT; fm.fmt.pix.width = UV_W; fm.fmt.pix.height = UV_H;
    fm.fmt.pix.pixelformat = k->jpeg ? V4L2_PIX_FMT_MJPEG : V4L2_PIX_FMT_YUYV;
    fm.fmt.pix.field = V4L2_FIELD_NONE; fm.fmt.pix.bytesperline = k->jpeg ? 0 : UV_W * 2; fm.fmt.pix.sizeimage = k->jpeg ? JPEG_MAX : YUYV_BYTES;
    if (ioctl(k->fd, VIDIOC_S_FMT, &fm)) fprintf(stderr, "usbvideo: S_FMT: %s\n", strerror(errno));
    struct v4l2_requestbuffers rb; memset(&rb, 0, sizeof rb); rb.type = V4L2_BUF_TYPE_VIDEO_OUTPUT; rb.memory = V4L2_MEMORY_MMAP; rb.count = NBUF;
    // (REQBUFS: this kernel returns the buffer count, > 0, on success)
    if (ioctl(k->fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 1) { fprintf(stderr, "usbvideo: REQBUFS: %s\n", strerror(errno)); return -1; }
    k->nbuf = (int)(rb.count > NBUF ? NBUF : rb.count);
    for (int i = 0; i < k->nbuf; i++) {
        struct v4l2_buffer b; memset(&b, 0, sizeof b); b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT; b.memory = V4L2_MEMORY_MMAP; b.index = (unsigned)i;
        k->buf[i] = NULL; k->queued[i] = 0;
        if (ioctl(k->fd, VIDIOC_QUERYBUF, &b)) { fprintf(stderr, "usbvideo: QUERYBUF: %s\n", strerror(errno)); k->nbuf = i; return -1; }
        k->blen[i] = b.length;
        k->buf[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, b.m.offset);
        if (k->buf[i] == MAP_FAILED) { k->buf[i] = NULL; fprintf(stderr, "usbvideo: mmap: %s\n", strerror(errno)); k->nbuf = i; return -1; }
    }
    int t = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (ioctl(k->fd, VIDIOC_STREAMON, &t)) { fprintf(stderr, "usbvideo: STREAMON: %s\n", strerror(errno)); return -1; }
    const uint32_t iv = k->commit.dwFrameInterval ? k->commit.dwFrameInterval : IV_30;
    uv.every = iv < (IV_50 + IV_30) / 2 ? 1 : 2;
    pthread_mutex_lock(&uv.m); uv.ready = -1; pthread_mutex_unlock(&uv.m);
    uv.streaming = 1; k->t_log = mono(); k->f_log = uv.frames; k->b_log = uv.bytes;
    fprintf(stderr, "usbvideo: streaming %dx%d %s, %s (host asked %.2f pictures a second)\n", UV_W, UV_H, k->jpeg ? "MJPEG" : "YUY2",
            uv.every == 1 ? "every field" : "one field of two", 1e7 / (double)iv);
    return 0;
}

static void send_resp(cam_t *k, struct uvc_request_data *r) { if (ioctl(k->fd, UVCIOC_SEND_RESPONSE, r)) fprintf(stderr, "usbvideo: response: %s\n", strerror(errno)); }
static void put_le(uint8_t *d, unsigned v, int n) { for (int i = 0; i < n; i++) d[i] = (uint8_t)(v >> (8 * i)); }

static void on_setup(cam_t *k, const struct usb_ctrlrequest *rq) {
    struct uvc_request_data r; memset(&r, 0, sizeof r); r.length = -EL2HLT;   // (a stall unless answered)
    const int wl = rq->wLength > sizeof r.data ? (int)sizeof r.data : rq->wLength;
    const int intf = rq->wIndex & 0xff, ent = rq->wIndex >> 8, cs = rq->wValue >> 8, req = rq->bRequest;
    k->pending = 0;
    if ((rq->bRequestType & USB_TYPE_MASK) != USB_TYPE_CLASS) { send_resp(k, &r); return; }
    if (intf == k->str_if && (cs == UVC_VS_PROBE_CONTROL || cs == UVC_VS_COMMIT_CONTROL)) {
        struct uvc_streaming_control c; const int len = ctrl_len(k) < wl ? ctrl_len(k) : wl;
        const int fi = k->probe.bFormatIndex;
        switch (req) {
        case UVC_SET_CUR: k->pending = cs == UVC_VS_PROBE_CONTROL ? 1 : 2; r.length = len; break;
        case UVC_GET_CUR: memcpy(r.data, cs == UVC_VS_PROBE_CONTROL ? &k->probe : &k->commit, (size_t)len); r.length = len; break;
        case UVC_GET_MIN: case UVC_GET_DEF: fill_ctrl(k, &c, fi, 0); memcpy(r.data, &c, (size_t)len); r.length = len; break;
        case UVC_GET_MAX: fill_ctrl(k, &c, fi, IV_25); memcpy(r.data, &c, (size_t)len); r.length = len; break;
        case UVC_GET_RES: memset(r.data, 0, (size_t)len); r.length = len; break;
        case UVC_GET_LEN: put_le(r.data, (unsigned)ctrl_len(k), 2); r.length = 2; break;
        case UVC_GET_INFO: r.data[0] = 3; r.length = 1; break;
        }
    } else if (intf == k->ctl_if) {
        if (ent == 0 && cs == 2) {                                     // VC_REQUEST_ERROR_CODE_CONTROL: no error
            if (req == UVC_GET_CUR) { r.data[0] = 0; r.length = 1; } else if (req == UVC_GET_INFO) { r.data[0] = 1; r.length = 1; }
        } else if (ent == 2 && cs == 2) {                              // the processing unit's brightness (advertised by default)
            switch (req) {
            case UVC_SET_CUR: k->pending = 3; r.length = 2; break;
            case UVC_GET_CUR: put_le(r.data, k->brightness, 2); r.length = 2; break;
            case UVC_GET_MIN: put_le(r.data, 0, 2); r.length = 2; break;
            case UVC_GET_MAX: put_le(r.data, 255, 2); r.length = 2; break;
            case UVC_GET_RES: put_le(r.data, 1, 2); r.length = 2; break;
            case UVC_GET_DEF: put_le(r.data, 128, 2); r.length = 2; break;
            case UVC_GET_LEN: put_le(r.data, 2, 2); r.length = 2; break;
            case UVC_GET_INFO: r.data[0] = 3; r.length = 1; break;
            }
        } else if (ent == 1 && cs == 2) {                              // the camera terminal's exposure mode (advertised by default): auto
            switch (req) {
            case UVC_SET_CUR: k->pending = 3; r.length = 1; break;
            case UVC_GET_CUR: case UVC_GET_DEF: case UVC_GET_RES: r.data[0] = 2; r.length = 1; break;
            case UVC_GET_LEN: put_le(r.data, 1, 2); r.length = 2; break;
            case UVC_GET_INFO: r.data[0] = 3; r.length = 1; break;
            }
        }
    }
    if (r.length > wl) r.length = wl;
    send_resp(k, &r);
}
static void on_data(cam_t *k, const struct uvc_request_data *d) {
    if (k->pending == 1 || k->pending == 2) {
        struct uvc_streaming_control c; memset(&c, 0, sizeof c);
        memcpy(&c, d->data, d->length > 0 && (size_t)d->length < sizeof c ? (size_t)d->length : sizeof c);
        struct uvc_streaming_control *t = k->pending == 1 ? &k->probe : &k->commit;
        fill_ctrl(k, t, c.bFormatIndex, c.dwFrameInterval);
        if (k->pending == 2) {
            fprintf(stderr, "usbvideo: host committed format %d (%s) interval %u\n", t->bFormatIndex, is_jpeg(k, t->bFormatIndex) ? "MJPEG" : "YUY2", (unsigned)t->dwFrameInterval);
            if (want_bulk() && !uv.streaming) stream_start(k);         // (bulk: no bandwidth setting to wait for)
        }
    } else if (k->pending == 3 && d->length >= 1) k->brightness = d->data[0] | (d->length > 1 ? d->data[1] << 8 : 0);
    k->pending = 0;
}

static void handle_events(cam_t *k) {
    struct v4l2_event ev;
    while (ioctl(k->fd, VIDIOC_DQEVENT, &ev) == 0) {
        struct uvc_event *ue = (void *)&ev.u.data;
        switch (ev.type) {
        case UVC_EVENT_CONNECT: fprintf(stderr, "usbvideo: host connected (speed %d)\n", (int)ue->speed); break;
        case UVC_EVENT_DISCONNECT: fprintf(stderr, "usbvideo: host gone\n"); stream_stop_(k, 1); break;
        case UVC_EVENT_SETUP: on_setup(k, &ue->req); break;
        case UVC_EVENT_DATA: on_data(k, &ue->data); break;
        case UVC_EVENT_STREAMON: if (stream_start(k)) { stream_stop_(k, 1); } break;
        case UVC_EVENT_STREAMOFF: stream_stop_(k, 1); break;
        default: break;
        }
    }
}

static void send_picture(cam_t *k) {
    int i = 0; while (i < k->nbuf && k->queued[i]) i++;
    if (i >= k->nbuf) return;                                          // (all with the kernel: the next field then)
    pthread_mutex_lock(&uv.m);
    const int s = uv.ready; uv.ready = -1; uv.busy = s;
    pthread_mutex_unlock(&uv.m);
    if (s < 0) return;
    const double c0 = cpu_s();
    const uint8_t *fy = uv.slot[s], *fc = uv.slot[s] + 720 * SLOT_ROWS;
    int n = YUYV_BYTES;
    if (k->jpeg) {
        usbvideo_convert_nv12(k->nv12, k->nv12 + UV_W * UV_H, UV_W, fy, 720, fc, 720, uv.rows[s], uv.mirror, uv.flip, k->tmp);
        pthread_mutex_lock(&uv.m); uv.busy = -1; pthread_mutex_unlock(&uv.m);
        n = jenc_run(&k->je, k->nv12, k->buf[i], k->blen[i]);
        if (n <= 0) { static int said; if (!said++) fprintf(stderr, "usbvideo: the JPEG encoder gave nothing\n"); return; }
    } else {
        usbvideo_convert(k->buf[i], UV_W * 2, fy, 720, fc, 720, uv.rows[s], uv.mirror, uv.flip, k->tmp);
        pthread_mutex_lock(&uv.m); uv.busy = -1; pthread_mutex_unlock(&uv.m);
    }
    struct v4l2_buffer b; memset(&b, 0, sizeof b);
    b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT; b.memory = V4L2_MEMORY_MMAP; b.index = (unsigned)i; b.bytesused = (unsigned)n; b.field = V4L2_FIELD_NONE;
    if (ioctl(k->fd, VIDIOC_QBUF, &b)) { fprintf(stderr, "usbvideo: QBUF: %s\n", strerror(errno)); return; }
    k->queued[i] = 1; uv.frames++; uv.bytes += (unsigned)n; uv.conv_s += cpu_s() - c0;
    const double t = mono();
    if (t - k->t_log >= 10) {
        const double fr = (double)(uv.frames - k->f_log);
        fprintf(stderr, "usbvideo: %.1f pictures a second (%s, %.0f kB each), %.2f ms CPU a picture, %llu fields not sent\n", fr / (t - k->t_log), k->jpeg ? "MJPEG" : "YUY2",
                fr > 0 ? (double)(uv.bytes - k->b_log) / fr / 1000.0 : 0.0, uv.frames ? uv.conv_s * 1000.0 / (double)uv.frames : 0.0, uv.staged > uv.frames ? uv.staged - uv.frames : 0ULL);
        k->t_log = t; k->f_log = uv.frames; k->b_log = uv.bytes;
    }
}
static void reclaim(cam_t *k) {
    struct v4l2_buffer b;
    for (;;) {
        memset(&b, 0, sizeof b); b.type = V4L2_BUF_TYPE_VIDEO_OUTPUT; b.memory = V4L2_MEMORY_MMAP;
        if (ioctl(k->fd, VIDIOC_DQBUF, &b)) break;
        if (b.index < (unsigned)k->nbuf) k->queued[b.index] = 0;
    }
}

static int open_camera(void) {
    for (int i = 0; i < 64; i++) {
        char p[32]; snprintf(p, sizeof p, "/dev/video%d", i);
        const int fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        struct v4l2_capability cap; memset(&cap, 0, sizeof cap);
        if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0 && !strcmp((const char *)cap.driver, "g_uvc")) { fprintf(stderr, "usbvideo: camera device %s\n", p); return fd; }
        close(fd);
    }
    return -1;
}

static int spawn_guard(int *sock, pid_t *pid, int mjpeg) {
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv)) return -1;
    const int hi = fcntl(sv[1], F_DUPFD_CLOEXEC, 10); close(sv[1]);
    if (hi < 0) { close(sv[0]); return -1; }
    posix_spawn_file_actions_t fa; posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, hi, 3);
    posix_spawnattr_t at; posix_spawnattr_init(&at);
    sigset_t none; sigemptyset(&none); posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK);
    char a0[] = "analogascention-usbvideo", a1[] = "--usbvideo-guard", a2[] = "mjpeg";   // (not the receiver's name: the mode switch's stop leaves it alone)
    char *argv[] = {a0, a1, mjpeg ? a2 : NULL, NULL};
    const int r = posix_spawn(pid, "/proc/self/exe", &fa, &at, argv, environ);
    posix_spawn_file_actions_destroy(&fa); posix_spawnattr_destroy(&at);
    close(hi);
    if (r) { close(sv[0]); errno = r; return -1; }
    *sock = sv[0];
    return 0;
}
static int wait_byte(int s, double secs) {
    struct pollfd pf = {s, POLLIN, 0};
    const double t0 = mono();
    for (;;) {
        const int left = (int)((secs - (mono() - t0)) * 1000);
        if (left <= 0) return 0;
        const int r = poll(&pf, 1, left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        char ch; const ssize_t n = recv(s, &ch, 1, 0);
        return n == 1 ? ch : -1;
    }
}

// One session: the guard adds the camera; the camera served until the setting goes OFF; out again.
static int session(void) {
    int sock = -1; pid_t pid = -1; int ret = -1;
    cam_t k; memset(&k, 0, sizeof k); k.fd = -1; k.brightness = 128; k.bcd = 0x0100;
    uv.state = 1;
    {   // MJPEG only with an encoder that opens (else the host would get a format nobody fills)
        const char *e = getenv("AA_UVC_MJPEG");
        if (!(e && atoi(e) == 0)) {
            if (jenc_open(&k.je) == 0) fprintf(stderr, "usbvideo: JPEG encoder ready (quality %d)\n", k.je.quality);
            else fprintf(stderr, "usbvideo: no JPEG encoder: YUY2 only\n");
        }
    }
    k.fi_m = k.je.ok ? 1 : 0; k.fi_u = k.je.ok ? 2 : 1;
    if (spawn_guard(&sock, &pid, k.je.ok)) { fprintf(stderr, "usbvideo: could not start the guard: %s\n", strerror(errno)); jenc_close(&k.je); return -1; }
    const int a = wait_byte(sock, 20);
    if (a != 'A') { fprintf(stderr, "usbvideo: the camera could not be added (%c)\n", a > 0 ? a : '-'); goto out; }
    char g[512], p[1024], v[32];
    if (find_gadget(g, sizeof g) == 0) {
        snprintf(p, sizeof p, "%s/functions/" FN "/control/bInterfaceNumber", g); rd(p, v, sizeof v); k.ctl_if = (int)strtol(v, NULL, 0);
        snprintf(p, sizeof p, "%s/functions/" FN "/streaming/bInterfaceNumber", g); rd(p, v, sizeof v); k.str_if = (int)strtol(v, NULL, 0);
        snprintf(p, sizeof p, "%s/functions/" FN "/control/header/h/bcdUVC", g); if (rd(p, v, sizeof v) == 0 && v[0]) k.bcd = (int)strtol(v, NULL, 0);
    }
    for (int i = 0; i < 30 && k.fd < 0; i++) { k.fd = open_camera(); if (k.fd < 0) usleep(100000); }
    if (k.fd < 0) { fprintf(stderr, "usbvideo: no camera device (g_uvc) appeared\n"); goto out; }
    static const unsigned evs[] = {UVC_EVENT_CONNECT, UVC_EVENT_DISCONNECT, UVC_EVENT_STREAMON, UVC_EVENT_STREAMOFF, UVC_EVENT_DATA, UVC_EVENT_SETUP};
    for (size_t i = 0; i < sizeof evs / sizeof evs[0]; i++) {         // (SETUP last: that one puts the gadget on the bus)
        struct v4l2_event_subscription sub; memset(&sub, 0, sizeof sub); sub.type = evs[i];
        if (ioctl(k.fd, VIDIOC_SUBSCRIBE_EVENT, &sub)) { fprintf(stderr, "usbvideo: events: %s\n", strerror(errno)); goto out; }
    }
    send(sock, "C", 1, MSG_NOSIGNAL);
    fill_ctrl(&k, &k.probe, 0, 0); k.commit = k.probe;
    k.tmp = malloc((size_t)UV_W * 2 * (SLOT_ROWS + 2)); k.nv12 = malloc(NV12_BYTES);
    if (!k.tmp || !k.nv12) goto out;
    fprintf(stderr, "usbvideo: camera ready (interfaces %d, %d; UVC %x.%02x)\n", k.ctl_if, k.str_if, k.bcd >> 8, k.bcd & 0xff);
    uv.state = 2; ret = 0;
    {   // the idle class from here on (the guard was started at normal priority: it must be able to put the gadget back)
        const char *e = getenv("AA_UVC_SCHED");
        if (!(e && !strcmp(e, "normal"))) { struct sched_param sp; memset(&sp, 0, sizeof sp); pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp); }
    }
    int guard_alive = 1;
    while (uv.want) {
        fd_set rs, ws, xs; FD_ZERO(&rs); FD_ZERO(&ws); FD_ZERO(&xs);
        FD_SET(k.fd, &xs); FD_SET(uv.efd, &rs); if (guard_alive) FD_SET(sock, &rs);
        int anyq = 0; for (int i = 0; i < k.nbuf; i++) anyq |= k.queued[i];
        if (uv.streaming && anyq) FD_SET(k.fd, &ws);
        int mx = k.fd > uv.efd ? k.fd : uv.efd; if (sock > mx) mx = sock;
        struct timeval tv = {0, 200000};
        const int r = select(mx + 1, &rs, &ws, &xs, &tv);
        if (r < 0) { if (errno == EINTR) continue; fprintf(stderr, "usbvideo: select: %s\n", strerror(errno)); ret = -1; break; }
        if (FD_ISSET(k.fd, &xs)) handle_events(&k);
        if (FD_ISSET(k.fd, &ws)) reclaim(&k);
        if (guard_alive && FD_ISSET(sock, &rs)) { char ch; if (recv(sock, &ch, 1, MSG_DONTWAIT) == 0) { guard_alive = 0; fprintf(stderr, "usbvideo: the guard ended early: the camera is taken out here at the end\n"); } }
        if (FD_ISSET(uv.efd, &rs)) { uint64_t n; if (read(uv.efd, &n, 8) < 0) { /* (nothing) */ } }
        uv.state = uv.streaming ? 3 : 2;
        if (uv.streaming) { reclaim(&k); send_picture(&k); }
    }
    {   // back to normal priority for the teardown (it takes the gadget off the bus: done promptly)
        struct sched_param sp; memset(&sp, 0, sizeof sp); pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
    }
    if (!guard_alive) {
        stream_stop_(&k, 0); close(k.fd); k.fd = -1;
        const int lk = lock_open(); char gg[512]; if (find_gadget(gg, sizeof gg) == 0) uvc_remove(gg); lock_close(lk);
    }
out:
    stream_stop_(&k, 0);
    if (k.fd >= 0) close(k.fd);                                        // (the gadget goes off the bus here: the guard puts it back)
    free(k.tmp); free(k.nv12);
    jenc_close(&k.je);
    if (sock >= 0) {
        shutdown(sock, SHUT_WR);
        const int b = wait_byte(sock, 6);
        if (b != 'R' && b != -1) fprintf(stderr, "usbvideo: the guard did not report the gadget back (%c)\n", b > 0 ? b : '-');
        close(sock);
    }
    if (pid > 0) for (int i = 0; i < 20 && waitpid(pid, NULL, WNOHANG) == 0; i++) usleep(50000);
    uv.streaming = 0;
    uv.state = ret < 0 ? -1 : 0;
    fprintf(stderr, "usbvideo: camera off\n");
    return ret;
}

static void *uv_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "usbvideo");
    for (;;) {
        pthread_mutex_lock(&uv.m);
        if (!uv.want) { uv.th_on = 0; pthread_mutex_unlock(&uv.m); break; }
        pthread_mutex_unlock(&uv.m);
        if (session() < 0) {                                           // (failed: not tried again until the setting is set again)
            pthread_mutex_lock(&uv.m); uv.th_on = 0; uv.want = 0; uv.state = -1; pthread_mutex_unlock(&uv.m);
            break;
        }
    }
    return NULL;
}

void usbvideo_set(int on) {
    static int was = -1;
    if (on != was && (on || was >= 0)) fprintf(stderr, "usbvideo: %s\n", on ? "on" : "off (taking the camera out)");
    if (on == was && (!on || uv.th_on)) return;
    was = on;
    pthread_mutex_lock(&uv.m);
    if (on && !uv.slot[0]) {
        for (int i = 0; i < 3; i++) uv.slot[i] = malloc((size_t)720 * SLOT_ROWS * 3 / 2);
        uv.efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (!uv.slot[0] || !uv.slot[1] || !uv.slot[2] || uv.efd < 0) { pthread_mutex_unlock(&uv.m); fprintf(stderr, "usbvideo: no memory\n"); uv.state = -1; return; }
    }
    uv.want = on != 0;
    if (on && !uv.th_on) {
        pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &a, uv_thread, NULL) == 0) uv.th_on = 1;
        pthread_attr_destroy(&a);
    }
    pthread_mutex_unlock(&uv.m);
    if (!on && uv.efd >= 0) { const uint64_t one = 1; if (write(uv.efd, &one, 8) < 0) { /* (it looks at the setting every 0.2 s anyway) */ } }
}

void usbvideo_finish(void) {
    if (!uv.th_on) return;
    usbvideo_set(0);
    for (int i = 0; i < 80 && uv.th_on; i++) usleep(100000);
}

// "analogascention --usbvideo-test SECONDS [pal]": the camera with a test picture (colour bars, a box moving across,
// fields at 59.94 or 50 a second) and no receiver, for trying the USB side on its own (HD may go on running).
int usbvideo_test_main(int secs, int pal) {
    const int rows = pal ? 286 : 240; const double per = pal ? 0.02 : 1.001 / 60;
    uint8_t *y = malloc((size_t)720 * 288), *c = malloc((size_t)720 * 288);
    if (!y || !c) return 1;
    static const uint8_t bars[8][3] = {{255, 128, 128}, {226, 0, 149}, {179, 170, 0}, {150, 44, 21}, {105, 212, 235}, {76, 85, 255}, {29, 255, 107}, {0, 128, 128}};
    usbvideo_set(1);
    const double t0 = mono(); double next = t0; unsigned long long n = 0;
    while (mono() - t0 < secs && uv.state != -1) {
        for (int r = 0; r < rows; r++) for (int x = 0; x < 720; x++) {
            const int b = x * 8 / 720; y[r * 720 + x] = r < rows * 2 / 3 ? bars[b][0] : (uint8_t)(x * 255 / 719);
        }
        for (int r = 0; r < rows; r++) for (int x = 0; x < 720; x += 2) {
            const int b = x * 8 / 720; c[r * 720 + x] = r < rows * 2 / 3 ? bars[b][1] : 128; c[r * 720 + x + 1] = r < rows * 2 / 3 ? bars[b][2] : 128;
        }
        const int bx = (int)(n * 4 % 640);                              // the moving box: 4 pixels a field
        for (int r = rows / 3; r < rows / 3 + 40; r++) memset(y + r * 720 + bx, (n / 30) & 1 ? 255 : 0, 80);
        usbvideo_field(y, 720, c, 720, rows, (int)(n & 1));
        n++; next += per;
        const double w = next - mono(); if (w > 0) usleep((useconds_t)(w * 1e6));
    }
    unsigned long long fr, sk; double cm; usbvideo_stats(&fr, &sk, &cm);
    fprintf(stderr, "usbvideo test: %llu fields offered, %llu pictures sent, %.2f ms CPU a picture, state %d\n", n, fr, cm, usbvideo_state());
    const int failed = uv.state == -1;
    usbvideo_finish();
    free(y); free(c);
    return failed;
}
