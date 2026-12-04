// aadmarec2 (dmaradio): aadmarec plus engine-like request traffic during the stream (-P/-K; -L not used: LSYNC is a CPU-mode message) and the tune (-f).
// aadmarec: on the VRX, the DMA-stream variant image's sample stream (STREAM 0x0c5a0045 modes 29 / 31 / 35), or the
// CPU stream (any other mode, AAS3 frames), received without the receiver: rates, continuity, the radio's own
// counters, the driver's socket drops; optionally the raw frames into a file.
// Set up as the engine does (aa_engine.c aa_start): heartbeat off, init + start, socket (7, 0x5a) attached, analog
// mode (hold restarts), the sweep-step frame program, then STREAM. RX only; nothing but documented requests.
//
// aadmarec [-m MODE] [-a TAP] [-n N] [-t SEC] [-o FILE] [-M MB] [-g HINT] [-b CODE] [-S] [-x MS] [-i SEC]
//   -m stream mode: 29 DMA (default), 31 DMA marked narrow, 35 USB test (frames without samples), 17/27 CPU
//   -a tap address: 0x0a110e78 chain A (default), 0x0a110e74 chain B
//   -n samples per frame (0 = the image's default, 4032)
//   -t seconds (default 10)   -i seconds per status line (default 1)
//   -o raw record file: records "AADR" u32 len, u64 rx_ns (CLOCK_MONOTONIC), the socket payload (len bytes)
//   -M at most this many MB into the file (default 64)
//   -g gain hint (POKE 0x9f8[31:24]; default: leave)   -b step filter code 0-5 (POKE 0x9f8[10:8]; default: leave)
//   -S no sweep-step frame program (the broadcast receive)
//   -x switch the chain (A <-> B) every MS milliseconds (DMA modes: the same mode with the other tap)
//   -q no per-interval lines
// Frame AAD1 (little endian, after the driver's 8-byte record): 0 "AAD1", 4 seq, 8 samples k, 12 index of the first
// sample, 16 mcycle at the frame, 20 items the DMA had written, 24 mode, 25 chain (0 A, 1 B), 26 flags (1 samples
// lost before this frame, 2 words not of the chain, 4 error / DMA stopped, 8 chain switched), 27 level, 28 lost
// total, 32 service cycles total, 36 BB+0x9f8, 40 u16 longest service gap / 16 cycles, 42 u16 most items waiting,
// 44 u16 bad words total; 46.. k x {I, Q} int8 pairs.
#define _GNU_SOURCE
#include "arlink.h"
#include "arlink_uapi.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

int arlink_devfd(void);
static volatile sig_atomic_t stop_now;
static void on_sig(int s) { (void)s; stop_now = 1; }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static int stream(uint32_t mode, uint32_t tap, uint32_t n) {
    uint32_t in[3] = {mode, tap, n}; uint8_t o[16]; uint32_t got = 0;
    return arlink_request(0x0c5a0045, in, 12, o, sizeof o, &got, 2000);
}
static int poke(int n, const uint32_t *t, uint32_t *back) {
    uint32_t w[2 + 12]; uint8_t o[64]; uint32_t got = 0;
    w[0] = (uint32_t)n; w[1] = 1; memcpy(w + 2, t, 12 * (size_t)n);
    int r = arlink_request(0x0c5a004a, w, 8 + 12 * (uint32_t)n, o, sizeof o, &got, 2000);
    if (!r && back) for (int i = 0; i < n && 4u * (uint32_t)i + 4 <= got; i++) back[i] = le32(o + 4 * i);
    return r;
}
static int peek1(uint32_t addr, uint32_t *v) {   // one word (documented registers only)
    uint32_t in[2] = {addr, 1}; uint8_t o[64]; uint32_t got = 0;
    int r = arlink_request(0x0c5a0040, in, 8, o, sizeof o, &got, 2000);
    if (r || got < 4) return -1;
    *v = le32(o); return 0;
}
// -R: raw tap words by CPU reads (CAPTURE 0x0c5a0041, its own buffer), N captures of each tap: the halves that the
// DMA stream's chain pattern checks, as histograms
static void rawcheck(int nc) {
    static uint32_t hist[2][65536]; static uint8_t o[16384]; uint32_t got = 0; uint64_t tot[2] = {0, 0}, zero[2] = {0, 0};
    for (int c = 0; c < nc; c++) for (int t = 0; t < 2; t++) {
        uint32_t in[3] = {t ? 0x0a110e74u : 0x0a110e78u, 1000, 1};
        int r = arlink_request(0x0c5a0041, in, 12, o, sizeof o, &got, 2000);
        if (r || got < 8) { printf("capture %d -> %d (got %u)\n", t, r, got); return; }
        for (uint32_t i = 2; i < got / 4; i++) { uint32_t w = le32(o + 4 * i); hist[t][t ? w & 0xffff : w >> 16]++; tot[t]++; zero[t] += !w; }
    }
    for (int t = 0; t < 2; t++) {
        printf("%s: %llu words, %llu zero; %s half values:", t ? "e74" : "e78", (unsigned long long)tot[t], (unsigned long long)zero[t], t ? "low" : "high");
        for (int k = 0; k < 8; k++) { uint32_t bi = 0; for (uint32_t v = 0; v < 65536; v++) { if (hist[t][v] > hist[t][bi]) bi = v; }
            if (!hist[t][bi]) break; printf(" %04x:%u", bi, hist[t][bi]); hist[t][bi] = 0; }
        printf("\n");
    }
}
static long sock_drops(void) {   // the driver's dropped count for socket 7/90
    FILE *f = fopen("/sys/devices/platform/fd880000.usb/usb1/1-1/1-1:1.0/misc/arlink0/stats", "r");
    if (!f) return -1;
    char l[256]; long d = -1;
    while (fgets(l, sizeof l, f)) { char *p = strstr(l, "socket_7_90"); if (p) { char *q = strstr(p, "dropped"); if (q) d = strtol(q + 7 + strspn(q + 7, " :="), NULL, 10); } }
    fclose(f); return d;
}

int main(int argc, char **argv) {
    uint32_t mode = 29, tap = 0x0a110e78, n = 0; double secs = 10, iv = 1; const char *out = NULL; double max_mb = 64;
    int gain = -1, code = -1, sweep = 1, xms = 0, quiet = 0, rawn = 0, c, pms = 0, kms = 0, lms = 0, hdronly = 0; long fkhz = 0;
    while ((c = getopt(argc, argv, "m:a:n:t:o:M:g:b:Sx:i:qR:P:K:L:f:H")) != -1) switch (c) {
        case 'm': mode = strtoul(optarg, NULL, 0); break;
        case 'a': tap = strtoul(optarg, NULL, 0); break;
        case 'n': n = strtoul(optarg, NULL, 0); break;
        case 't': secs = atof(optarg); break;
        case 'o': out = optarg; break;
        case 'M': max_mb = atof(optarg); break;
        case 'g': gain = atoi(optarg); break;
        case 'b': code = atoi(optarg); break;
        case 'S': sweep = 0; break;
        case 'x': xms = atoi(optarg); break;
        case 'i': iv = atof(optarg); break;
        case 'q': quiet = 1; break;
        case 'R': rawn = atoi(optarg); break;
        case 'H': hdronly = 1; break;    // record the frame headers only (54 bytes)
        case 'P': pms = atoi(optarg); break;    // a no-reply POKE of the gain hint (as the engine's AGC) every MS
        case 'K': kms = atoi(optarg); break;    // a PEEK of one BB word (as the engine's g1 check) every MS
        case 'L': lms = atoi(optarg); break;    // an LSYNC post (as the engine) every MS
        case 'f': fkhz = strtol(optarg, NULL, 0); break;   // the step's LO in kHz (PLL word POKE 0x908 / 0x90c)
        default: fprintf(stderr, "usage: see the source\n"); return 2;
    }
    if (tap != 0x0a110e78 && tap != 0x0a110e74) { fprintf(stderr, "tap must be 0x0a110e78 or 0x0a110e74\n"); return 2; }
    const int dma = mode == 29 || mode == 31 || mode == 35;
    signal(SIGINT, on_sig); signal(SIGTERM, on_sig);
    arlink_set_heartbeat(0);
    bb_host_t *host = NULL; bb_dev_list_t *list = NULL; bb_dev_handle_t *dev = NULL;
    if (bb_host_connect(&host, "127.0.0.1", 50000) < 0) { fprintf(stderr, "connect failed\n"); return 1; }
    if (bb_dev_getlist(host, &list) >= 1) dev = bb_dev_open(list[0]);
    if (list) bb_dev_freelist(list);
    if (!dev) { fprintf(stderr, "no radio\n"); return 1; }
    int a = bb_ioctl_ex(dev, 0x0b000002, NULL, NULL, 3000), b = bb_ioctl_ex(dev, 0x0b000000, NULL, NULL, 3000);
    struct arlink_sock_attach at = {.slot = 7, .port = 0x5a};
    int sfd = ioctl(arlink_devfd(), ARLINK_IOC_SOCK_ATTACH, &at);
    if (sfd < 0) { perror("attach"); return 1; }
    { uint8_t in[8] = {1}, o[16]; uint32_t got = 0; int r = arlink_request(0x0c5a0047, in, 8, o, sizeof o, &got, 3000);
      printf("init %d start %d; analog mode (hold restarts) %d\n", a, b, r); }
    if (sweep) { const uint32_t t[12] = {0x810, 0x0080183a, ~0u, 0x814, 0, ~0u, 0x870, 0xfdd, ~0u, 0x980, 25912, 0xffff};
                 printf("sweep-step frame program %d\n", poke(4, t, NULL)); }
    if (code >= 0) { const uint32_t t[3] = {0x9f8, (uint32_t)code << 8, 0x700u}; uint32_t bk = 0; int r = poke(1, t, &bk); printf("step filter code %d: %d, 0x9f8=%08x\n", code, r, bk); }
    if (gain >= 0) { const uint32_t t[3] = {0x9f8, (uint32_t)gain << 24, 0xff000000u}; uint32_t bk = 0; int r = poke(1, t, &bk); printf("gain hint %d: %d, 0x9f8=%08x\n", gain, r, bk); }
    if (fkhz) { const uint64_t nn = (uint64_t)fkhz * 16777216ull / 20000ull; const uint32_t ip = (uint32_t)(nn >> 24), fr = (uint32_t)(nn & 0xffffffu), ctrl = (ip >> 8) & 1;
                const uint32_t t[6] = {0x908, ctrl << 16 | (ip & 255u) << 24, 0xffff0000u, 0x90c, ((fr >> 16) & 255u) | ((fr >> 8) & 255u) << 8 | (fr & 255u) << 16, 0x00ffffffu};
                printf("lo %ld kHz: %d\n", fkhz, poke(2, t, NULL)); }
    if (rawn) { rawcheck(rawn); return 0; }
    long drops0 = sock_drops();
    FILE *rf = out ? fopen(out, "wb") : NULL;
    if (out && !rf) { perror(out); }
    const uint64_t max_bytes = (uint64_t)(max_mb * 1e6);
    uint64_t rec_bytes = 0;
    int r = stream(mode, tap, n);
    printf("STREAM mode %u tap %08x n %u -> %d\n", mode, tap, n, r);
    if (r) { stream(0, 0, 0); return 1; }
    static uint8_t buf[65536];
    const double t0 = now_s(); double tl = t0, tx = t0, tp = t0, tk = t0, tls = t0; uint32_t g9f8 = 0; peek1(0x0a1109f8, &g9f8);
    // totals and per-interval
    uint64_t frames = 0, bytes = 0, samples = 0, other = 0, fi = 0, bi = 0, si = 0;
    uint64_t seqgap = 0, idxgap = 0, idxback = 0, errf = 0, swf = 0, lostf = 0, badf = 0, shortf = 0;
    uint32_t last_seq = 0, next_idx = 0, have = 0, lost0 = 0, lost_last = 0, bad_last = 0, maxgap = 0, maxfill = 0, flags_or = 0;
    uint32_t busy_i = 0, tpos_i = 0; uint64_t rx_i = 0; int have_i = 0; uint32_t r9f8 = 0; int chain = -1;
    double busy_sum = 0, cyc_sum = 0, clk_mhz = 0; uint32_t clk_t = 0;
    uint32_t cur_tap = tap, a3_end = 0; double a3_pause = 0, a3_span = 0; uint64_t a3_n = 0;
    while (!stop_now && now_s() - t0 < secs) {
        if (xms && dma && (now_s() - tx) * 1000 >= xms) {
            cur_tap = cur_tap == 0x0a110e78 ? 0x0a110e74 : 0x0a110e78;
            int rr = stream(mode, cur_tap, n); tx = now_s();
            if (rr) printf("chain switch -> %d\n", rr);
        }
        if (pms && (now_s() - tp) * 1000 >= pms) { tp = now_s(); uint32_t w[5] = {1, 2, 0x9f8, g9f8 & 0xff000000u, 0xff000000u}; arlink_post(0x0c5a004a, w, 20); }
        if (kms && (now_s() - tk) * 1000 >= kms) { tk = now_s(); uint32_t v; peek1(0x0a1109f8, &v); }
        if (lms && (now_s() - tls) * 1000 >= lms) { tls = now_s(); uint32_t w[4] = {0, 0, 0, 0}; arlink_post(0x0c5a004b, w, 16); }
        struct pollfd p = {.fd = sfd, .events = POLLIN};
        if (poll(&p, 1, 200) <= 0) goto tick;
        ssize_t got = read(sfd, buf, sizeof buf);
        if (got < 0) { if (errno == EINTR) continue; perror("read"); break; }
        if (got < (ssize_t)sizeof(struct arlink_sock_rec) + 4) goto tick;
        {
            struct arlink_sock_rec sr; memcpy(&sr, buf, sizeof sr);
            const uint8_t *f = buf + sizeof sr; const size_t len = (size_t)got - sizeof sr;
            if (rf && rec_bytes + len + 16 <= max_bytes) {
                const size_t wl = hdronly && len > 54 ? 54 : len;
                uint32_t h[2] = {0x52444141u, (uint32_t)wl};   // "AADR"
                fwrite(h, 4, 2, rf); fwrite(&sr.rx_ns, 8, 1, rf); fwrite(f, 1, wl, rf); rec_bytes += wl + 16;
            }
            frames++; fi++; bytes += len; bi += len;
            if (!memcmp(f, "AAD1", 4) && len >= 46) {
                const uint32_t seq = le32(f + 4), k = le32(f + 8), first = le32(f + 12), tpos = le32(f + 16);
                const uint32_t fl = f[26], lost = le32(f + 28), busy = le32(f + 32);
                if (len < 46 + 2 * (size_t)k) { shortf++; goto tick; }
                if (have) {
                    if (seq != last_seq + 1) seqgap += seq - last_seq - 1;
                    if (first != next_idx) { if ((int32_t)(first - next_idx) > 0) idxgap += first - next_idx; else idxback++; }
                } else lost0 = lost;
                if (fl & 4) errf++;
                if (fl & 8) swf++;
                if (fl & 1) lostf++;
                if (fl & 2) badf++;
                flags_or |= fl; chain = f[25]; r9f8 = le32(f + 36);
                if (le16(f + 40) > maxgap) maxgap = le16(f + 40);
                if (le16(f + 42) > maxfill) maxfill = le16(f + 42);
                bad_last = le16(f + 44);
                if (have_i) { busy_sum += (uint32_t)(busy - busy_i); cyc_sum += (uint32_t)(tpos - tpos_i); }
                if (!have_i || sr.rx_ns - rx_i > 2000000000ull) { // (clock estimate over >= 2 s)
                    if (have_i) clk_mhz = (uint32_t)(tpos - clk_t) / ((sr.rx_ns - rx_i) / 1e3);
                    rx_i = sr.rx_ns; clk_t = tpos;
                }
                busy_i = busy; tpos_i = tpos; have_i = 1;
                samples += k; si += k;
                last_seq = seq; next_idx = first + k; have = 1; lost_last = lost;
            } else if (!memcmp(f, "AAS3", 4) && len >= 46) {   // CPU stream: 16 samples per 32-byte unit; stamps (40 MHz)
                const uint32_t seq = le32(f + 4), nl = le32(f + 8), end = le32(f + 12), start = le32(f + 16);
                if (have) { if (seq != last_seq + 1) seqgap += seq - last_seq - 1; else { a3_pause += (uint32_t)(start - a3_end); a3_span += (uint32_t)(end - a3_end); a3_n++; } }
                last_seq = seq; have = 1; a3_end = end; samples += 16u * nl; si += 16u * nl; other++;
            } else other++;
        }
    tick:;
        const double tn = now_s();
        if (tn - tl >= iv) {
            if (!quiet) printf("%6.1f s %5.0f fr/s %6.2f MB/s %6.3f MS/s  seqgap %llu idxgap %llu lost %u bad %u err %llu sw %llu flags %02x maxgap %u cyc maxfill %u cpu %.1f%% chain %d 9f8 %08x clk %.1f MHz\n",
                tn - t0, fi / (tn - tl), bi / (tn - tl) / 1e6, si / (tn - tl) / 1e6, (unsigned long long)seqgap, (unsigned long long)idxgap,
                lost_last - lost0, bad_last, (unsigned long long)errf, (unsigned long long)swf, flags_or, maxgap * 16, maxfill,
                cyc_sum > 0 ? 100.0 * busy_sum / cyc_sum : 0.0, chain, r9f8, clk_mhz);
            fflush(stdout);
            fi = bi = si = 0; tl = tn; maxgap = maxfill = 0; flags_or = 0;
        }
    }
    const double dt = now_s() - t0;
    int rs = stream(0, 0, 0);
    usleep(200000);
    uint32_t cfg = 0xdead, chen = 0xdead;
    int p1 = peek1(0x01e10398, &cfg), p2 = peek1(0x01e103a0, &chen);
    long drops1 = sock_drops();
    if (rf) fclose(rf);
    printf("SUMMARY mode %u tap %08x %.1f s: frames %llu (other %llu) %.2f MB/s, samples %llu = %.3f MS/s; seq gaps %llu, "
           "index gaps %llu samples (%.4f%%), index back %llu, radio lost %u, bad words %u, error frames %llu, chain switches %llu, "
           "short %llu; radio service CPU %.1f%%; driver socket drops %ld; recorded %.1f MB; stop %d; DmaCfgReg %08x (%d) ChEnReg %08x (%d)\n",
           mode, tap, dt, (unsigned long long)frames, (unsigned long long)other, bytes / dt / 1e6, (unsigned long long)samples, samples / dt / 1e6,
           (unsigned long long)seqgap, (unsigned long long)idxgap, samples ? 100.0 * idxgap / (idxgap + samples) : 0.0, (unsigned long long)idxback,
           lost_last - lost0, bad_last, (unsigned long long)errf, (unsigned long long)swf, (unsigned long long)shortf,
           cyc_sum > 0 ? 100.0 * busy_sum / cyc_sum : 0.0, drops0 >= 0 && drops1 >= 0 ? drops1 - drops0 : -1, rec_bytes / 1e6, rs, cfg, p1, chen, p2);
    if (a3_n) printf("AAS3: %llu frame pairs; time between frames (stamps, 40 MHz) %.1f %% of the time, %.2f us a frame\n",
        (unsigned long long)a3_n, 100.0 * a3_pause / a3_span, a3_pause / a3_n / 40.0);
    close(sfd);
    bb_dev_close(dev); bb_host_disconnect(host);
    return 0;
}
