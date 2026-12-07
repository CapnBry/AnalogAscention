// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
/* USB video: the receiver's picture as a USB webcam (UVC) on the box's USB-C port, for a phone or a PC, next to the
 * HDMI output (SYSTEM > USB video, OFF by default). The USB network the box already has on that port (fpvOS's
 * gadget: NCM or ECM, and a serial port) stays: the camera is added to the same gadget as one more function.
 *
 * What the host gets: 640 x 480 (4:3, square pixels), each field scaled to 480 rows (rows interpolated), in two
 * formats: MJPEG from the box's hardware JPEG encoder at the field rate (59.94 or 50 pictures a second; also 29.97 /
 * 25), the first format, offered when the encoder opens; and uncompressed YUY2 (limited-range BT.601), one field of
 * every two (29.97 or 25 a second), about 18 MB/s, which fits USB 2.0's isochronous high-bandwidth slot (3 x 1024
 * bytes a microframe, 24 MB/s).
 *
 * The kernel's UVC function holds the WHOLE gadget off the bus (network included) until a program has the camera's
 * device open, and takes it off the bus again when that program closes it or dies. So the camera is added to the
 * gadget by a small guard process of its own (this program again, run as "analogascention-usbvideo
 * --usbvideo-guard"), which takes it out again and puts the gadget back as it was as soon as the receiver is gone,
 * however it ended (a crash and a kill -9 included), or did not open the camera within 15 s. All of it is the
 * kernel's configfs, in RAM: a reboot always gives the original gadget. */
#ifndef AA_USBVIDEO_H
#define AA_USBVIDEO_H
#include <stdint.h>

#define UV_W 640
#define UV_H 480

void usbvideo_set(int on);              /* the menu's setting: starts or stops the camera (returns at once) */
void usbvideo_finish(void);             /* at exit: the camera out of the gadget, waited for (up to ~6 s) */
void usbvideo_view(int mirror, int flip);
/* one field, as dvr_rec_field gets it (luma rows; chroma row r for luma rows r and r + 1, r even), and its parity.
 * Called from the picture thread: a copy at most, nothing that waits. */
void usbvideo_field(const uint8_t *luma, int luma_pitch, const uint8_t *chroma, int chroma_pitch, int rows, int odd);
int  usbvideo_state(void);              /* 0 off, 1 starting, 2 ready (no host streaming), 3 streaming, -1 failed */
void usbvideo_stats(unsigned long long *frames, unsigned long long *skipped, double *conv_ms);

/* "analogascention --usbvideo-guard" (the guard, see above) and "analogascention --usbvideo-off" (takes a camera
 * left in the gadget out again; nothing if there is none): main() hands these over before anything else. */
int  usbvideo_guard_main(int mjpeg);     /* mjpeg: the MJPEG format too ("--usbvideo-guard mjpeg") */
int  usbvideo_off_main(void);
int  usbvideo_test_main(int secs, int pal);   /* "--usbvideo-test SECONDS [pal]": a test picture, no receiver */

/* the picture conversion (also for the host test): a field (rows of 720 luma; rows / 2 chroma rows of 360 Cb,Cr
 * pairs, full-range BT.601) to UV_W x UV_H YUY2, limited range. tmp: UV_W * 2 * (rows + 2) bytes. */
void usbvideo_convert(uint8_t *dst, int dst_pitch, const uint8_t *y, int y_pitch, const uint8_t *c, int c_pitch,
                      int rows, int mirror, int flip, uint8_t *tmp);
/* the same to NV12 (UV_W x UV_H luma, then UV_H / 2 rows of Cb,Cr pairs; pitch dst_pitch), full range: the JPEG
 * encoder's input */
void usbvideo_convert_nv12(uint8_t *dst_y, uint8_t *dst_uv, int dst_pitch, const uint8_t *y, int y_pitch, const uint8_t *c,
                           int c_pitch, int rows, int mirror, int flip, uint8_t *tmp);
#endif
