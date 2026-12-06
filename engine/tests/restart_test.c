// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The engine started and stopped again and again in one process (make apptest), as kestrel-gnd does (HD and analog in
// one program). aa_engine.c is compiled in here with a stand-in for the radio: the radio library's calls answered
// here, and the sample socket a socket pair that a feeder thread fills with the frames of a raw stream recording
// (the format build/rxfile replays). Runs:
//   0  a start that fails after connecting (no radio): -1, the radio let go again, aa_stop() harmless
//   1  the recording's first frames one by one (each demodulated and tracked before the next), then aa_stop twice
//   2  the frames as fast as the threads take them, aa_stop in the middle (blocks in flight), a start while running
//   3  as run 1 (with AA_WAKE=1): the same fields as run 1, bit for bit
//   4  free-running, then the radio silent for 1.2 s (the stream stall guard): fields go on (the no-signal picture),
//      the status says stalled and not locked, the stream is asked for again after 1 s; when the frames come again,
//      not stalled
// Checked: when a run sets the stream going, nothing of the run before is left (sequence counters, queue, threads,
// socket, demodulator); every thread is joined exactly once; every connect has its disconnect and every sample
// socket is closed. No recording given: frames made of noise (only the bookkeeping is checked then).
//   restart_test [REC.bin [frames]]        exit status 0 when every check passes
//   restart_test REC.bin frames --one      run 1 only: prints its fields' hash (to compare engine versions)
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

// the engine's calls that reach the system, seen here first
static int test_join(pthread_t t, void **ret);
static int test_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
static int test_ioctl(int fd, unsigned long req, ...);
static ssize_t test_read(int fd, void *buf, size_t n);
#define pthread_join test_join
#define pthread_create test_create
#define ioctl test_ioctl
#define read test_read
#include "aa_engine.c"
#undef pthread_join
#undef pthread_create
#undef ioctl
#undef read

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- threads: each created one joined exactly once ----------------------------------------------------------------
static pthread_mutex_t tm = PTHREAD_MUTEX_INITIALIZER;
static pthread_t live[64]; static int n_live, n_created, n_joined;
static int test_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg) {
    const int r = pthread_create(t, a, fn, arg);
    if (!r) { pthread_mutex_lock(&tm); if (n_live < 64) live[n_live++] = *t; n_created++; pthread_mutex_unlock(&tm); }
    return r;
}
static int test_join(pthread_t t, void **ret) {
    pthread_mutex_lock(&tm);
    int k = -1;
    for (int i = 0; i < n_live; i++) if (pthread_equal(live[i], t)) k = i;
    if (k >= 0) live[k] = live[--n_live];
    pthread_mutex_unlock(&tm);
    if (k < 0) { fails++; printf("FAIL: a thread joined that is not running (joined twice, or never made)\n"); return ESRCH; }
    n_joined++;
    return pthread_join(t, ret);
}

// ---- the radio --------------------------------------------------------------------------------------------------
static struct { int x; } the_host_, the_dev_, the_handle_;
static int n_connect, n_disconnect, no_radio, attached_fd = -1, feed_fd = -1, n_sockets_open;
int bb_host_connect(bb_host_t **h, const char *addr, int port) { (void)addr; (void)port; *h = (bb_host_t *)&the_host_; n_connect++; return 0; }
int bb_host_disconnect(bb_host_t *h) { CHECK(h == (bb_host_t *)&the_host_, "disconnect of another host"); n_disconnect++; return 0; }
int bb_dev_getlist(bb_host_t *h, bb_dev_list_t **pl) { (void)h; bb_dev_list_t *l = calloc(2, sizeof *l); if (!l) return -1; l[0] = (bb_dev_t *)&the_dev_; *pl = l; return 1; }
int bb_dev_freelist(bb_dev_list_t *pl) { free(pl); return 0; }
bb_dev_handle_t *bb_dev_open(bb_dev_t *d) { return no_radio || d != (bb_dev_t *)&the_dev_ ? NULL : (bb_dev_handle_t *)&the_handle_; }
int bb_ioctl_ex(bb_dev_handle_t *d, uint32_t req, const void *in, void *out, int to) { (void)d; (void)req; (void)in; (void)out; (void)to; return 0; }
void arlink_set_heartbeat(int ms) { (void)ms; }
int arlink_devfd(void) { return 1000; }
int arlink_post(uint32_t req, const void *in, uint32_t n) { (void)req; (void)in; (void)n; return 0; }
static int test_ioctl(int fd, unsigned long req, ...) {
    if (fd != 1000 || req != ARLINK_IOC_SOCK_ATTACH) { errno = ENOTTY; return -1; }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv)) return -1;
    attached_fd = sv[0]; feed_fd = sv[1]; n_sockets_open++;
    return sv[0];
}
static volatile int reads_entered;
static ssize_t test_read(int fd, void *buf, size_t n) { __atomic_add_fetch(&reads_entered, 1, __ATOMIC_SEQ_CST); return read(fd, buf, n); }

// the recording, as the radio's frames (struct arlink_sock_rec, the 46-byte frame header, the lines)
typedef struct { uint8_t *b; size_t n; } frame_t;
static frame_t *fr; static int n_fr;
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static frame_t make_frame(const uint32_t h[8], const uint8_t *lines) {
    frame_t f; f.n = sizeof(struct arlink_sock_rec) + 46 + 32 * (size_t)h[2]; f.b = calloc(1, f.n);
    uint8_t *p = f.b + sizeof(struct arlink_sock_rec);
    memcpy(p, "AAS3", 4); put32(p + 4, h[1]); put32(p + 8, h[2]); put32(p + 12, h[3]); put32(p + 16, h[4]); put32(p + 20, h[5]);
    p[24] = (uint8_t)h[6]; p[25] = (uint8_t)(h[6] >> 8); p[26] = (uint8_t)(h[6] >> 16); p[27] = 1; put32(p + 28, h[7]);
    memcpy(p + 46, lines, 32 * (size_t)h[2]);
    return f;
}
static void load(const char *path, int max) {
    fr = calloc((size_t)max, sizeof *fr);
    FILE *f = path ? fopen(path, "rb") : NULL;
    if (path && !f) { perror(path); exit(2); }
    static uint8_t ln[253 * 32]; uint32_t h[8];
    uint32_t end = 1000000;
    while (n_fr < max) {
        if (f) {
            if (fread(h, 4, 8, f) != 8 || h[0] != 0x33524141u || h[2] > 253 || fread(ln, 32, h[2], f) != h[2]) break;
        } else {                                     // noise: 170 lines of 15 I/Q reads, a frame every 0.38 ms
            h[0] = 0x33524141u; h[1] = (uint32_t)n_fr; h[2] = 170; end += 152000; h[3] = end; h[4] = end - 150000; h[5] = 0; h[6] = 27; h[7] = 0;
            for (int i = 0; i < 170 * 16; i++) { const uint16_t v = (uint16_t)rand(); memcpy(ln + 2 * i, &v, 2); }
            for (int l = 0; l < 170; l++) { const uint16_t st = (uint16_t)(l * 892); memcpy(ln + 32 * l, &st, 2); }
        }
        fr[n_fr++] = make_frame(h, ln);
    }
    if (f) fclose(f);
}

// the feeder: started by "stream on", stopped (and the socket's far end closed) by "stream off"
static pthread_t feeder_th; static volatile int feed_on, feed_paced, feed_pause; static int feed_upto, have_feeder, n_rerequest;
static void *feeder(void *arg) {
    (void)arg;
    const int fd = feed_fd;
    static uint8_t tmp[sizeof(struct arlink_sock_rec) + 46 + 32 * 253];
    const uint8_t *h0 = fr[0].b + sizeof(struct arlink_sock_rec), *hn = fr[n_fr - 1].b + sizeof(struct arlink_sock_rec);
    const uint32_t span = le32(hn + 12) - le32(h0 + 12) + 152000;     // (free-running: the recording again and again, stamps going on)
    while (feed_on && feed_paced && !reads_entered) usleep(100);      // (one by one: the reader in its first read() first)
    for (int k = 0; feed_on && (feed_paced ? k < feed_upto : 1); k++) {
        const frame_t *f = &fr[k % n_fr];
        if (feed_paced) {
            // one by one: the reader back in read() after the frame before, everything it queued tracked
            const int r0 = reads_entered;
            if (send(fd, f->b, f->n, 0) < 0) break;
            while (feed_on && !(reads_entered > r0 && __atomic_load_n(&tail_seq, __ATOMIC_ACQUIRE) == __atomic_load_n(&head_seq, __ATOMIC_ACQUIRE))) usleep(20);
        } else {
            while (feed_pause && feed_on) usleep(1000);                  // (run 4: the radio silent)
            memcpy(tmp, f->b, f->n);
            uint8_t *p = tmp + sizeof(struct arlink_sock_rec); const uint32_t add = span * (uint32_t)(k / n_fr);
            put32(p + 4, (uint32_t)k); put32(p + 12, le32(p + 12) + add); put32(p + 16, le32(p + 16) + add);
            for (uint32_t l = 0; l < le32(p + 8); l++) { uint8_t *s_ = p + 46 + 32 * l; const uint16_t st = (uint16_t)(s_[0] | s_[1] << 8); const uint16_t v = (uint16_t)(st + add); s_[0] = (uint8_t)v; s_[1] = (uint8_t)(v >> 8); }
            if (send(fd, tmp, f->n, MSG_DONTWAIT) < 0) { if (errno != EAGAIN) break; usleep(100); k--; }
        }
    }
    return NULL;
}
static int run_no;
static void stream_on(void) {
    // the run starts afresh: checked where the engine has set itself up and is about to start its threads
    CHECK(head_seq == 0 && job_seq == 0 && tail_seq == 0, "run %d: sequence counters left from the run before (%llu %llu %llu)", run_no,
          (unsigned long long)head_seq, (unsigned long long)job_seq, (unsigned long long)tail_seq);
    int busy = 0; for (int i = 0; i < QN; i++) busy += q[i].state != 0;
    CHECK(!busy, "run %d: %d blocks of the run before still in the queue", run_no, busy);
    CHECK(n_live == 0, "run %d: %d threads of the run before still there", run_no, n_live);
    CHECK(r_frames == 0 && r_dropped == 0 && cur_gain == -1 && !scan.active, "run %d: counters / gain / search left from the run before", run_no);
    CHECK(n_sockets_open == 1, "run %d: %d sample sockets open", run_no, n_sockets_open);
    feed_on = 1; have_feeder = pthread_create(&feeder_th, NULL, feeder, NULL) == 0;
}
static void stream_off(void) {
    feed_on = 0;
    if (have_feeder) { pthread_join(feeder_th, NULL); have_feeder = 0; }
    if (feed_fd >= 0) { close(feed_fd); feed_fd = -1; }   // (the reader's read() returns)
}
int arlink_request(uint32_t req, const void *in, uint32_t n, void *out, uint32_t cap, uint32_t *got, int to) {
    (void)n; (void)out; (void)cap; (void)to; *got = 0;
    if (req == 0x0c5a0045) { if (((const uint8_t *)in)[0] && feed_on) n_rerequest++; else if (((const uint8_t *)in)[0]) stream_on(); else stream_off(); }   // (on again while on: the stall guard asking)
    return 0;
}
// (the engine closes its end; the far end is ours)
static int socket_closed(int fd) { return fd < 0 || (fcntl(fd, F_GETFD) < 0 && errno == EBADF); }

// ---- the application ----------------------------------------------------------------------------------------------
static uint64_t hash = 1469598103934665603ull; static int n_fields;
static void hb(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) { hash ^= p[i]; hash *= 1099511628211ull; } }
static void on_field(void *u, const uint8_t *luma, int lines, int pal, double line_us, int parity, uint64_t no) {
    (void)u; (void)pal; (void)line_us; (void)parity; (void)no;
    hb(luma, (size_t)lines * AA_COLS);
    const uint8_t *c = aa_field_chroma(); if (c) hb(c, (size_t)lines * AA_COLS);
    n_fields++;
}
static int start(void) {
    aa_config_t c; aa_config_default(&c);
    const aa_sink_t s = {on_field, NULL, NULL};
    run_no++;
    return aa_start(&c, &s);
}
static void stopped(int run) {
    CHECK(n_live == 0, "run %d: %d threads still there after aa_stop", run, n_live);
    CHECK(n_connect == n_disconnect, "run %d: %d connects, %d disconnects", run, n_connect, n_disconnect);
    CHECK(socket_closed(attached_fd), "run %d: the sample socket is still open after aa_stop", run);
    CHECK(!aa_running(), "run %d: aa_running() after aa_stop", run);
    if (socket_closed(attached_fd)) n_sockets_open = 0;
}
static void paced(int frames, uint64_t *h, int *nf) {
    hash = 1469598103934665603ull; n_fields = 0;
    feed_paced = 1; feed_upto = frames;
    CHECK(start() == 0, "run %d: aa_start failed", run_no);
    while (have_feeder && feed_on && pthread_tryjoin_np(feeder_th, NULL) == EBUSY) usleep(1000);
    have_feeder = 0;
    *h = hash; *nf = n_fields;
}

int main(int argc, char **argv) {
    setenv("ANALOGRX_NOPIN", "1", 1); setenv("ANALOGRX_NORT", "1", 1);   // (the box's cores and priorities: not here)
    unsetenv("AA_WAKE");
    setenv("AA_STALL_MS", "0", 1);                                   // (runs 0 - 3: the reader as before; run 4 the stall guard)
    const int frames = argc > 2 ? atoi(argv[2]) : 1200;
    load(argc > 1 ? argv[1] : NULL, frames > 0 ? frames : 1200);
    if (argc > 3 && !strcmp(argv[3], "--one")) {
        uint64_t h; int nf; paced(n_fr, &h, &nf); aa_stop();
        printf("run 1: %d frames, %d fields, hash %016llx\n", n_fr, nf, (unsigned long long)h);
        return fails ? 1 : 0;
    }
    // the step-length write's plan (step_len_plan): a shorter length never goes out un-held where the radio could take it
    // in the step's last ticks
    {
        CHECK(step_len_plan(25912, 25913, 0, 0, 0, -1) == 0, "step length: a longer one must go out at once");
        CHECK(step_len_plan(25912, 25911, 0, 14.5, 0, 5000) == -1, "step length: shorter without a vertical lock must be held");
        CHECK(step_len_plan(25912, 25911, 1, 14.5, 0, -1) == -1 && step_len_plan(25912, 25911, 1, 14.5, 0, 1e6) == -1, "step length: shorter without a recent hole must be held");
        CHECK(step_len_plan(25912, 25911, 1, 14.5, 0, 5000) == 0, "step length: one count shorter 5 ms after the restart, hole at line 14.5: at once");
        CHECK(step_len_plan(25912, 25911, 1, 12.0, 0, 5000) == -1 && step_len_plan(25912, 25911, 1, 9.0, 0, 5000) == -1, "step length: hole next to field line 10 must be held");
        CHECK(step_len_plan(25912, 25762, 1, 100.0, 0, 5000) == 0 && step_len_plan(25912, 25762, 1, 11.2, 0, 5000) == -1, "step length: a walk's 150 counts");
        const int w = step_len_plan(25912, 25911, 1, 14.5, 0, 15000), w0 = step_len_plan(25912, 25911, 1, 14.5, 0, 100);
        CHECK(w > 1600 && w < 2500, "step length: 15 ms into the step must wait for the restart (%d us)", w);
        CHECK(w0 > 0 && w0 <= 400, "step length: right at the restart must wait a little (%d us)", w0);
        CHECK(step_len_plan(31088, 25912, 1, 100.0, 1, 5000) == 0 && step_len_plan(31088, 25912, 1, 100.0, 1, 14000) > 0 && step_len_plan(31088, 25912, 1, 40.0, 1, 5000) == -1, "step length: PAL to NTSC");
        // every moment of the step: an un-held go-ahead only where the count stays below the new length for 3 ms more
        int bad = 0;
        for (int nd = 20000; nd < 25912; nd += 97) for (double el = 0; el < 40000; el += 37.0) {
            if (step_len_plan(25912, (uint32_t)nd, 1, 150.0, 0, el) != 0) continue;
            const double per = 25912 * 0.6409 + 76.4, ph = fmod(el, per);
            if (ph + 3000.0 > nd * 0.6409) bad++;
        }
        CHECK(!bad, "step length: %d un-held go-aheads within 3 ms of the new length", bad);
    }
    // 0: no radio after connecting
    no_radio = 1; run_no++;
    { aa_config_t c; aa_config_default(&c); const aa_sink_t s = {on_field, NULL, NULL}; CHECK(aa_start(&c, &s) == -1, "run 0: started without a radio"); }
    no_radio = 0;
    CHECK(n_connect == 1 && n_disconnect == 1, "run 0: the radio not let go (%d connects, %d disconnects)", n_connect, n_disconnect);
    CHECK(!aa_running(), "run 0: aa_running() after a failed start");
    aa_stop(); stopped(0);
    // 1: frame by frame
    uint64_t h1, h3; int nf1, nf3;
    paced(n_fr, &h1, &nf1);
    aa_stop(); aa_stop(); stopped(1);
    printf("run 1: %d frames, %d fields, hash %016llx\n", n_fr, nf1, (unsigned long long)h1);
    CHECK(n_fr < 600 || nf1 > 0 || argc < 2, "run 1: no fields from the recording");
    // 2: free-running, stopped with blocks in flight; a second start meanwhile refused
    feed_paced = 0; n_fields = 0;
    CHECK(start() == 0, "run 2: aa_start failed");
    usleep(300000);
    CHECK(aa_start(&cfg, &sink) == -1, "run 2: a second aa_start while running was taken");
    const uint64_t hs = head_seq, ts = tail_seq;
    aa_stop();
    int left = 0; for (int i = 0; i < QN; i++) left += q[i].state != 0;
    printf("run 2: %llu blocks queued, %llu tracked, %d left in the queue at aa_stop, %d fields\n", (unsigned long long)hs, (unsigned long long)ts, left, n_fields);
    CHECK(hs > 0, "run 2: no blocks");
    stopped(2);
    // 3: frame by frame again, with the futex wake-ups: the same pictures as run 1
    setenv("AA_WAKE", "1", 1);
    paced(n_fr, &h3, &nf3);
    aa_stop(); stopped(3);
    unsetenv("AA_WAKE");
    printf("run 3: %d frames, %d fields, hash %016llx\n", n_fr, nf3, (unsigned long long)h3);
    CHECK(h3 == h1 && nf3 == nf1, "run 3: other pictures than run 1 (%d fields %016llx, run 1 %d %016llx)", nf3, (unsigned long long)h3, nf1, (unsigned long long)h1);
    // 4: the radio silent for 1.2 s in a free-running stream
    unsetenv("AA_STALL_MS"); feed_paced = 0; feed_pause = 0; n_fields = 0;
    CHECK(start() == 0, "run 4: aa_start failed");
    usleep(500000);
    aa_status_t st4; aa_get_status(&st4);
    CHECK(!st4.stalled, "run 4: stalled while the frames come");
    feed_pause = 1; usleep(300000);
    const int nf_a = n_fields; usleep(900000); const int nf_b = n_fields;
    aa_get_status(&st4);
    printf("run 4: radio silent: %d fields in 0.9 s, stalled %d, locked %d, stalls %llu, stream asked again %d\n", nf_b - nf_a, st4.stalled, st4.locked, (unsigned long long)st4.stalls, n_rerequest);
    CHECK(st4.stalled && !st4.locked && st4.stalls == 1, "run 4: the silent radio not seen (stalled %d locked %d stalls %llu)", st4.stalled, st4.locked, (unsigned long long)st4.stalls);
    CHECK(n_rerequest >= 1, "run 4: the stream not asked for again in 1.2 s of silence");
    CHECK(nf_b - nf_a >= 30, "run 4: only %d fields in 0.9 s without the radio: the picture stood still", nf_b - nf_a);
    feed_pause = 0; usleep(500000);
    aa_get_status(&st4); const int nf_c = n_fields; usleep(300000);
    printf("run 4: the radio back: stalled %d, %d fields in 0.3 s\n", st4.stalled, n_fields - nf_c);
    CHECK(!st4.stalled && n_fields > nf_c, "run 4: not back after the silence (stalled %d)", st4.stalled);
    aa_stop(); stopped(4);
    aa_stop(); stopped(5);
    CHECK(n_created == n_joined, "%d threads made, %d joined", n_created, n_joined);
    printf("restart_test: %s (%d runs, %d threads made and joined once each, %d connects / disconnects)\n", fails ? "FAILED" : "ok", run_no, n_created, n_connect);
    return fails ? 1 : 0;
}
