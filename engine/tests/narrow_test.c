// SPDX-License-Identifier: GPL-3.0-or-later
// Part of AnalogAscention.
// The narrow receive filter's words to the radio (make apptest). aa_engine.c is compiled in here with a stand-in for the
// radio library: every no-reply POKE is kept, and the step filter code (BB+0x9f8[10:8]) and the LO word read from it.
// Checked: the standard path's tune writes the LO only (two words, as always); ALWAYS and AUTO write code 3; and when
// the setting goes back to OFF (menu or AA_NARROW=0) from ALWAYS or from AUTO while narrow, code 4 is written again
// (it was left at 3, with the LO already at the wide place); after that a tune is two words again. And AA_DMA_NOISE
// (the test noise on DMA reads) keeps the narrow codes repeated reads repeated, and zero reads zero.
//   narrow_test        exit status 0 when every check passes
#define _GNU_SOURCE
#include "aa_engine.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- the radio: the library's calls (none of them is reached but the POKE)
static struct { int x; } the_host_, the_dev_, the_handle_;
int bb_host_connect(bb_host_t **h, const char *addr, int port) { (void)addr; (void)port; *h = (bb_host_t *)&the_host_; return 0; }
int bb_host_disconnect(bb_host_t *h) { (void)h; return 0; }
int bb_dev_getlist(bb_host_t *h, bb_dev_list_t **pl) { (void)h; bb_dev_list_t *l = calloc(2, sizeof *l); if (!l) return -1; l[0] = (bb_dev_t *)&the_dev_; *pl = l; return 1; }
int bb_dev_freelist(bb_dev_list_t *pl) { free(pl); return 0; }
bb_dev_handle_t *bb_dev_open(bb_dev_t *d) { (void)d; return (bb_dev_handle_t *)&the_handle_; }
int bb_ioctl_ex(bb_dev_handle_t *d, uint32_t req, const void *in, void *out, int to) { (void)d; (void)req; (void)in; (void)out; (void)to; return 0; }
void arlink_set_heartbeat(int ms) { (void)ms; }
int arlink_devfd(void) { return 1000; }
int arlink_request(uint32_t req, const void *in, uint32_t n, void *out, uint32_t cap, uint32_t *got, int to) {
    (void)req; (void)in; (void)n; (void)out; (void)cap; (void)to; *got = 0; return 0;
}
// the last POKE: its word count, the 0x9f8 word's code (-1: not in it), the LO word (0x90c)
static int last_n, last_code, posts; static uint32_t last_lo;
int arlink_post(uint32_t req, const void *in, uint32_t n) {
    const uint32_t *w = in; posts++;
    if (req != 0x0c5a004a || n < 8) return 0;
    last_n = (int)w[0]; last_code = -1;
    for (int i = 0; i < last_n && 8 + 12 * (uint32_t)(i + 1) <= n; i++) {
        const uint32_t a = w[2 + 3 * i], v = w[3 + 3 * i];
        if (a == 0x9f8) last_code = (int)((v >> 8) & 7);
        if (a == 0x90c) last_lo = v;
    }
    return 0;
}

int main(void) {
    dsp = ardsp_new(8.4e6, NULL, NULL, NULL);
    if (!dsp) { printf("FAIL: no demodulator\n"); return 1; }
    sweep_ok = 1; cur_khz = 5740000;
    // the standard path, Narrow filter OFF from the start: two words (the LO), as always
    narrow_want = 0; narrow_env = -1;
    posts = 0; rx_tune(5740000);
    CHECK(posts == 1 && last_n == 2 && last_code == -1, "OFF tune: %d posts, %d words, code %d (want 1, 2, none)", posts, last_n, last_code);
    const uint32_t lo_wide = last_lo;
    // ALWAYS: code 3, the LO 2 MHz up
    aa_set_narrow(2); rx_set_narrow(1);
    CHECK(last_n == 3 && last_code == 3 && last_lo != lo_wide, "ALWAYS: %d words, code %d (want 3, 3), LO moved %d", last_n, last_code, last_lo != lo_wide);
    // ALWAYS -> OFF (menu): code 4 again with the LO back
    aa_set_narrow(0); rx_set_narrow(0);
    CHECK(last_n == 3 && last_code == 4 && last_lo == lo_wide, "ALWAYS -> OFF: %d words, code %d (want 3, 4), LO back %d", last_n, last_code, last_lo == lo_wide);
    // then a tune: two words again (the radio has code 4)
    rx_tune(5800000);
    CHECK(last_n == 2 && last_code == -1, "OFF tune after: %d words, code %d (want 2, none)", last_n, last_code);
    rx_tune(5740000);
    // AUTO while narrow -> OFF
    aa_set_narrow(1); rx_set_narrow(1);
    CHECK(last_n == 3 && last_code == 3, "AUTO narrow: %d words, code %d (want 3, 3)", last_n, last_code);
    aa_set_narrow(0); rx_set_narrow(0);
    CHECK(last_n == 3 && last_code == 4, "AUTO narrow -> OFF: %d words, code %d (want 3, 4)", last_n, last_code);
    // AUTO while wide: the code with every tune (as before)
    aa_set_narrow(1); rx_tune(5740000);
    CHECK(last_n == 3 && last_code == 4, "AUTO wide tune: %d words, code %d (want 3, 4)", last_n, last_code);
    // AA_NARROW=0 (the test switch) after narrow: the same
    aa_set_narrow(0); narrow_env = 1; rx_set_narrow(1);
    CHECK(last_code == 3, "AA_NARROW=1: code %d (want 3)", last_code);
    narrow_env = 0; rx_set_narrow(0);
    CHECK(last_n == 3 && last_code == 4, "AA_NARROW=1 -> 0: %d words, code %d (want 3, 4)", last_n, last_code);
    rx_tune(5740000);
    CHECK(last_n == 2, "AA_NARROW=0 tune after: %d words (want 2)", last_n);
    // AA_DMA_NOISE keeps the narrow codes' repeats (the plan tells narrow frames by them), and the zero reads
    setenv("AA_DMA_NOISE", "20", 1); dma_noise_init();
    CHECK(dma_nz != NULL, "AA_DMA_NOISE: no table");
    if (dma_nz) {
        static uint16_t fr[4032], o[4032]; uint32_t r = 7; int reps = 0, kept = 0, zeros = 0, diff = 0, ndiff = 0;
        for (int i = 0; i < 4032; i++) {
            r = r * 1664525u + 1013904223u;
            fr[i] = i % 500 < 20 ? 0 : i > 0 && fr[i - 1] && (r >> 28) < 6 && (i < 2 || fr[i - 2] != fr[i - 1]) ? fr[i - 1] : (uint16_t)((r >> 8) | 0x0101);
        }
        memcpy(o, fr, sizeof fr);
        for (int pass = 0; pass < 3; pass++) {
            memcpy(fr, o, sizeof fr); dma_noise_add(fr, 4032);
            for (int i = 1; i < 4032; i++) {
                if (o[i] && o[i] == o[i - 1]) { reps++; kept += fr[i] == fr[i - 1]; }
                else if (o[i] && o[i - 1]) { ndiff++; diff += fr[i] != fr[i - 1]; }
                zeros += !o[i] && fr[i];
            }
        }
        CHECK(reps > 1000 && kept == reps, "AA_DMA_NOISE: %d of %d repeated reads kept their repeat", kept, reps);
        CHECK(zeros == 0, "AA_DMA_NOISE: %d zero reads changed", zeros);
        CHECK(diff > ndiff * 95 / 100, "AA_DMA_NOISE: only %d of %d different reads stay different", diff, ndiff);
    }
    printf("narrow_test: %s (%d failed)\n", fails ? "FAIL" : "ok", fails);
    return fails ? 1 : 0;
}
