// aalab: on the VRX, drive the DMA lab image (DLAB 0x0c5a004c, sessions/2026-12-04/dmaradio): set the radio up as the
// engine does (init, start, analog mode, the sweep-step frame program), then run a list of actions and write every
// result into one record file for the PC's analysis. RX only: tuning (PLL word POKE), the step filter code and the
// gain hint (POKE 0x9f8), DMA lab runs, and PEEKs of aa_buf (the lab's result buffer) only.
//
// aalab -o FILE [-S] ACTION...
//   lo=KHZ          the step's synthesizer to KHZ (the LO itself, no offset), POKE 0x908 / 0x90c
//   code=N          step filter code 0x9f8[10:8]          gain=N   gain hint 0x9f8[31:24]
//   wait=MS         sleep
//   run=REQ:OFF:N   send the DLAB payload in file REQ, then PEEK N words of aa_buf from word OFF; one record
//   rep=K           repeat the next run K times (one record each)
//   cap=ADDR:N      CAPTURE 0x41: N CPU reads of ADDR (one record)
// Record: "ALRC" u32 kind (1 run, 2 cap, 3 note), u32 tag (the action's index), u32 status, u32 nwords, then
// nwords words (run: 16 reply words, then the PEEKed words; cap: t0, t1, words).
#define _GNU_SOURCE
#include "arlink.h"
#include "arlink_uapi.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static FILE *rf;
static void rec(uint32_t kind, uint32_t tag, int32_t st, const uint32_t *w, uint32_t n) {
    uint32_t h[5] = {0x43524c41u, kind, tag, (uint32_t)st, n};
    fwrite(h, 4, 5, rf); if (n) fwrite(w, 4, n, rf); fflush(rf);
}
static int poke(int n, const uint32_t *t, uint32_t *back) {
    uint32_t w[2 + 12 * 3]; uint8_t o[64]; uint32_t got = 0;
    w[0] = (uint32_t)n; w[1] = 1; memcpy(w + 2, t, 12 * (size_t)n);
    int r = arlink_request(0x0c5a004a, w, 8 + 12 * (uint32_t)n, o, sizeof o, &got, 2000);
    if (!r && back) for (int i = 0; i < n && 4u * (uint32_t)i + 4 <= got; i++) back[i] = le32(o + 4 * i);
    return r;
}
static int peek(uint32_t addr, uint32_t n, uint32_t *dst) {
    while (n) {
        uint32_t k = n > 1024 ? 1024 : n, in[2] = {addr, k}, got = 0; static uint8_t o[10240];
        int r = arlink_request(0x0c5a0040, in, 8, o, sizeof o, &got, 3000);
        if (r || got != 4 * k) return r ? r : -1;
        for (uint32_t i = 0; i < k; i++) dst[i] = le32(o + 4 * i);
        addr += 4 * k; dst += k; n -= k;
    }
    return 0;
}
int main(int argc, char **argv) {
    const char *out = NULL; int sweep = 1, c;
    while ((c = getopt(argc, argv, "o:S")) != -1) switch (c) {
        case 'o': out = optarg; break;
        case 'S': sweep = 0; break;
        default: fprintf(stderr, "usage: see the source\n"); return 2;
    }
    if (!out) { fprintf(stderr, "-o FILE needed\n"); return 2; }
    rf = fopen(out, "wb"); if (!rf) { perror(out); return 1; }
    arlink_set_heartbeat(0);
    bb_host_t *host = NULL; bb_dev_list_t *list = NULL; bb_dev_handle_t *dev = NULL;
    if (bb_host_connect(&host, "127.0.0.1", 50000) < 0) { fprintf(stderr, "connect failed\n"); return 1; }
    if (bb_dev_getlist(host, &list) >= 1) dev = bb_dev_open(list[0]);
    if (list) bb_dev_freelist(list);
    if (!dev) { fprintf(stderr, "no radio\n"); return 1; }
    int a = bb_ioctl_ex(dev, 0x0b000002, NULL, NULL, 3000), b = bb_ioctl_ex(dev, 0x0b000000, NULL, NULL, 3000);
    { uint8_t in[8] = {1}, o[16]; uint32_t got = 0; int r = arlink_request(0x0c5a0047, in, 8, o, sizeof o, &got, 3000);
      printf("init %d start %d; analog mode (hold restarts) %d\n", a, b, r); }
    if (sweep) { const uint32_t t[12] = {0x810, 0x0080183a, ~0u, 0x814, 0, ~0u, 0x870, 0xfdd, ~0u, 0x980, 25912, 0xffff};
                 printf("sweep-step frame program %d\n", poke(4, t, NULL)); }
    static uint32_t buf[16 + 16384]; static uint8_t req[4096], o[10240];
    int rep = 1;
    for (int i = optind; i < argc; i++) {
        const char *s = argv[i]; const uint32_t tag = (uint32_t)(i - optind);
        if (!strncmp(s, "lo=", 3)) {
            const long khz = strtol(s + 3, NULL, 0);
            const uint64_t n = (uint64_t)khz * 16777216ull / 20000ull;
            const uint32_t ip = (uint32_t)(n >> 24), fr = (uint32_t)(n & 0xffffffu), ctrl = (ip >> 8) & 1;
            const uint32_t t[6] = {0x908, ctrl << 16 | (ip & 255u) << 24, 0xffff0000u,
                                   0x90c, ((fr >> 16) & 255u) | ((fr >> 8) & 255u) << 8 | (fr & 255u) << 16, 0x00ffffffu};
            uint32_t bk[2] = {0, 0}; int r = poke(2, t, bk);
            printf("lo %ld kHz: %d (908 %08x 90c %08x)\n", khz, r, bk[0], bk[1]);
            uint32_t w[3] = {(uint32_t)khz, bk[0], bk[1]}; rec(3, tag, r, w, 3);
        } else if (!strncmp(s, "code=", 5) || !strncmp(s, "gain=", 5)) {
            const int v = atoi(s + 5), isc = s[0] == 'c';
            const uint32_t t[3] = {0x9f8, isc ? (uint32_t)v << 8 : (uint32_t)v << 24, isc ? 0x700u : 0xff000000u};
            uint32_t bk = 0; int r = poke(1, t, &bk);
            printf("%s: %d, 0x9f8=%08x\n", s, r, bk);
            uint32_t w[2] = {(uint32_t)v | (isc ? 0x100u : 0x200u), bk}; rec(3, tag, r, w, 2);
        } else if (!strncmp(s, "wait=", 5)) {
            usleep(1000u * (unsigned)atoi(s + 5));
        } else if (!strncmp(s, "rep=", 4)) {
            rep = atoi(s + 4); if (rep < 1) rep = 1;
        } else if (!strncmp(s, "cap=", 4)) {
            uint32_t in[3] = {(uint32_t)strtoul(s + 4, NULL, 0), (uint32_t)strtoul(strchr(s, ':') + 1, NULL, 0), 1}, got = 0;
            int r = arlink_request(0x0c5a0041, in, 12, o, sizeof o, &got, 3000);
            for (uint32_t k = 0; k < got / 4; k++) buf[k] = le32(o + 4 * k);
            rec(2, tag, r, buf, got / 4);
            printf("%s: %d, %u words\n", s, r, got / 4);
        } else if (!strncmp(s, "run=", 4)) {
            char fn[256]; uint32_t off = 0, n = 0;
            const char *c1 = strchr(s + 4, ':'); if (!c1) { fprintf(stderr, "run=REQ:OFF:N\n"); return 2; }
            snprintf(fn, sizeof fn, "%.*s", (int)(c1 - s - 4), s + 4);
            sscanf(c1 + 1, "%u:%u", &off, &n);
            if (n > 16384) n = 16384;
            FILE *f = fopen(fn, "rb"); if (!f) { perror(fn); return 1; }
            const size_t len = fread(req, 1, sizeof req, f); fclose(f);
            for (int k = 0; k < rep; k++) {
                uint32_t got = 0;
                int r = arlink_request(0x0c5a004c, req, (uint32_t)len, o, sizeof o, &got, 3000);
                memset(buf, 0, 64);
                for (uint32_t q = 0; q < got / 4 && q < 16; q++) buf[q] = le32(o + 4 * q);
                int pr = 0;
                if (!r && n) pr = peek(buf[11] + 4 * off, n, buf + 16);
                rec(1, tag, r ? r : pr, buf, 16 + (r || pr ? 0 : n));
                printf("%s #%d: %d/%d st %d done %u %u dar %08x %08x cth %08x %08x err %x tfr %x cpu %u mux %08x t %u llp %08x chen %x 9f8 %08x\n",
                       fn, k, r, pr, (int)buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7], buf[8], buf[9], buf[10],
                       buf[12], buf[13], buf[14], buf[15]);
                if (r) break;
            }
            rep = 1;
        } else { fprintf(stderr, "unknown action %s\n", s); return 2; }
        fflush(stdout);
    }
    fclose(rf);
    bb_dev_close(dev); bb_host_disconnect(host);
    return 0;
}
