/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ui_safe_output (ESC held for 10 s): the HDMI output back to what every screen shows.
 *   safe_test        prints each check, exit 1 when one fails */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ui.h"

static int checks, failed;
#define CHECK(c, ...) do { checks++; if (!(c)) { failed++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static ui_out_mode_t offered[8]; static int n_offered;
static ui_out_mode_t applied[32]; static int n_applied;
static int last_set[UI_SET_COUNT], n_set[UI_SET_COUNT];

static void op_tune(void *u, int khz) { (void)u; (void)khz; }
static void op_setting(void *u, int id, int v) { (void)u; last_set[id] = v; n_set[id]++; }
static void op_action(void *u, int id) { (void)u; (void)id; }
static int op_modes(void *u, ui_out_mode_t *l, int max) { (void)u; int n = n_offered < max ? n_offered : max; memcpy(l, offered, (size_t)n * sizeof *l); return n; }
static int op_apply(void *u, int w, int h, int mhz)
{
    (void)u;
    if (n_applied < 32) applied[n_applied++] = (ui_out_mode_t){w, h, mhz};
    if (!w && !h && !mhz) return 0;
    for (int i = 0; i < n_offered; i++) if (offered[i].w == w && offered[i].h == h && offered[i].millihz == mhz) return 0;
    return -1;
}
static const ui_ops_t ops = {.tune = op_tune, .setting = op_setting, .action = op_action, .out_modes = op_modes, .out_apply = op_apply};
static const ui_ops_t ops_nomode = {.tune = op_tune, .setting = op_setting, .action = op_action};

static void write_settings(const char *path, const char *body) { FILE *f = fopen(path, "w"); fputs(body, f); fclose(f); }
static int file_has(const char *path, const char *line)
{
    FILE *f = fopen(path, "r"); char ln[256]; int hit = 0;
    if (!f) return 0;
    while (fgets(ln, sizeof ln, f)) if (!strncmp(ln, line, strlen(line))) hit = 1;
    fclose(f); return hit;
}

/* a screen with the stored settings `body`, the modes `m`; returns the ui after the safe output */
static ui_t *run(const char *path, const char *body, const ui_out_mode_t *m, int n, const ui_ops_t *o, int open_menu)
{
    write_settings(path, body);
    n_offered = n; if (n) memcpy(offered, m, (size_t)n * sizeof *m);
    memset(n_set, 0, sizeof n_set); n_applied = 0;
    ui_t *ui = ui_new(o, NULL, path);
    ui_state_t st; memset(&st, 0, sizeof st); st.khz = 5740000; st.can_vsync_lock = 1;
    ui_tick(ui, &st, 100);
    ui_key(ui, UI_KEY_ESC, 200);                       /* the hold begins with the key's press */
    if (open_menu) { ui_key(ui, UI_KEY_OK, 300); ui_tick(ui, &st, 400); }
    n_applied = 0; memset(n_set, 0, sizeof n_set);
    ui_safe_output(ui, 10200);
    ui_tick(ui, &st, 10300);
    return ui;
}

int main(void)
{
    char path[64]; snprintf(path, sizeof path, "/tmp/aa_safe_test_%d.conf", (int)getpid());
    static const char bad[] = "display: 1\nvsync_lock: 1\nout_w: 1920\nout_h: 1080\nout_millihz: 120000\n";
    {   /* an ordinary screen: 720p60 */
        static const ui_out_mode_t m[] = {{1920, 1080, 120000}, {1920, 1080, 60000}, {1280, 720, 60000}, {1280, 720, 50000}, {640, 480, 60000}};
        ui_t *ui = run(path, bad, m, 5, &ops, 0);
        CHECK(ui_get(ui, UI_SET_OUT_W) == 1280 && ui_get(ui, UI_SET_OUT_H) == 720 && ui_get(ui, UI_SET_OUT_MILLIHZ) == 60000, "720p60 screen: stored mode %dx%d %d", ui_get(ui, UI_SET_OUT_W), ui_get(ui, UI_SET_OUT_H), ui_get(ui, UI_SET_OUT_MILLIHZ));
        CHECK(n_applied >= 1 && applied[0].w == 1280 && applied[0].millihz == 60000, "720p60 screen: first mode asked %dx%d %d", applied[0].w, applied[0].h, applied[0].millihz);
        CHECK(ui_get(ui, UI_SET_VSYNC_LOCK) == 0 && n_set[UI_SET_VSYNC_LOCK] == 1 && last_set[UI_SET_VSYNC_LOCK] == 0, "Refresh Sync off and reported");
        CHECK(ui_get(ui, UI_SET_DISPLAY) == 0 && n_set[UI_SET_DISPLAY] == 1 && last_set[UI_SET_DISPLAY] == 0, "Display TEAR-FREE and reported");
        CHECK(file_has(path, "out_w: 1280") && file_has(path, "out_millihz: 60000") && file_has(path, "vsync_lock: 0") && file_has(path, "display: 0"), "the settings file is written at once");
        ui_free(ui);
    }
    {   /* a PAL-only screen: 720p50 */
        static const ui_out_mode_t m[] = {{1920, 1080, 50000}, {1280, 720, 50000}};
        ui_t *ui = run(path, bad, m, 2, &ops, 0);
        CHECK(ui_get(ui, UI_SET_OUT_W) == 1280 && ui_get(ui, UI_SET_OUT_MILLIHZ) == 50000, "50 Hz screen: %dx%d %d", ui_get(ui, UI_SET_OUT_W), ui_get(ui, UI_SET_OUT_H), ui_get(ui, UI_SET_OUT_MILLIHZ));
        ui_free(ui);
    }
    {   /* a screen with VGA only */
        static const ui_out_mode_t m[] = {{1024, 768, 60000}, {640, 480, 59940}};
        ui_t *ui = run(path, bad, m, 2, &ops, 0);
        CHECK(ui_get(ui, UI_SET_OUT_W) == 640 && ui_get(ui, UI_SET_OUT_H) == 480 && ui_get(ui, UI_SET_OUT_MILLIHZ) == 59940, "VGA screen: %dx%d %d", ui_get(ui, UI_SET_OUT_W), ui_get(ui, UI_SET_OUT_H), ui_get(ui, UI_SET_OUT_MILLIHZ));
        ui_free(ui);
    }
    {   /* none of the safe modes: automatic */
        static const ui_out_mode_t m[] = {{1920, 1080, 120000}};
        ui_t *ui = run(path, bad, m, 1, &ops, 0);
        CHECK(ui_get(ui, UI_SET_OUT_W) == 0 && ui_get(ui, UI_SET_OUT_H) == 0 && ui_get(ui, UI_SET_OUT_MILLIHZ) == 0, "no safe mode: automatic, got %dx%d %d", ui_get(ui, UI_SET_OUT_W), ui_get(ui, UI_SET_OUT_H), ui_get(ui, UI_SET_OUT_MILLIHZ));
        CHECK(n_applied == 7 && applied[6].w == 0 && applied[6].millihz == 0, "no safe mode: all seven asked, the last automatic (%d asked)", n_applied);
        ui_free(ui);
    }
    {   /* the menu open: it closes (the live view), and the settings still change */
        static const ui_out_mode_t m[] = {{1280, 720, 60000}};
        ui_t *ui = run(path, bad, m, 1, &ops, 1);
        CHECK(ui_screen(ui) == 1, "the menu closes: screen %d", ui_screen(ui));
        CHECK(ui_get(ui, UI_SET_OUT_W) == 1280 && ui_get(ui, UI_SET_VSYNC_LOCK) == 0, "with the menu open: mode and Refresh Sync set");
        ui_free(ui);
    }
    {   /* an application without display modes: Refresh Sync and Display only, the mode automatic */
        ui_t *ui = run(path, bad, NULL, 0, &ops_nomode, 0);
        CHECK(ui_get(ui, UI_SET_VSYNC_LOCK) == 0 && ui_get(ui, UI_SET_DISPLAY) == 0, "no mode callbacks: Refresh Sync off, Display TEAR-FREE");
        ui_free(ui);
    }
    {   /* settings already safe: they stay, the mode is still asked for */
        static const ui_out_mode_t m[] = {{1280, 720, 60000}};
        ui_t *ui = run(path, "display: 0\nvsync_lock: 0\nout_w: 1280\nout_h: 720\nout_millihz: 60000\n", m, 1, &ops, 0);
        CHECK(ui_get(ui, UI_SET_VSYNC_LOCK) == 0 && ui_get(ui, UI_SET_DISPLAY) == 0 && n_set[UI_SET_DISPLAY] == 0, "already safe: stays safe, the Display not reported again");
        CHECK(n_applied == 1 && applied[0].w == 1280, "already safe: the mode is set again (%d asked)", n_applied);
        ui_free(ui);
    }
    unlink(path);
    printf("safe_test: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
