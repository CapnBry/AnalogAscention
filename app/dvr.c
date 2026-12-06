// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// Recording and playback (see dvr.h). Three parts: a small fragmented-MP4 writer and reader for one H.264 track,
// the recorder (a queue of fields from the picture thread; a recorder thread that has the 2D engine (RGA) scale each
// field to 640 x 480 and the hardware encoder compress it), and the player (hardware decoder, frames handed to the
// application at the recording's own rate).
//
// CPU: the demodulator leaves about a quarter of core 0 (the tracking thread naps there) and a tenth of the other
// cores, so the recorder does as little as it can itself. Scaling 720 x 240 to 640 x 480 in C took most of a
// picture's time and could not keep up with 60 pictures a second in what core 0 has left; the RGA does it while the
// recorder thread sleeps in the ioctl. What is left per picture is the copy out of the picture thread, two ioctls
// and the file write: about 1.3 ms of CPU a picture in all (recorder, codec and sync threads). The recorder and
// player threads, and the codec's own threads, run in the idle scheduling class (only when a core has nothing else
// to do), like the menu. Whether recording costs the receiver nothing is not settled yet (see dvr_sched).
#define _GNU_SOURCE
#include "dvr.h"
#include <dirent.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef AA_DVR
int  dvr_available(void) { return 0; }
void dvr_init(const char *dir) { (void)dir; }
int  dvr_rec_start(int mbit, int pal) { (void)mbit; (void)pal; return -1; }
void dvr_rec_stop(void) {}
void dvr_rec_finish(void) {}
int  dvr_rec_active(void) { return 0; }
int  dvr_rec_seconds(void) { return 0; }
void dvr_rec_path(char *buf, size_t n) { if (n) buf[0] = 0; }
void dvr_rec_view(int mirror, int flip) { (void)mirror; (void)flip; }
void dvr_rec_field(const uint8_t *l, int lp, const uint8_t *c, int cp, int rows) { (void)l; (void)lp; (void)c; (void)cp; (void)rows; }
int  dvr_list(dvr_file_t *out, int max) { (void)out; (void)max; return 0; }
int  dvr_delete(const char *name) { (void)name; return -1; }
int  dvr_generation(void) { return 0; }
int  dvr_play_start(const char *name, dvr_frame_cb cb, void *user) { (void)name; (void)cb; (void)user; return -1; }
void dvr_play_stop(void) {}
void dvr_play_pause(int on) { (void)on; }
void dvr_play_seek(int s) { (void)s; }
int  dvr_play_active(void) { return 0; }
int  dvr_play_paused(void) { return 0; }
int  dvr_play_seconds(void) { return 0; }
int  dvr_play_total(void) { return 0; }
#else
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <stdint.h>
#include <sys/statvfs.h>
#include <sys/uio.h>
#include <rk_mpi.h>

#define PREFIX "AnalogAscention_"
#define TIMESCALE 60000
#define MIN_FREE_MB 64                 // a recording is not started with less room on the card than this
// (flight safety) a recording goes on in a new file at a key picture once its file has this many MiB. The box's DVR
// partition is exFAT (no 4 GiB limit), but a card formatted FAT32 ends a file at 4 GiB - 1 (EFBIG: the recording
// stopped there, ~95 min at 6 Mbit/s), and a power cut then costs at most the last part.
// AA_DVR_SPLIT_MB over it (tests). While recording the card's room is looked at every ~5 s: below STOP_FREE_MB the
// recording ends cleanly (its file closed with its length), before the card is full
#define SPLIT_MB 3584
#define STOP_FREE_MB 16
static char g_dir[200] = "/media/dvr";
static volatile int g_gen;

static double clk(clockid_t c) { struct timespec t; clock_gettime(c, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

// The recorder and player threads: idle class on any core (default), so that they only run when no receiver thread
// wants the core. Confined to core 0 (AA_DVRSCHED=core0, normal priority; the real-time tracking thread there still
// goes first) they cost the receiver somewhat fewer dropped blocks in the few runs made with a signal (20 s each:
// core 0 98 and 187, idle class 216 and 205, with the card and codec interrupts on core 1 / on core 0), but without a
// signal the tracking thread takes all of core 0 and a recorder there took only 523 of 1386 fields; in the idle class
// it took all of them. A recording has to go on through a loss of signal.
// The setting-up (opening the codec, which starts its own threads) is done at normal priority, so that starting a
// recording does not wait for a free moment on a busy box; dvr_sched_idle then puts the thread, and the threads
// started since `before` (the codec's, the sync thread), into the idle class.
static int dvr_core0(void) { const char *e = getenv("AA_DVRSCHED"); return e && !strcmp(e, "core0"); }
static void dvr_sched(const char *name) {
    pthread_setname_np(pthread_self(), name);
    cpu_set_t s; CPU_ZERO(&s);
    if (dvr_core0()) CPU_SET(0, &s); else for (int i = 0; i < CPU_SETSIZE && i < 64; i++) CPU_SET(i, &s);
    pthread_setaffinity_np(pthread_self(), sizeof s, &s);
}
typedef struct { int n; int tid[64]; } tasks_t;
static void tasks_get(tasks_t *t) {
    t->n = 0; DIR *d = opendir("/proc/self/task"); struct dirent *e;
    if (!d) return;
    while ((e = readdir(d)) != NULL && t->n < 64) if (e->d_name[0] != '.') t->tid[t->n++] = atoi(e->d_name);
    closedir(d);
}
static void dvr_sched_idle(const tasks_t *before) {
    if (dvr_core0()) return;
    struct sched_param sp; memset(&sp, 0, sizeof sp);
    tasks_t now; tasks_get(&now);
    for (int i = 0; i < now.n; i++) {
        int old = 0; for (int j = 0; j < before->n; j++) old |= before->tid[j] == now.tid[i];
        if (!old) sched_setscheduler(now.tid[i], SCHED_IDLE, &sp);
    }
    pthread_setschedparam(pthread_self(), SCHED_IDLE, &sp);
}

int  dvr_available(void) { return 1; }
void dvr_init(const char *dir) {
    const char *e = getenv("AA_DVRDIR");                               // (tests: another directory)
    if (e && *e) dir = e;
    if (dir && *dir) snprintf(g_dir, sizeof g_dir, "%s", dir);
}
int  dvr_generation(void) { return g_gen; }

// ---- MP4, one H.264 track, fragmented: ftyp, moov (no samples), then moof + mdat per group of pictures ------------
typedef struct { uint8_t *p; size_t n, cap; } buf_t;
static void b_need(buf_t *b, size_t k) { if (b->n + k > b->cap) { b->cap = (b->n + k) * 2 + 256; b->p = realloc(b->p, b->cap); } }
static void b_put(buf_t *b, const void *d, size_t k) { b_need(b, k); memcpy(b->p + b->n, d, k); b->n += k; }
static void b_u8(buf_t *b, unsigned v) { uint8_t x = (uint8_t)v; b_put(b, &x, 1); }
static void b_u16(buf_t *b, unsigned v) { uint8_t x[2] = {(uint8_t)(v >> 8), (uint8_t)v}; b_put(b, x, 2); }
static void b_u32(buf_t *b, uint32_t v) { uint8_t x[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; b_put(b, x, 4); }
static void b_u64(buf_t *b, uint64_t v) { b_u32(b, (uint32_t)(v >> 32)); b_u32(b, (uint32_t)v); }
static void b_zero(buf_t *b, size_t k) { b_need(b, k); memset(b->p + b->n, 0, k); b->n += k; }
static size_t box_open(buf_t *b, const char *type) { const size_t at = b->n; b_u32(b, 0); b_put(b, type, 4); return at; }
static void box_close(buf_t *b, size_t at) { const uint32_t n = (uint32_t)(b->n - at); b->p[at] = (uint8_t)(n >> 24); b->p[at + 1] = (uint8_t)(n >> 16); b->p[at + 2] = (uint8_t)(n >> 8); b->p[at + 3] = (uint8_t)n; }
static void b_matrix(buf_t *b) { static const uint32_t m[9] = {0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000}; for (int i = 0; i < 9; i++) b_u32(b, m[i]); }

// *mehd_at: where the movie's total length goes when the recording is closed (it stays 0 after a power cut)
static void mp4_header(buf_t *b, int w, int h, const uint8_t *sps, int nsps, const uint8_t *pps, int npps, uint32_t dur, int pal, size_t *mehd_at) {
    size_t a = box_open(b, "ftyp"); b_put(b, "isom", 4); b_u32(b, 0x200); b_put(b, "isomiso5iso6avc1mp41", 20); box_close(b, a);
    size_t moov = box_open(b, "moov");
    a = box_open(b, "mvhd"); b_u32(b, 0); b_u32(b, 0); b_u32(b, 0); b_u32(b, TIMESCALE); b_u32(b, 0); b_u32(b, 0x10000); b_u16(b, 0x100); b_zero(b, 10); b_matrix(b); b_zero(b, 24); b_u32(b, 2); box_close(b, a);
    size_t trak = box_open(b, "trak");
    a = box_open(b, "tkhd"); b_u32(b, 3); b_u32(b, 0); b_u32(b, 0); b_u32(b, 1); b_u32(b, 0); b_u32(b, 0); b_zero(b, 8); b_u16(b, 0); b_u16(b, 0); b_u16(b, 0); b_u16(b, 0); b_matrix(b); b_u32(b, (uint32_t)w << 16); b_u32(b, (uint32_t)h << 16); box_close(b, a);
    size_t mdia = box_open(b, "mdia");
    a = box_open(b, "mdhd"); b_u32(b, 0); b_u32(b, 0); b_u32(b, 0); b_u32(b, TIMESCALE); b_u32(b, 0); b_u16(b, 0x55c4); b_u16(b, 0); box_close(b, a);
    a = box_open(b, "hdlr"); b_u32(b, 0); b_u32(b, 0); b_put(b, "vide", 4); b_zero(b, 12); b_put(b, "AnalogAscention", 16); box_close(b, a);
    size_t minf = box_open(b, "minf");
    a = box_open(b, "vmhd"); b_u32(b, 1); b_zero(b, 8); box_close(b, a);
    a = box_open(b, "dinf"); { size_t d = box_open(b, "dref"); b_u32(b, 0); b_u32(b, 1); size_t u = box_open(b, "url "); b_u32(b, 1); box_close(b, u); box_close(b, d); } box_close(b, a);
    size_t stbl = box_open(b, "stbl");
    size_t stsd = box_open(b, "stsd"); b_u32(b, 0); b_u32(b, 1);
    size_t avc1 = box_open(b, "avc1"); b_zero(b, 6); b_u16(b, 1); b_zero(b, 16); b_u16(b, (unsigned)w); b_u16(b, (unsigned)h); b_u32(b, 0x480000); b_u32(b, 0x480000); b_u32(b, 0); b_u16(b, 1); b_zero(b, 32); b_u16(b, 0x18); b_u16(b, 0xffff);
    a = box_open(b, "avcC"); b_u8(b, 1); b_u8(b, sps[1]); b_u8(b, sps[2]); b_u8(b, sps[3]); b_u8(b, 0xff); b_u8(b, 0xe1); b_u16(b, (unsigned)nsps); b_put(b, sps, (size_t)nsps); b_u8(b, 1); b_u16(b, (unsigned)npps); b_put(b, pps, (size_t)npps); box_close(b, a);
    // The colours: full-range BT.601 (the stream's VUI says the same). Without it players assume limited range and
    // show the picture with crushed blacks and whites. Square pixels, said explicitly.
    a = box_open(b, "colr"); b_put(b, "nclx", 4); b_u16(b, pal ? 5 : 6); b_u16(b, 6); b_u16(b, pal ? 5 : 6); b_u8(b, 0x80); box_close(b, a);
    a = box_open(b, "pasp"); b_u32(b, 1); b_u32(b, 1); box_close(b, a);
    box_close(b, avc1); box_close(b, stsd);
    a = box_open(b, "stts"); b_u32(b, 0); b_u32(b, 0); box_close(b, a);
    a = box_open(b, "stsc"); b_u32(b, 0); b_u32(b, 0); box_close(b, a);
    a = box_open(b, "stsz"); b_u32(b, 0); b_u32(b, 0); b_u32(b, 0); box_close(b, a);
    a = box_open(b, "stco"); b_u32(b, 0); b_u32(b, 0); box_close(b, a);
    box_close(b, stbl); box_close(b, minf); box_close(b, mdia); box_close(b, trak);
    size_t mvex = box_open(b, "mvex");
    a = box_open(b, "mehd"); b_u32(b, 0x01000000); *mehd_at = b->n; b_u64(b, 0); box_close(b, a);
    a = box_open(b, "trex"); b_u32(b, 0); b_u32(b, 1); b_u32(b, 1); b_u32(b, dur); b_u32(b, 0); b_u32(b, 0); box_close(b, a);
    box_close(b, mvex);
    box_close(b, moov);
}
// one fragment: `n` samples of the durations and sizes given, the first a key picture, starting at decode time t0.
// Each picture lasts as long as the fields it stands for: normally one, more when fields were not taken (the
// recorder fell behind), so that the file's time always matches the clock.
static void mp4_fragment_head(buf_t *b, uint32_t seq, uint64_t t0, const uint32_t *dur, const uint32_t *size, int n, uint32_t total) {
    size_t moof = box_open(b, "moof");
    size_t a = box_open(b, "mfhd"); b_u32(b, 0); b_u32(b, seq); box_close(b, a);
    size_t traf = box_open(b, "traf");
    a = box_open(b, "tfhd"); b_u32(b, 0x020020); b_u32(b, 1); b_u32(b, 0x01010000); box_close(b, a);       // base = this moof; other samples: not key pictures
    a = box_open(b, "tfdt"); b_u32(b, 0x01000000); b_u64(b, t0); box_close(b, a);
    a = box_open(b, "trun"); b_u32(b, 0x000305); b_u32(b, (uint32_t)n); const size_t off = b->n; b_u32(b, 0); b_u32(b, 0x02000000);
    for (int i = 0; i < n; i++) { b_u32(b, dur[i]); b_u32(b, size[i]); }
    box_close(b, a); box_close(b, traf); box_close(b, moof);
    const uint32_t doff = (uint32_t)(b->n - moof) + 8;                 // first sample: after the mdat header
    b->p[off] = (uint8_t)(doff >> 24); b->p[off + 1] = (uint8_t)(doff >> 16); b->p[off + 2] = (uint8_t)(doff >> 8); b->p[off + 3] = (uint8_t)doff;
    b_u32(b, total + 8); b_put(b, "mdat", 4);
}

// reading it back: the sample table of a file of ours (t: decode time; total: the end of the last sample)
typedef struct { uint64_t off, t; uint32_t size, dur; uint8_t key; } smp_t;
typedef struct { smp_t *s; int n, cap; uint8_t sps[128], pps[64]; int nsps, npps; uint32_t dur; int w, h; uint64_t total; } mp4_t;
static uint32_t r32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static const uint8_t *find_box(const uint8_t *p, const uint8_t *e, const char *type, uint32_t *len) {
    while (p + 8 <= e) { const uint32_t n = r32(p); if (n < 8 || p + n > e) return NULL; if (!memcmp(p + 4, type, 4)) { *len = n; return p; } p += n; }
    return NULL;
}
// index = 0: only count the samples (for the length of a recording). Samples past the end of the file (a recording
// cut off by a power cut or a full card) are left out.
static int mp4_scan(const char *path, mp4_t *m, int index) {
    memset(m, 0, sizeof *m); m->dur = 1001; m->w = DVR_W; m->h = DVR_H;
    FILE *f = fopen(path, "rb"); if (!f) return -1;
    struct stat st; const uint64_t fsize = fstat(fileno(f), &st) ? 0 : (uint64_t)st.st_size;
    uint8_t hd[16]; uint64_t pos = 0; int ok = 0;
    while (fseeko(f, (off_t)pos, SEEK_SET) == 0 && fread(hd, 1, 8, f) == 8) {
        const uint32_t n = r32(hd); if (n < 8) break;
        if (!memcmp(hd + 4, "moov", 4) && n < 65536) {
            uint8_t *b = malloc(n); if (!b || fread(b, 1, n - 8, f) != n - 8) { free(b); break; }
            const uint8_t *e = b + n - 8;
            // (straight to the boxes that matter; our own writer made the file)
            for (const uint8_t *q = b; q + 12 < e; q++) {
                if (!memcmp(q + 4, "avcC", 4) && q + r32(q) <= e) { const uint8_t *c = q + 8; int ns = c[6] << 8 | c[7]; if (ns <= 128) { memcpy(m->sps, c + 8, (size_t)ns); m->nsps = ns; int np = c[9 + ns] << 8 | c[10 + ns]; if (np <= 64) { memcpy(m->pps, c + 11 + ns, (size_t)np); m->npps = np; } } }
                if (!memcmp(q + 4, "trex", 4)) m->dur = r32(q + 20);
                if (!memcmp(q + 4, "tkhd", 4) && q + r32(q) <= e) { m->w = (int)(r32(q + 84) >> 16); m->h = (int)(r32(q + 88) >> 16); }
            }
            free(b); ok = m->nsps > 0 && m->npps > 0;
        } else if (!memcmp(hd + 4, "moof", 4) && n < 65536) {
            uint8_t *b = malloc(n); if (!b || fread(b, 1, n - 8, f) != n - 8) { free(b); break; }
            uint32_t l, l2, l3; const uint8_t *traf = find_box(b, b + n - 8, "traf", &l);
            const uint8_t *trun = traf ? find_box(traf + 8, traf + l, "trun", &l2) : NULL, *tfdt = traf ? find_box(traf + 8, traf + l, "tfdt", &l3) : NULL;
            if (trun && (r32(trun + 8) & 0x201) == 0x201) {               // (data offset and sizes: always, from our writer)
                const uint32_t fl = r32(trun + 8); const int cnt = (int)r32(trun + 12);
                const uint8_t *e = trun + 16; uint64_t o = pos + r32(e); e += 4;
                if (fl & 4) e += 4;                                    // first sample's flags
                const int has_d = (fl & 0x100) != 0, es = 4 * (has_d + 1 + ((fl & 0x400) != 0) + ((fl & 0x800) != 0));   // (older files: no durations)
                uint64_t t = tfdt ? (tfdt[8] == 1 ? (uint64_t)r32(tfdt + 12) << 32 | r32(tfdt + 16) : r32(tfdt + 12)) : m->total;
                if (index && m->n + cnt > m->cap) { m->cap = (m->n + cnt) * 2 + 1024; m->s = realloc(m->s, (size_t)m->cap * sizeof(smp_t)); }
                for (int i = 0; i < cnt && e + es <= trun + l2; i++, e += es) {
                    const uint32_t d = has_d ? r32(e) : m->dur, sz = r32(e + 4 * has_d);
                    if (o + sz > fsize) break;
                    if (index) m->s[m->n] = (smp_t){o, t, sz, d, i == 0};
                    m->n++; o += sz; t += d; m->total = t;
                }
            }
            free(b);
        }
        pos += n;
    }
    fclose(f);
    return ok ? 0 : -1;
}
// The length written into the header when the recording was closed (mehd, in TIMESCALE units); 0 when it was not
// closed (power cut, full card): then the pictures have to be counted. *at: where that length is in the file.
static uint64_t mp4_closed_length(const char *path, long *at) {
    uint8_t b[2048]; FILE *f = fopen(path, "rb"); *at = 0; if (!f) return 0;
    const size_t n = fread(b, 1, sizeof b, f); fclose(f);
    const uint8_t *q = memmem(b, n, "mehd", 4);
    if (!q || q + 16 > b + n || q[4] != 1) return 0;
    *at = (long)(q + 8 - b);
    return (uint64_t)r32(q + 8) << 32 | r32(q + 12);
}

// ---- the files ---------------------------------------------------------------------------------------------------
static char rec_name[64];                                              // the file being written (not listed)
// (flight safety) a new file for the recording, named by the clock. Never over an existing file: on a box without a
// clock battery the time starts from the same point at every boot, and O_TRUNC wrote over the recording of an earlier
// flight that had the same name. Such a name gets _2, _3 ... (still ours: is_ours, and the list reads the time from it)
static int rec_open(char *path, size_t np) {
    const time_t t = time(NULL); struct tm tm; localtime_r(&t, &tm);
    for (int k = 1; k < 1000; k++) {
        char sfx[8] = ""; if (k > 1) snprintf(sfx, sizeof sfx, "_%d", k);
        snprintf(rec_name, sizeof rec_name, PREFIX "%04d%02d%02d_%02d%02d%02d%s.mp4", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, sfx);
        snprintf(path, np, "%s/%s", g_dir, rec_name);
        const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST) return fd;
    }
    errno = EEXIST; return -1;
}
void dvr_rec_path(char *buf, size_t n) { if (n) { if (rec_name[0]) snprintf(buf, n, "%s/%s", g_dir, rec_name); else buf[0] = 0; } }
static int is_ours(const char *n) { const size_t l = strlen(n); return !strncmp(n, PREFIX, strlen(PREFIX)) && l > 4 && !strcmp(n + l - 4, ".mp4"); }
static int newest_first(const void *a, const void *b) {
    const dvr_file_t *x = a, *y = b;
    return x->mtime != y->mtime ? (x->mtime < y->mtime ? 1 : -1) : -strcmp(x->name, y->name);
}
int dvr_list(dvr_file_t *out, int max) {
    // Files closed properly carry their length in the header (one small read each). Others (cut off) are counted
    // once and remembered by name and size.
    enum { NC = 64 }; static struct { char name[64]; long long size; int seconds; } cache[NC]; static int ncache;
    DIR *d = opendir(g_dir); if (!d) { fprintf(stderr, "dvr: cannot read %s: %s\n", g_dir, strerror(errno)); return 0; }
    int n = 0; struct dirent *e;
    while ((e = readdir(d)) != NULL && n < max) {
        if (!is_ours(e->d_name) || strlen(e->d_name) >= sizeof out[0].name || !strcmp(e->d_name, rec_name)) continue;
        char p[320]; snprintf(p, sizeof p, "%s/%s", g_dir, e->d_name);
        struct stat st; if (stat(p, &st)) continue;
        dvr_file_t *o = &out[n++]; snprintf(o->name, sizeof o->name, "%s", e->d_name);
        o->size_mb = (int)((st.st_size + (1 << 19)) >> 20); o->mtime = (long long)st.st_mtime; o->seconds = -1;
        {   // the time: when the recording started, from its name (local time); the file's own time is its end
            struct tm tm; memset(&tm, 0, sizeof tm);
            if (sscanf(e->d_name + strlen(PREFIX), "%4d%2d%2d_%2d%2d%2d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) == 6) {
                tm.tm_year -= 1900; tm.tm_mon -= 1; tm.tm_isdst = -1;
                const time_t t = mktime(&tm); if (t != (time_t)-1) o->mtime = (long long)t;
            }
        }
        long at; const uint64_t len = mp4_closed_length(p, &at);
        if (len) { o->seconds = (int)(len / TIMESCALE); continue; }
        for (int i = 0; i < ncache; i++) if (!strcmp(cache[i].name, o->name) && cache[i].size == (long long)st.st_size) o->seconds = cache[i].seconds;
        if (o->seconds < 0) {
            mp4_t m; o->seconds = mp4_scan(p, &m, 0) == 0 ? (int)(m.total / TIMESCALE) : 0;
            // counted once: the length goes into the header where the closing would have put it (the file then also
            // shows its length in other players), so the next list reads it like any other
            if (o->seconds > 0 && at > 0) {
                const int wf = open(p, O_WRONLY | O_CLOEXEC);
                uint8_t be[8]; for (int i = 0; i < 8; i++) be[i] = (uint8_t)(m.total >> (56 - 8 * i));
                const struct timespec keep[2] = {st.st_atim, st.st_mtim};          // (the date shown is the file's time)
                if (wf >= 0) { if (pwrite(wf, be, 8, at) == 8) futimens(wf, keep); close(wf); }
            }
            const int k = ncache < NC ? ncache++ : (int)(st.st_ino % NC);
            snprintf(cache[k].name, 64, "%s", o->name); cache[k].size = (long long)st.st_size; cache[k].seconds = o->seconds;
        }
    }
    closedir(d);
    qsort(out, (size_t)n, sizeof *out, newest_first);
    return n;
}
int dvr_delete(const char *name) {
    if (!is_ours(name) || strchr(name, '/') || !strcmp(name, rec_name)) return -1;
    char p[320]; snprintf(p, sizeof p, "%s/%s", g_dir, name);
    const int r = unlink(p); g_gen++;
    { const size_t l = strlen(p); if (l > 4) { strcpy(p + l - 4, ".csv"); (void)unlink(p); } }   // (its reception log, if any)
    return r;
}

// ---- the 2D engine (RGA), through librga's C entry points, looked up at run time ------------------------------
// (Looked up rather than linked: the application then still records, scaling on the CPU, on a board without it.)
// librga's rga_buffer_t as of its im2d API 1.10 (the box has 1.10.0), with room to spare at the end: a struct this
// size is passed and returned through memory, and the library reads and writes only its own size, so a longer one in
// a later librga stays safe.
typedef struct { void *vir, *phy; int fd, width, height, wstride, hstride, format, color_space_mode, global_alpha, rd_mode, color, ck_max, ck_min, nn[6], rop; uint32_t handle; uint8_t spare[128]; } rgabuf_t;
typedef struct { int x, y, w, h; } rgarect_t;
typedef struct { uint32_t w, h, fmt; } rgaparam_t;
#define RGA_NV12    0xa00              // RK_FORMAT_YCbCr_420_SP
#define RGA_FLIP_H  (1 << 3)
#define RGA_FLIP_V  (1 << 4)
#define RGA_ROT_180 (1 << 1)
#define RGA_SYNC    (1 << 19)
static struct {
    int tried, ok;
    uint32_t (*import_fd)(int fd, rgaparam_t *p);
    int (*release)(uint32_t handle);
    rgabuf_t (*wrap)(uint32_t handle, int w, int h, int wstride, int hstride, int fmt);
    int (*process)(rgabuf_t src, rgabuf_t dst, rgabuf_t pat, rgarect_t sr, rgarect_t dr, rgarect_t pr, int usage);
    const char *(*err)(int status);
} rga;
static int rga_load(void) {
    if (rga.tried) return rga.ok;
    rga.tried = 1;
    const char *e = getenv("AA_DVRSCALE"); if (e && !strcmp(e, "cpu")) return 0;     // (tests: the CPU path)
    void *h = dlopen("librga.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "dvr: no librga, scaling on the CPU\n"); return 0; }
    *(void **)&rga.import_fd = dlsym(h, "importbuffer_fd");
    *(void **)&rga.release = dlsym(h, "releasebuffer_handle"); *(void **)&rga.wrap = dlsym(h, "wrapbuffer_handle_t");
    *(void **)&rga.process = dlsym(h, "improcess"); *(void **)&rga.err = dlsym(h, "imStrError_t");
    rga.ok = rga.import_fd && rga.release && rga.wrap && rga.process && rga.err;
    if (!rga.ok) fprintf(stderr, "dvr: librga too old (no buffer handles), scaling on the CPU\n");
    return rga.ok;
}

// ---- recording ---------------------------------------------------------------------------------------------------
// The queue: QN fields, each NV12 with room for a PAL field (720 x 286 luma, then 143 rows of CbCr pairs). They are
// DMA buffers (from the codec library's allocator) because the RGA reads them in place, and this kernel's RGA only
// takes memory it can map in one piece: ordinary (malloc) memory is refused. Copying a field in costs the picture
// thread 0.16 ms.
#define QN 24                          // 400 ms: rides out a slow moment of the card or the encoder (up to ~110 ms seen)
#define SLOT_ROWS 286
#define SLOT_BYTES ((size_t)((720 * SLOT_ROWS * 3 / 2 + 4095) & ~4095))
static struct {
    volatile int state;                // 0 starting, 1 recording, -1 not recording (ended or failed)
    volatile int stop; pthread_t th; int mbit, pal;
    MppBufferGroup qgrp; MppBuffer qb[QN];
    uint8_t *q[QN]; int qrows[QN]; uint64_t qtime[QN]; volatile unsigned qw, qr; volatile int dropped; sem_t sem;
    volatile uint64_t ticks;           // the recording's clock: every field offered, taken or not, adds its period
    volatile int frames, mirror, flip;
    int fd; volatile int sync_stop;
} rec = {.state = -1};

void dvr_rec_view(int mirror, int flip) { rec.mirror = mirror != 0; rec.flip = flip != 0; }

// Called from the picture thread (real time): a copy into the queue and nothing that can wait. A full queue drops
// the field (counted).
void dvr_rec_field(const uint8_t *luma, int lp, const uint8_t *chroma, int cp, int rows) {
    if (rec.state != 1 || rec.stop) return;
    const uint64_t t = rec.ticks; rec.ticks = t + (rows > 260 ? 1200 : 1001);   // (a field's own standard: PAL 50, NTSC 59.94 a second)
    if (rec.qw - __atomic_load_n(&rec.qr, __ATOMIC_ACQUIRE) >= QN) { rec.dropped++; return; }
    const unsigned k = rec.qw % QN; uint8_t *y = rec.q[k], *c = y + 720 * SLOT_ROWS;
    rec.qtime[k] = t;
    if (rows > SLOT_ROWS) rows = SLOT_ROWS;
    rows &= ~1;
    for (int r = 0; r < rows; r++) memcpy(y + r * 720, luma + (size_t)r * (size_t)lp, 720);
    for (int r = 0; r < rows / 2; r++) memcpy(c + r * 720, chroma + (size_t)(2 * r) * (size_t)cp, 720);
    rec.qrows[k] = rows;
    __atomic_store_n(&rec.qw, rec.qw + 1, __ATOMIC_RELEASE);
    sem_post(&rec.sem);
}

// The fallback without the RGA: 720 -> 640 across (9 -> 8, linear), each output line from the nearest field line.
static void squeeze_y(uint8_t *d, const uint8_t *s) {
    for (int x = 0; x < DVR_W; x += 8, s += 9, d += 8) {
        d[0] = s[0]; d[1] = (uint8_t)((7 * s[1] + s[2] + 4) >> 3); d[2] = (uint8_t)((6 * s[2] + 2 * s[3] + 4) >> 3); d[3] = (uint8_t)((5 * s[3] + 3 * s[4] + 4) >> 3);
        d[4] = (uint8_t)((4 * s[4] + 4 * s[5] + 4) >> 3); d[5] = (uint8_t)((3 * s[5] + 5 * s[6] + 4) >> 3); d[6] = (uint8_t)((2 * s[6] + 6 * s[7] + 4) >> 3); d[7] = (uint8_t)((s[7] + 7 * s[8] + 4) >> 3);
    }
}
static void squeeze_c(uint8_t *d, const uint8_t *s) {                 // 360 -> 320 pairs
    for (int x = 0; x < DVR_W / 2; x += 8, s += 18, d += 16)
        for (int k = 0; k < 8; k++) { d[2 * k] = (uint8_t)(((8 - k) * s[2 * k] + k * s[2 * k + 2] + 4) >> 3); d[2 * k + 1] = (uint8_t)(((8 - k) * s[2 * k + 1] + k * s[2 * k + 3] + 4) >> 3); }
}
static void mirror_row(uint8_t *d, int n, int pair) {
    if (!pair) { for (int i = 0, j = n - 1; i < j; i++, j--) { const uint8_t t = d[i]; d[i] = d[j]; d[j] = t; } return; }
    for (int i = 0, j = n - 2; i < j; i += 2, j -= 2) { uint8_t t = d[i]; d[i] = d[j]; d[j] = t; t = d[i + 1]; d[i + 1] = d[j + 1]; d[j + 1] = t; }
}
static void scale_cpu(uint8_t *base, int hs, int vs, const uint8_t *y, int rows, int mir, int flp) {
    const uint8_t *c = y + 720 * SLOT_ROWS; int last = -1;
    for (int R = 0; R < DVR_H; R++) {
        int r = R * rows / DVR_H; if (flp) r = rows - 1 - r;
        uint8_t *d = base + (size_t)R * (size_t)hs;
        if (r == last) { memcpy(d, d - hs, DVR_W); continue; }
        squeeze_y(d, y + r * 720); if (mir) mirror_row(d, DVR_W, 0); last = r;
    }
    last = -1;
    for (int R = 0; R < DVR_H / 2; R++) {
        int r = R * (rows / 2) / (DVR_H / 2); if (flp) r = rows / 2 - 1 - r;
        uint8_t *d = base + (size_t)hs * (size_t)vs + (size_t)R * (size_t)hs;
        if (r == last) { memcpy(d, d - hs, DVR_W); continue; }
        squeeze_c(d, c + r * 720); if (mir) mirror_row(d, DVR_W, 1); last = r;
    }
}

static void nal_split(const uint8_t *p, size_t n, void (*fn)(void *, const uint8_t *, size_t), void *u) {   // Annex B -> NAL units
    size_t i = 0, start = (size_t)-1;
    while (i + 3 <= n) {
        const int sc3 = p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1;
        if (sc3) { if (start != (size_t)-1) { size_t e = i; while (e > start && p[e - 1] == 0) e--; fn(u, p + start, e - start); } start = i + 3; i += 3; }
        else i++;
    }
    if (start != (size_t)-1 && start < n) fn(u, p + start, n - start);
}
typedef struct { buf_t sample; uint8_t sps[128], pps[64]; int nsps, npps, key; } nalctx_t;
static void nal_take(void *u, const uint8_t *p, size_t n) {
    nalctx_t *c = u; if (!n) return;
    const int t = p[0] & 31;
    if (t == 7) { if (n <= sizeof c->sps) { memcpy(c->sps, p, n); c->nsps = (int)n; } return; }
    if (t == 8) { if (n <= sizeof c->pps) { memcpy(c->pps, p, n); c->npps = (int)n; } return; }
    if (t == 9 || t == 6) return;                                     // delimiters, messages: not needed in the file
    if (t == 5) c->key = 1;
    b_u32(&c->sample, (uint32_t)n); b_put(&c->sample, p, n);
}

// all of it or an error (a full card: ENOSPC)
static int write_all(int fd, const void *a, size_t na, const void *b, size_t nb) {
    struct iovec v[2] = {{(void *)a, na}, {(void *)b, nb}}; int iv = 0;
    while (iv < 2) {
        if (!v[iv].iov_len) { iv++; continue; }
        const ssize_t w = writev(fd, v + iv, 2 - iv);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        if (w == 0) { errno = ENOSPC; return -1; }
        size_t k = (size_t)w;
        while (iv < 2 && k >= v[iv].iov_len) { k -= v[iv].iov_len; v[iv].iov_len = 0; iv++; }
        if (iv < 2) { v[iv].iov_base = (uint8_t *)v[iv].iov_base + k; v[iv].iov_len -= k; }
    }
    return 0;
}
// Once a second the file goes to the card. Writing it only hands it to the kernel, which keeps it up to 30 s before
// writing it out, and the length in the directory entry with it: after a power cut the file would end there. In a
// thread of its own (same core and class, inherited) because a sync can take a while on an SD card.
// AA_DVRSYNC=SECONDS: another interval (0: none, the kernel's own writeback only).
static void *sync_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "dvr-sync");
    const char *e = getenv("AA_DVRSYNC"); const int every = e ? atoi(e) * 10 : 10;
    if (every <= 0) return NULL;
    while (!rec.sync_stop) { for (int i = 0; i < every && !rec.sync_stop; i++) usleep(100000); const int f = __atomic_load_n(&rec.fd, __ATOMIC_ACQUIRE); if (f >= 0) fdatasync(f); }
    return NULL;
}

// the durations of a fragment's pictures from the times of the fields they were made of (`next`: the time of the
// picture after the last); returns the fragment's length
static uint64_t frag_durations(uint32_t *d, const uint64_t *f, int n, uint64_t next, uint32_t dur) {
    uint64_t s = 0;
    for (int i = 0; i < n; i++) { const uint64_t k = (i + 1 < n ? f[i + 1] : next) - f[i]; d[i] = k && k < 0x40000000u ? (uint32_t)k : dur; s += d[i]; }
    return s;
}
typedef struct { double wall, cpu, max; } stage_t;
static void stage_add(stage_t *s, double w0, double w1, double c0, double c1) { s->wall += w1 - w0; s->cpu += c1 - c0; if (w1 - w0 > s->max) s->max = w1 - w0; }

static void *rec_thread(void *arg) {
    (void)arg; dvr_sched("dvr-rec");
    // Every standard is written as 640 x 480 square pixels, 4:3, at its field rate; the field's 720 samples across
    // are the 4:3 width. NTSC: 60000/1001 pictures per second, PAL: 50.
    const int W = DVR_W, H = DVR_H, hs = W, vs = H;
    const int fps_num = rec.pal ? 50 : 60000, fps_den = rec.pal ? 1 : 1001; const uint32_t dur = rec.pal ? 1200 : 1001;
    const int gop = rec.pal ? 25 : 30;                                 // a key picture every half second: seek points, and the most a power cut can cost
    MppCtx ctx = NULL; MppApi *mpi = NULL; MppEncCfg cfg = NULL; MppBufferGroup grp = NULL; MppBuffer fb = NULL;
    int fd = -1, failed = 0, use_rga = 0; char path[320] = ""; pthread_t sth; int have_sync = 0;
    uint32_t qh[QN] = {0}, dh = 0;
    buf_t head = {0}, frag = {0}; nalctx_t nc; memset(&nc, 0, sizeof nc);
    uint32_t sizes[256], durs[256]; uint64_t fseqs[256]; int nfrag = 0; uint32_t seq = 1; uint64_t t_frag = 0; size_t mehd_at = 0; int wrote_header = 0;
    uint64_t fbytes = 0; int nfiles = 1; const char *se = getenv("AA_DVR_SPLIT_MB");
    const uint64_t split_at = (uint64_t)(se && atoi(se) > 0 ? atoi(se) : SPLIT_MB) << 20;
    stage_t st_scale = {0}, st_enc = {0}, st_write = {0}; double loop_max = 0; unsigned qpeak = 0; int npics = 0, nerr = 0;
    buf_t pk = {0}; uint8_t *cpu_field = NULL;
    // Diagnosis (which part of recording costs the receiver what): AA_DVRTEST=1 the queue only, 2 + scaling, 3 + encoder
    // but no file, 5 card writes only (375 kB every 30 fields, no scaling or encoder)
    const int dtest = getenv("AA_DVRTEST") ? atoi(getenv("AA_DVRTEST")) : 0;
    const double cpu0 = clk(CLOCK_THREAD_CPUTIME_ID);
    tasks_t before; tasks_get(&before);
    if (mpp_create(&ctx, &mpi) || mpp_init(ctx, MPP_CTX_ENC, MPP_VIDEO_CodingAVC)) { fprintf(stderr, "dvr: no hardware encoder\n"); goto done; }
    mpp_enc_cfg_init(&cfg); mpi->control(ctx, MPP_ENC_GET_CFG, cfg);
    mpp_enc_cfg_set_s32(cfg, "prep:width", W); mpp_enc_cfg_set_s32(cfg, "prep:height", H);
    mpp_enc_cfg_set_s32(cfg, "prep:hor_stride", hs); mpp_enc_cfg_set_s32(cfg, "prep:ver_stride", vs);
    mpp_enc_cfg_set_s32(cfg, "prep:format", MPP_FMT_YUV420SP);
    // the picture is full-range BT.601: said in the stream (VUI) as well as in the file
    mpp_enc_cfg_set_s32(cfg, "prep:range", MPP_FRAME_RANGE_JPEG);
    mpp_enc_cfg_set_s32(cfg, "prep:colorspace", rec.pal ? MPP_FRAME_SPC_BT470BG : MPP_FRAME_SPC_SMPTE170M);
    mpp_enc_cfg_set_s32(cfg, "prep:colorprim", rec.pal ? MPP_FRAME_PRI_BT470BG : MPP_FRAME_PRI_SMPTE170M);
    mpp_enc_cfg_set_s32(cfg, "prep:colortrc", MPP_FRAME_TRC_SMPTE170M);
    const int bps = rec.mbit * 1000000;
    mpp_enc_cfg_set_s32(cfg, "rc:mode", MPP_ENC_RC_MODE_VBR);
    mpp_enc_cfg_set_s32(cfg, "rc:bps_target", bps); mpp_enc_cfg_set_s32(cfg, "rc:bps_max", bps * 3 / 2); mpp_enc_cfg_set_s32(cfg, "rc:bps_min", bps / 4);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_in_flex", 0); mpp_enc_cfg_set_s32(cfg, "rc:fps_in_num", fps_num); mpp_enc_cfg_set_s32(cfg, "rc:fps_in_denorm", fps_den);
    mpp_enc_cfg_set_s32(cfg, "rc:fps_out_flex", 0); mpp_enc_cfg_set_s32(cfg, "rc:fps_out_num", fps_num); mpp_enc_cfg_set_s32(cfg, "rc:fps_out_denorm", fps_den);
    mpp_enc_cfg_set_s32(cfg, "rc:gop", gop);
    mpp_enc_cfg_set_s32(cfg, "codec:type", MPP_VIDEO_CodingAVC);
    mpp_enc_cfg_set_s32(cfg, "h264:profile", 100); mpp_enc_cfg_set_s32(cfg, "h264:level", 31);
    mpp_enc_cfg_set_s32(cfg, "h264:cabac_en", 1); mpp_enc_cfg_set_s32(cfg, "h264:cabac_idc", 0); mpp_enc_cfg_set_s32(cfg, "h264:trans8x8", 1);
    if (mpi->control(ctx, MPP_ENC_SET_CFG, cfg)) { fprintf(stderr, "dvr: the encoder refused the settings\n"); goto done; }
    { MppEncHeaderMode hm = MPP_ENC_HEADER_MODE_EACH_IDR; mpi->control(ctx, MPP_ENC_SET_HEADER_MODE, &hm); }
    if (mpp_buffer_group_get_internal(&grp, MPP_BUFFER_TYPE_DRM) || mpp_buffer_get(grp, &fb, (size_t)hs * vs * 3 / 2)) { fprintf(stderr, "dvr: no encoder buffer\n"); goto done; }
    if (rga_load()) {                                                  // the queue and the encoder's picture, known to the RGA once
        rgaparam_t ps = {720, SLOT_ROWS, RGA_NV12}, pd = {(uint32_t)hs, (uint32_t)vs, RGA_NV12};
        use_rga = (dh = rga.import_fd(mpp_buffer_get_fd(fb), &pd)) != 0;
        for (int i = 0; i < QN && use_rga; i++) use_rga = (qh[i] = rga.import_fd(mpp_buffer_get_fd(rec.qb[i]), &ps)) != 0;
        if (!use_rga) fprintf(stderr, "dvr: the RGA did not take the buffers, scaling on the CPU\n");
    }
    {
        struct statvfs vf;
        if (statvfs(g_dir, &vf) == 0 && (uint64_t)vf.f_bavail * vf.f_frsize < (uint64_t)MIN_FREE_MB << 20) { fprintf(stderr, "dvr: card full (%s)\n", g_dir); goto done; }
        fd = rec_open(path, sizeof path);
        if (fd < 0) { fprintf(stderr, "dvr: cannot write %s: %s\n", path, strerror(errno)); rec_name[0] = 0; goto done; }
    }
    rec.fd = fd; rec.sync_stop = 0; have_sync = pthread_create(&sth, NULL, sync_thread, NULL) == 0;
    dvr_sched_idle(&before);
    fprintf(stderr, "dvr: recording %s (%d x %d, %d Mbit/s, scaled by the %s)\n", path, W, H, rec.mbit, use_rga ? "RGA" : "CPU");
    rec.state = 1; g_gen++;
    uint8_t *base = mpp_buffer_get_ptr(fb);
    // (On stop the fields still queued are left: with a recorder that has fallen behind that is up to 400 ms, and
    // encoding them would keep the menu thread, which waits in dvr_rec_stop, waiting just as long or longer.)
    while (!rec.stop) {
        if (rec.qr == __atomic_load_n(&rec.qw, __ATOMIC_ACQUIRE)) {
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 100000000; if (ts.tv_nsec >= 1000000000) { ts.tv_nsec -= 1000000000; ts.tv_sec++; }
            sem_timedwait(&rec.sem, &ts); continue;
        }
        const unsigned fill = rec.qw - rec.qr; if (fill > qpeak) qpeak = fill;
        const unsigned k = rec.qr % QN; const uint64_t fno = rec.qtime[k]; const int rows = rec.qrows[k], mir = rec.mirror, flp = rec.flip;
        const double w0 = clk(CLOCK_MONOTONIC), c0 = clk(CLOCK_THREAD_CPUTIME_ID);
        // field -> picture: squeezed to square pixels, twice the lines (what the screen shows)
        if (dtest == 5) { if (npics % 30 == 0) { b_need(&frag, 375000); if (write_all(fd, frag.p, 375000, NULL, 0)) failed = errno; } }   // (test: card writes alone)
        else if (dtest == 1) {}                                        // (test: the queue alone)
        else if (use_rga) {
            rgabuf_t s = rga.wrap(qh[k], 720, rows, 720, SLOT_ROWS, RGA_NV12), d = rga.wrap(dh, W, H, hs, vs, RGA_NV12), none;
            memset(&none, 0, sizeof none);
            const rgarect_t sr = {0, 0, 720, rows}, dr = {0, 0, W, H}, nr = {0, 0, 0, 0};
            const int r = rga.process(s, d, none, sr, dr, nr, RGA_SYNC | (mir && flp ? RGA_ROT_180 : mir ? RGA_FLIP_H : flp ? RGA_FLIP_V : 0));
            if (r != 1 && r != 2) { fprintf(stderr, "dvr: RGA: %s, scaling on the CPU from now on\n", rga.err(r)); use_rga = 0; }
        }
        else {                                                         // (the queue is uncached: one copy out first,
            if (!cpu_field) cpu_field = malloc(SLOT_BYTES);            // reading it in place took 81 ms a picture)
            if (cpu_field) { memcpy(cpu_field, rec.q[k], SLOT_BYTES); scale_cpu(base, hs, vs, cpu_field, rows, mir, flp); }
        }
        __atomic_store_n(&rec.qr, rec.qr + 1, __ATOMIC_RELEASE);
        const double w1 = clk(CLOCK_MONOTONIC), c1 = clk(CLOCK_THREAD_CPUTIME_ID);
        MppFrame frame = NULL; mpp_frame_init(&frame);
        mpp_frame_set_width(frame, (RK_U32)W); mpp_frame_set_height(frame, (RK_U32)H); mpp_frame_set_hor_stride(frame, (RK_U32)hs); mpp_frame_set_ver_stride(frame, (RK_U32)vs);
        mpp_frame_set_fmt(frame, MPP_FMT_YUV420SP); mpp_frame_set_buffer(frame, fb); mpp_frame_set_eos(frame, 0);
        MppPacket pkt = NULL; int got = 0;
        if (dtest == 1 || dtest == 2 || dtest == 5) {}                 // (test: no encoder)
        else if (mpi->encode_put_frame(ctx, frame) == MPP_OK && mpi->encode_get_packet(ctx, &pkt) == MPP_OK && pkt) {
            // The packet is in uncached memory: one copy out with wide loads, then the byte-wise search for the start
            // codes in ordinary memory (searching it in place took 2.5 ms of CPU per picture).
            pk.n = 0; b_put(&pk, mpp_packet_get_pos(pkt), mpp_packet_get_length(pkt));
            mpp_packet_deinit(&pkt);
            nc.sample.n = 0; nc.key = 0;
            nal_split(pk.p, pk.n, nal_take, &nc); got = 1;
        } else nerr++;
        if (dtest == 3) got = 0;                                       // (test: no file)
        mpp_frame_deinit(&frame);
        const double w2 = clk(CLOCK_MONOTONIC), c2 = clk(CLOCK_THREAD_CPUTIME_ID);
        if (got) {
            if (!wrote_header && nc.nsps && nc.npps) {
                head.n = 0; mp4_header(&head, W, H, nc.sps, nc.nsps, nc.pps, nc.npps, dur, rec.pal, &mehd_at);
                if (write_all(fd, head.p, head.n, NULL, 0)) failed = errno; else { wrote_header = 1; fbytes += head.n; }
            }
            if (wrote_header && nc.sample.n) {
                if ((nc.key && nfrag) || nfrag == 256) {              // a new group starts: the one before goes to the card
                    const uint64_t len = frag_durations(durs, fseqs, nfrag, fno, dur);
                    head.n = 0; mp4_fragment_head(&head, seq++, t_frag, durs, sizes, nfrag, (uint32_t)frag.n);
                    if (write_all(fd, head.p, head.n, frag.p, frag.n)) failed = errno;
                    fbytes += head.n + frag.n; frag.n = 0; nfrag = 0; t_frag += len;
                    if (!failed && nc.key && fbytes >= split_at) {     // (the file full: on in a new one from this key picture)
                        uint8_t be[8]; for (int i = 0; i < 8; i++) be[i] = (uint8_t)(t_frag >> (56 - 8 * i));
                        if (pwrite(fd, be, 8, (off_t)mehd_at) != 8) failed = errno;
                        char old[320]; snprintf(old, sizeof old, "%s", path);
                        __atomic_store_n(&rec.fd, -1, __ATOMIC_RELEASE); fdatasync(fd); close(fd);
                        fd = failed ? -1 : rec_open(path, sizeof path);
                        if (fd < 0) { if (!failed) failed = errno; fprintf(stderr, "dvr: %s full, no next file (%s): recording stopped\n", old, strerror(failed)); rec_name[0] = 0; }
                        else {
                            __atomic_store_n(&rec.fd, fd, __ATOMIC_RELEASE); nfiles++; g_gen++;
                            fprintf(stderr, "dvr: %s full (%llu MiB): the recording goes on in %s\n", old, (unsigned long long)(fbytes >> 20), path);
                            seq = 1; t_frag = 0; fbytes = 0;
                            head.n = 0; mp4_header(&head, W, H, nc.sps, nc.nsps, nc.pps, nc.npps, dur, rec.pal, &mehd_at);
                            if (write_all(fd, head.p, head.n, NULL, 0)) failed = errno; else fbytes = head.n;
                        }
                    }
                }
                if (nfrag || nc.key) { fseqs[nfrag] = fno; sizes[nfrag++] = (uint32_t)nc.sample.n; b_put(&frag, nc.sample.p, nc.sample.n); rec.frames++; }
            }
        }
        const double w3 = clk(CLOCK_MONOTONIC), c3 = clk(CLOCK_THREAD_CPUTIME_ID);
        stage_add(&st_scale, w0, w1, c0, c1); stage_add(&st_enc, w1, w2, c1, c2); stage_add(&st_write, w2, w3, c2, c3);
        if (w3 - w0 > loop_max) loop_max = w3 - w0;
        npics++;
        if (!failed && npics % 300 == 0) {                            // (~5 s: the card's room)
            struct statvfs vf;
            if (statvfs(g_dir, &vf) == 0 && (uint64_t)vf.f_bavail * vf.f_frsize < (uint64_t)STOP_FREE_MB << 20) { fprintf(stderr, "dvr: the card is nearly full (%s): recording stopped\n", g_dir); break; }
        }
        if (failed) { fprintf(stderr, "dvr: writing %s failed (%s): recording stopped\n", path, strerror(failed)); rec.stop = 1; break; }
    }
    if (fd >= 0 && nfrag && !failed) {
        const uint64_t len = frag_durations(durs, fseqs, nfrag, fseqs[nfrag - 1] + dur, dur);
        head.n = 0; mp4_fragment_head(&head, seq++, t_frag, durs, sizes, nfrag, (uint32_t)frag.n);
        if (write_all(fd, head.p, head.n, frag.p, frag.n)) failed = errno; else t_frag += len;
    }
    if (fd >= 0 && wrote_header && !failed) {                         // the length, for players and for the list (not after
        uint8_t be[8]; for (int i = 0; i < 8; i++) be[i] = (uint8_t)(t_frag >> (56 - 8 * i));  // a write error: then it is counted)
        if (pwrite(fd, be, 8, (off_t)mehd_at) != 8) failed = errno;
    }
done:
    if (have_sync) { rec.sync_stop = 1; pthread_join(sth, NULL); }
    if (fd >= 0) {
        fdatasync(fd); close(fd);
        if (!wrote_header) unlink(path);                              // (not one picture: no empty file in the list)
        const double n = npics ? npics : 1;
        if (nfiles > 1) fprintf(stderr, "dvr: the recording is in %d files\n", nfiles);
        fprintf(stderr, "dvr: %s closed, %d pictures, %d fields not taken%s; per picture (ms, wall / CPU): scale %.2f / %.2f, encode %.2f / %.2f, write %.2f / %.2f; "
                "thread CPU %.2f ms per picture; slowest picture %.1f ms (scale %.1f, encode %.1f, write %.1f); queue peak %u of %d; encoder errors %d; scaled by the %s\n",
                path, rec.frames, rec.dropped, failed ? ", ended by a write error" : "",
                st_scale.wall * 1e3 / n, st_scale.cpu * 1e3 / n, st_enc.wall * 1e3 / n, st_enc.cpu * 1e3 / n, st_write.wall * 1e3 / n, st_write.cpu * 1e3 / n,
                (clk(CLOCK_THREAD_CPUTIME_ID) - cpu0) * 1e3 / n, loop_max * 1e3, st_scale.max * 1e3, st_enc.max * 1e3, st_write.max * 1e3, qpeak, QN, nerr, use_rga ? "RGA" : "CPU");
    }
    for (int i = 0; i < QN; i++) if (qh[i]) rga.release(qh[i]);
    if (dh) rga.release(dh);
    if (fb) mpp_buffer_put(fb);
    if (grp) mpp_buffer_group_put(grp);
    if (cfg) mpp_enc_cfg_deinit(cfg);
    if (ctx) { mpi->reset(ctx); mpp_destroy(ctx); }
    free(head.p); free(frag.p); free(nc.sample.p); free(pk.p); free(cpu_field);
    rec_name[0] = 0; rec.stop = 1; rec.state = -1; g_gen++;
    return NULL;
}
static int rec_joinable;
static int rec_join_ms(int ms);
int dvr_rec_start(int mbit, int pal) {
    if (dvr_rec_active()) return 0;
    if (rec_joinable && rec_join_ms(0)) { fprintf(stderr, "dvr: the last recording is still being closed: not started\n"); return -1; }
    if (!rec.q[QN - 1]) {                                              // (once; kept for the next recording)
        if (!rec.qgrp && mpp_buffer_group_get_internal(&rec.qgrp, MPP_BUFFER_TYPE_DRM)) { rec.qgrp = NULL; fprintf(stderr, "dvr: no buffer group for the queue\n"); return -1; }
        for (int i = 0; i < QN; i++) if (!rec.q[i]) {
            if (mpp_buffer_get(rec.qgrp, &rec.qb[i], SLOT_BYTES)) { fprintf(stderr, "dvr: no memory for the queue\n"); return -1; }
            rec.q[i] = mpp_buffer_get_ptr(rec.qb[i]);
        }
        sem_init(&rec.sem, 0, 0);
    }
    while (sem_trywait(&rec.sem) == 0) {}
    rec.stop = 0; rec.qw = rec.qr = 0; rec.frames = 0; rec.ticks = 0; rec.dropped = 0; rec.mbit = mbit < 1 ? 6 : mbit > 20 ? 20 : mbit; rec.pal = pal;
    rec.state = 0;
    if (pthread_create(&rec.th, NULL, rec_thread, NULL)) { rec.state = -1; return -1; }
    rec_joinable = 1;
    for (int i = 0; i < 300 && rec.state == 0; i++) usleep(10000);   // until the encoder is up (or gave up)
    if (rec.state == 0) fprintf(stderr, "dvr: the recorder is not up after 3 s\n");
    return rec.state == 1 ? 0 : -1;
}
// (flight safety: the menu thread stops recordings and waits here. A card that hangs in a write (seen: SD writes of
// seconds) held the menu that long. Now at most AA_DVR_STOP_MS (3000) ms: the recorder then finishes on its own, and
// the next start or the exit (dvr_rec_finish) waits for it)
static int rec_join_ms(int ms) {
    if (!rec_joinable) return 0;
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000; ts.tv_nsec += (long)(ms % 1000) * 1000000; if (ts.tv_nsec >= 1000000000) { ts.tv_nsec -= 1000000000; ts.tv_sec++; }
    if (ms < 0 ? pthread_join(rec.th, NULL) : pthread_timedjoin_np(rec.th, NULL, &ts)) return -1;
    rec_joinable = 0; return 0;
}
void dvr_rec_stop(void) {
    if (!rec_joinable) return;
    rec.stop = 1; sem_post(&rec.sem);
    const char *e = getenv("AA_DVR_STOP_MS"); const int ms = e ? atoi(e) : 3000;
    if (rec_join_ms(ms)) fprintf(stderr, "dvr: the recorder has not finished after %d ms (the card?): it closes its file on its own\n", ms);
}
void dvr_rec_finish(void) { if (rec_joinable) { rec.stop = 1; sem_post(&rec.sem); rec_join_ms(-1); } }
int  dvr_rec_active(void) { return rec.state == 1 && !rec.stop; }
int  dvr_rec_seconds(void) { return (int)(rec.ticks / TIMESCALE); }

// ---- playback ----------------------------------------------------------------------------------------------------
static struct {
    volatile int on, stop, paused, seek_to, pos, total; pthread_t th; int joinable;
    char path[320]; dvr_frame_cb cb; void *user; mp4_t m;
} pl;

// pacing: the time between two pictures handed out (seeks and pauses excluded)
typedef struct { double last, imin, imax, isum, last_dur; int nint, late, shown, bad; } pstat_t;
// a decoded frame: to the application if it is a picture; 1 = handed out
static int show(MppCtx ctx, MppApi *mpi, MppFrame fr, pstat_t *ps) {
    if (mpp_frame_get_info_change(fr)) { mpi->control(ctx, MPP_DEC_SET_INFO_CHANGE_READY, NULL); return 0; }
    if (mpp_frame_get_errinfo(fr)) { ps->bad++; return 0; }
    if (mpp_frame_get_discard(fr) || !mpp_frame_get_buffer(fr)) return 0;
    const uint8_t *b = mpp_buffer_get_ptr(mpp_frame_get_buffer(fr));
    const int hs = (int)mpp_frame_get_hor_stride(fr), vs = (int)mpp_frame_get_ver_stride(fr);
    const double now = clk(CLOCK_MONOTONIC);
    if (ps->last > 0) { const double d = now - ps->last; ps->isum += d; ps->nint++; if (d < ps->imin) ps->imin = d; if (d > ps->imax) ps->imax = d; if (d > 1.5 * ps->last_dur) ps->late++; }
    ps->last = now; ps->shown++;
    pl.cb(pl.user, b, hs, b + (size_t)hs * (size_t)vs, hs, (int)mpp_frame_get_width(fr), (int)mpp_frame_get_height(fr));
    return 1;
}
static void pace(struct timespec *next, double secs) {
    next->tv_nsec += (long)(secs * 1e9); while (next->tv_nsec >= 1000000000) { next->tv_nsec -= 1000000000; next->tv_sec++; }
    clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, next, NULL);
}
static void *play_thread(void *arg) {
    (void)arg; dvr_sched("dvr-play");
    MppCtx ctx = NULL; MppApi *mpi = NULL; FILE *f = fopen(pl.path, "rb");
    buf_t au = {0};
    pstat_t ps = {.imin = 1e9, .last_dur = (double)pl.m.dur / TIMESCALE};
    const double cpu0 = clk(CLOCK_THREAD_CPUTIME_ID);
    tasks_t before; tasks_get(&before);
    if (!f || mpp_create(&ctx, &mpi) || mpp_init(ctx, MPP_CTX_DEC, MPP_VIDEO_CodingAVC)) { fprintf(stderr, "dvr: cannot play %s\n", pl.path); goto done; }
    { RK_U32 one = 1; mpi->control(ctx, MPP_DEC_SET_IMMEDIATE_OUT, &one); }
    dvr_sched_idle(&before);
    struct timespec next; clock_gettime(CLOCK_MONOTONIC, &next);
    int i = 0;
    while (!pl.stop && i < pl.m.n) {
        if (pl.seek_to >= 0) {                                        // to the key picture at or before the wanted second
            const uint64_t want = (uint64_t)pl.seek_to * TIMESCALE; pl.seek_to = -1;
            int lo = 0, hi = pl.m.n - 1;                               // the last picture that starts at or before it
            while (lo < hi) { const int mid = (lo + hi + 1) / 2; if (pl.m.s[mid].t <= want) lo = mid; else hi = mid - 1; }
            while (lo > 0 && !pl.m.s[lo].key) lo--;
            i = lo; mpi->reset(ctx); clock_gettime(CLOCK_MONOTONIC, &next); ps.last = 0;
        } else if (pl.paused) { usleep(20000); clock_gettime(CLOCK_MONOTONIC, &next); ps.last = 0; continue; }
        const smp_t *s = &pl.m.s[i];
        au.n = 0;
        if (s->key) { b_u32(&au, 1); b_put(&au, pl.m.sps, (size_t)pl.m.nsps); b_u32(&au, 1); b_put(&au, pl.m.pps, (size_t)pl.m.npps); }
        const size_t at = au.n; b_need(&au, s->size);
        if (fseeko(f, (off_t)s->off, SEEK_SET) || fread(au.p + at, 1, s->size, f) != s->size) break;
        au.n += s->size;
        for (size_t q = at; q + 4 <= au.n; ) { const uint32_t l = r32(au.p + q); au.p[q] = 0; au.p[q + 1] = 0; au.p[q + 2] = 0; au.p[q + 3] = 1; q += 4 + (size_t)l; }   // lengths -> start codes
        MppPacket pkt = NULL; mpp_packet_init(&pkt, au.p, au.n); mpp_packet_set_pts(pkt, i);
        int sent = 0, tries = 0;
        while (!pl.stop && tries++ < 200) {
            if (!sent && mpi->decode_put_packet(ctx, pkt) == MPP_OK) sent = 1;
            MppFrame fr = NULL;
            if (mpi->decode_get_frame(ctx, &fr) == MPP_OK && fr) {
                const int r = show(ctx, mpi, fr, &ps);
                mpp_frame_deinit(&fr);
                if (r && sent) break;
                continue;
            }
            if (sent && tries > 3) break;                             // (the decoder keeps a picture or two back at times)
            usleep(1000);
        }
        mpp_packet_deinit(&pkt);
        ps.last_dur = (double)s->dur / TIMESCALE;                      // each picture for as long as it lasts in the file
        pl.pos = (int)((s->t + s->dur) / TIMESCALE); i++;
        pace(&next, ps.last_dur);
    }
    if (!pl.stop && i >= pl.m.n) {                                    // the end: the pictures the decoder still holds
        MppPacket e = NULL; mpp_packet_init(&e, NULL, 0); mpp_packet_set_eos(e);
        for (int t = 0; t < 50 && mpi->decode_put_packet(ctx, e) != MPP_OK; t++) usleep(2000);
        mpp_packet_deinit(&e);
        for (int t = 0; t < 100 && !pl.stop; t++) {
            MppFrame fr = NULL;
            if (mpi->decode_get_frame(ctx, &fr) != MPP_OK || !fr) { usleep(2000); continue; }
            const int eos = mpp_frame_get_eos(fr), r = show(ctx, mpi, fr, &ps);
            mpp_frame_deinit(&fr);
            if (r) pace(&next, ps.last_dur);
            if (eos) break;
        }
    }
    fprintf(stderr, "dvr: played %d pictures of %d (%s); interval ms mean %.2f min %.2f max %.2f, %d late (> 1.5 periods); %d with errors; %.2f ms of CPU per picture\n",
            ps.shown, pl.m.n, pl.stop ? "stopped" : "end", ps.nint ? ps.isum * 1e3 / ps.nint : 0.0, ps.nint ? ps.imin * 1e3 : 0.0, ps.imax * 1e3, ps.late, ps.bad,
            ps.shown ? (clk(CLOCK_THREAD_CPUTIME_ID) - cpu0) * 1e3 / ps.shown : 0.0);
done:
    if (ctx) { mpi->reset(ctx); mpp_destroy(ctx); }
    if (f) fclose(f);
    free(au.p); free(pl.m.s); pl.m.s = NULL;
    pl.on = 0;
    return NULL;
}
int dvr_play_start(const char *name, dvr_frame_cb cb, void *user) {
    dvr_play_stop();
    if (!is_ours(name) || strchr(name, '/')) return -1;
    snprintf(pl.path, sizeof pl.path, "%s/%s", g_dir, name);
    if (mp4_scan(pl.path, &pl.m, 1) || pl.m.n < 1) { free(pl.m.s); pl.m.s = NULL; return -1; }
    pl.cb = cb; pl.user = user; pl.stop = 0; pl.paused = 0; pl.seek_to = -1; pl.pos = 0;
    pl.total = (int)(pl.m.total / TIMESCALE);
    pl.on = 1;
    if (pthread_create(&pl.th, NULL, play_thread, NULL)) { pl.on = 0; free(pl.m.s); pl.m.s = NULL; return -1; }
    pl.joinable = 1;
    return 0;
}
void dvr_play_stop(void) { if (!pl.joinable) return; pl.stop = 1; pthread_join(pl.th, NULL); pl.joinable = 0; pl.on = 0; }
void dvr_play_pause(int on) { pl.paused = on != 0; }
void dvr_play_seek(int rel) { if (!pl.on) return; int t = pl.pos + rel; if (t < 0) t = 0; if (t > pl.total) t = pl.total; pl.seek_to = t; pl.pos = t; }
int  dvr_play_active(void) { return pl.on; }
int  dvr_play_paused(void) { return pl.paused; }
int  dvr_play_seconds(void) { return pl.pos; }
int  dvr_play_total(void) { return pl.total; }
#endif
