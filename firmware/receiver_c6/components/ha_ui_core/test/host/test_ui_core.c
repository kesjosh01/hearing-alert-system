/*
 * Host tests for ha_ui_core (presenter rules, watch text, rasteriser).
 * Run: bash firmware/receiver_c6/components/ha_ui_core/test/host/run_tests.sh [preview_dir]
 * With preview_dir, every screen is also written as a PPM image for review.
 * Not a substitute for checking the real LCD/motor.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ha_button.h"
#include "ha_events.h"
#include "ha_gfx.h"
#include "ha_presenter.h"
#include "ha_recovery.h"
#include "ha_screens.h"

static int g_fail, g_checks;
#define CHECK(c)                                                                 \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(c)) {                                                              \
            ++g_fail;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
        }                                                                        \
    } while (0)
#define CHECK_EQ(a, b) CHECK((long long)(a) == (long long)(b))
#define CHECK_STR(a, b) CHECK(strcmp((a), (b)) == 0)

static const ha_presenter_cfg_t k_cfg = {60000, 15000};

static void test_presenter_basic(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    CHECK_EQ(ha_presenter_screen(&p), HA_SCR_IDLE);
    CHECK_EQ(ha_presenter_deadline(&p), INT64_MAX);

    ha_ui_cmd_t c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 1000);
    CHECK_EQ(c.screen, HA_SCR_DOORBELL);
    CHECK_EQ(c.haptic, HA_PAT_DOORBELL);
    CHECK(c.shown);
    CHECK_EQ(ha_presenter_deadline(&p), 16000);
    // Not yet expired, then expired -> watch face and motor off.
    c = ha_presenter_on_tick(&p, 15999);
    CHECK_EQ(c.screen, HA_UI_KEEP);
    c = ha_presenter_on_tick(&p, 16000);
    CHECK_EQ(c.screen, HA_SCR_IDLE);
    CHECK_EQ(c.haptic, HA_HAP_STOP);
    CHECK(!c.shown);
    CHECK_EQ(p.state, HA_UI_IDLE);

    // Fire, then the button.
    c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 20000);
    CHECK_EQ(c.screen, HA_SCR_FIRE);
    CHECK_EQ(c.haptic, HA_PAT_FIRE);
    CHECK_EQ(ha_presenter_deadline(&p), 80000);
    c = ha_presenter_on_button(&p, 21000);
    CHECK_EQ(c.screen, HA_SCR_IDLE);
    CHECK_EQ(c.haptic, HA_HAP_STOP);
    // Button while idle: nothing to change (UI may wake the backlight).
    c = ha_presenter_on_button(&p, 22000);
    CHECK_EQ(c.screen, HA_UI_KEEP);
    CHECK_EQ(c.haptic, HA_UI_KEEP);
}

static void test_presenter_priority(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    // Doorbell showing, fire arrives: doorbell cut off, fire only (2026-12-08).
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 0);
    ha_ui_cmd_t c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 500);
    CHECK_EQ(c.screen, HA_SCR_FIRE);
    CHECK_EQ(c.haptic, HA_PAT_FIRE);
    CHECK(c.shown);
    CHECK(!c.ignored);
    CHECK_EQ(ha_presenter_deadline(&p), 60500);

    // Fire showing, doorbell arrives: ignored (no screen, no vibration, no
    // change of the hold time) but confirmed so the S3 sends on.
    ha_presenter_init(&p, &k_cfg);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 0);
    c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 30000);
    CHECK_EQ(c.screen, HA_UI_KEEP);
    CHECK_EQ(c.haptic, HA_UI_KEEP);
    CHECK(!c.shown);
    CHECK(c.ignored);
    CHECK_EQ(ha_presenter_deadline(&p), 60000);
    CHECK_EQ(ha_presenter_screen(&p), HA_SCR_FIRE);

    // Same kind again (S3 re-alert): restart pattern, extend hold.
    c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 50000);
    CHECK_EQ(c.screen, HA_SCR_FIRE);
    CHECK_EQ(c.haptic, HA_PAT_FIRE);
    CHECK_EQ(ha_presenter_deadline(&p), 110000);
    // Fire over: the doorbell that came during it is not shown late.
    c = ha_presenter_on_tick(&p, 110000);
    CHECK_EQ(c.screen, HA_SCR_IDLE);
    CHECK_EQ(p.state, HA_UI_IDLE);
    // A doorbell after the fire is a normal alert again.
    c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 120000);
    CHECK_EQ(c.screen, HA_SCR_DOORBELL);
    CHECK(c.shown);
    CHECK(!c.ignored);
    // Unknown ids are neither shown nor confirmed here.
    c = ha_presenter_on_alert(&p, 0x102, 121000);
    CHECK(!c.shown);
    CHECK(!c.ignored);

    ha_presenter_init(&p, &k_cfg);
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 0);
    c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 10000);
    CHECK_EQ(c.screen, HA_SCR_DOORBELL);
    CHECK_EQ(c.haptic, HA_PAT_DOORBELL);
    CHECK_EQ(ha_presenter_deadline(&p), 25000);

    // Unknown / TEST id: no screen, not "shown", state untouched.
    c = ha_presenter_on_alert(&p, HA_EVENT_TEST, 11000);
    CHECK_EQ(c.screen, HA_UI_KEEP);
    CHECK(!c.shown);
    CHECK_EQ(p.state, HA_UI_DOORBELL);

    // Hold 0 = until the button.
    ha_presenter_cfg_t forever = {0, 0};
    ha_presenter_init(&p, &forever);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 0);
    CHECK_EQ(ha_presenter_deadline(&p), INT64_MAX);
    CHECK_EQ(ha_presenter_on_tick(&p, 1000000000).screen, HA_UI_KEEP);
}

static void test_patterns(void) {
    const ha_vib_pattern_t *d = ha_vib_pattern(HA_PAT_DOORBELL);
    CHECK(d && !d->repeat && d->n == 3); // two short pulses
    for (int i = 0; i < d->n; ++i) {
        CHECK_EQ(d->steps[i].duty, i % 2 ? 0 : 255);
        CHECK_EQ(d->steps[i].ms, i % 2 ? 220 : 180);
    }
    const ha_vib_pattern_t *f = ha_vib_pattern(HA_PAT_FIRE);
    CHECK(f && f->repeat && f->steps[0].ms == 350 && f->steps[1].ms == 100);
    CHECK(!ha_vib_pattern(HA_PAT_SELFTEST)->repeat);
    // Link-lost cue: short, never repeating, clearly unlike doorbell (5) / fire (loop).
    const ha_vib_pattern_t *ll = ha_vib_pattern(HA_PAT_LINK_LOST);
    CHECK(ll && !ll->repeat && ll->n == 3);
    unsigned on = 0;
    for (unsigned i = 0; i < ll->n; ++i) if (ll->steps[i].duty) ++on;
    CHECK_EQ(on, 2);
    CHECK(ha_vib_pattern(HA_PAT_COUNT) == NULL);
}

static void test_font_and_text(void) {
    // Every character the screens print exists in the generated fonts.
    const char *digits = "0123456789-%";
    for (const char *p = digits; *p; ++p) CHECK(ha_font_find(&ha_font_digits, (uint32_t)*p) != NULL);
    CHECK(ha_font_find(&ha_font_digits, ':') == NULL); // no clock any more
    CHECK(ha_font_find(&ha_font_medium, 0xCD08) != NULL); // 초
    CHECK(ha_font_find(&ha_font_large, 0xAE34) != NULL); // 긴
    int x1, y1, w, h;
    ha_gfx_text_bounds(&ha_font_digits, "100%", &x1, &y1, &w, &h);
    CHECK(w > 100 && w < 190); // inside the battery ring (r >= 109) at the centre row
    CHECK(h > 38 && h < 56);
}

static void test_battery(void) {
    CHECK_EQ(ha_battery_pct(3300, 3300, 4200), 0);
    CHECK_EQ(ha_battery_pct(3000, 3300, 4200), 0);
    CHECK_EQ(ha_battery_pct(4200, 3300, 4200), 100);
    CHECK_EQ(ha_battery_pct(4500, 3300, 4200), 100);
    CHECK_EQ(ha_battery_pct(3750, 3300, 4200), 50);
    CHECK_EQ(ha_battery_pct(3900, 4200, 3300), -1);
}

/* -------------------------------------------------- raster + preview */

static uint16_t g_full[HA_LCD_W * HA_LCD_H];

static void render_full(const ha_scene_t *s, bool be) {
    ha_canvas_t c = {g_full, 0, 0, HA_LCD_W, HA_LCD_H, be};
    ha_scene_draw(s, &c);
}

/* Band-by-band (as on the device) must equal one full-frame draw. */
static bool bands_match(const ha_scene_t *s, int band_h) {
    static uint16_t band[HA_LCD_W * 32];
    render_full(s, false);
    for (int y0 = 0; y0 < HA_LCD_H; y0 += band_h) {
        int h = (y0 + band_h > HA_LCD_H) ? HA_LCD_H - y0 : band_h;
        ha_canvas_t c = {band, 0, y0, HA_LCD_W, h, true};
        ha_scene_draw(s, &c);
        for (int y = y0; y < y0 + h; ++y)
            for (int x = 0; x < HA_LCD_W; ++x)
                if (ha_gfx_get(&c, x, y) != g_full[y * HA_LCD_W + x]) return false;
    }
    // A partial (dirty-rect) canvas must also match.
    ha_rect_t r = {40, 90, 160, 60};
    static uint16_t part[HA_LCD_W * HA_LCD_H];
    ha_canvas_t pc = {part, r.x, r.y, r.w, r.h, true};
    ha_scene_draw(s, &pc);
    for (int y = r.y; y < r.y + r.h; ++y)
        for (int x = r.x; x < r.x + r.w; ++x)
            if (ha_gfx_get(&pc, x, y) != g_full[y * HA_LCD_W + x]) return false;
    return true;
}

static void write_ppm(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); return; }
    fprintf(f, "P6\n%d %d\n255\n", HA_LCD_W, HA_LCD_H);
    for (int y = 0; y < HA_LCD_H; ++y)
        for (int x = 0; x < HA_LCD_W; ++x) {
            uint16_t v = g_full[y * HA_LCD_W + x];
            // The panel is round: show what is outside the glass as grey.
            int dx = x - 120, dy = y - 120;
            unsigned char rgb[3] = {(unsigned char)((v >> 11) * 255 / 31),
                                    (unsigned char)(((v >> 5) & 63) * 255 / 63),
                                    (unsigned char)((v & 31) * 255 / 31)};
            if (dx * dx + dy * dy > 120 * 120) rgb[0] = rgb[1] = rgb[2] = 90;
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

/* receiver/xiao: low-battery decision (2026-11-30 demo rules). */
static void test_batt_mon(void) {
    const ha_batt_mon_cfg_t cfg = {3000, 3500, 3650, 3, 300000};
    ha_batt_mon_t m;
    ha_batt_mon_init(&m, &cfg);
    CHECK(!ha_batt_mon_due(&m, 0));
    // Two low readings, then a normal one: the run resets.
    ha_batt_mon_update(&m, 3490);
    ha_batt_mon_update(&m, 3480);
    ha_batt_mon_update(&m, 3520);
    CHECK(!m.low);
    // No battery (USB only) and failed readings are ignored, not counted.
    ha_batt_mon_update(&m, 3490);
    ha_batt_mon_update(&m, 120);
    ha_batt_mon_update(&m, -1);
    ha_batt_mon_update(&m, 3490);
    CHECK(!m.low);
    ha_batt_mon_update(&m, 3490); // third in a row
    CHECK(m.low);
    CHECK(ha_batt_mon_due(&m, 1000));
    ha_batt_mon_shown(&m, 1000);
    CHECK(!ha_batt_mon_due(&m, 300999));
    CHECK(ha_batt_mon_due(&m, 301000)); // reminder every 5 min
    ha_batt_mon_update(&m, 3600);       // between low and ok: still low
    CHECK(m.low);
    ha_batt_mon_update(&m, 3700);       // charging
    CHECK(!m.low);
    CHECK(!ha_batt_mon_due(&m, 999999));
    for (int i = 0; i < 3; ++i) ha_batt_mon_update(&m, 3400);
    CHECK(ha_batt_mon_due(&m, 400000)); // a new low period: shown again at once
}

static void test_scenes(const char *preview_dir) {
    struct { const char *name; ha_scene_t s; } k[] = {
        {"idle", {HA_SCR_IDLE, false, 70}},
        {"idle_not_measured", {HA_SCR_IDLE, false, -1}},
        {"doorbell_a", {HA_SCR_DOORBELL, false, 0}},
        {"doorbell_b", {HA_SCR_DOORBELL, true, 0}},
        {"fire_a", {HA_SCR_FIRE, false, 0}},
        {"fire_b", {HA_SCR_FIRE, true, 0}},
        {"link_ok", {HA_SCR_LINK_OK, false, 0}},
        {"link_lost", {HA_SCR_LINK_LOST, false, 0}},
        {"link_not_found", {HA_SCR_LINK_NOT_FOUND, false, 0}},
        {"blank", {HA_SCR_BLANK, false, 70}},
        {"low_battery", {HA_SCR_LOW_BATTERY, false, 0}},
        {"s3_reboot", {HA_SCR_S3_REBOOT, false, 0}},
        {"s3_reboot_fail", {HA_SCR_S3_REBOOT_FAIL, false, 0}},
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); ++i) {
        CHECK(bands_match(&k[i].s, 20));
        CHECK(bands_match(&k[i].s, 7));
        render_full(&k[i].s, false);
        if (preview_dir) write_ppm(preview_dir, k[i].name);
    }
    // Spot checks against the demo design.
    render_full(&k[0].s, false);
    CHECK_EQ(g_full[(120 - 112) * HA_LCD_W + 120], HA_GREEN); // 12 o'clock dot is green
    CHECK_EQ(g_full[120 * HA_LCD_W + 120 - 112], HA_DGRAY);   // 9 o'clock: beyond 70 %
    CHECK_EQ(g_full[5 * HA_LCD_W + 5], HA_BLACK);
    // Idle shows no time or date: only the ring and the % digits (rows ~95..145).
    int ink_above = 0;
    for (int y = 30; y < 90; ++y)
        for (int x = 40; x < 200; ++x)
            if ((x - 120) * (x - 120) + (y - 120) * (y - 120) < 100 * 100 &&
                g_full[y * HA_LCD_W + x] != HA_BLACK)
                ++ink_above;
    CHECK_EQ(ink_above, 0);
    CHECK_EQ(g_full[120 * HA_LCD_W + 120 - 112], HA_DGRAY);
    render_full(&k[2].s, false);
    CHECK_EQ(g_full[0], HA_BLACK);
    CHECK_EQ(g_full[90 * HA_LCD_W + 120], HA_TEAL); // bell dome = doorbell LED colour
    render_full(&k[3].s, false);
    CHECK_EQ(g_full[(120 - 115) * HA_LCD_W + 120], HA_WHITE); // rim on
    render_full(&k[4].s, false);
    CHECK_EQ(g_full[0], HA_RED);
    CHECK_EQ(g_full[100 * HA_LCD_W + 120], HA_RED); // "!" bar in background colour
    CHECK_EQ(g_full[125 * HA_LCD_W + 90], HA_WHITE); // warning sign
    render_full(&k[5].s, false);
    CHECK_EQ(g_full[0], HA_BLACK);
    CHECK_EQ(g_full[125 * HA_LCD_W + 90], HA_RED); // warning sign = fire LED colour
    render_full(&k[4].s, false);
    CHECK(g_full[40 * HA_LCD_W + 186] != HA_TEAL); // no doorbell badge (2026-12-08)
    // Link notices (2026-12-02).
    render_full(&k[6].s, false);
    CHECK_EQ(g_full[74 * HA_LCD_W + 85], HA_GREEN);  // icon disc
    CHECK_EQ(g_full[88 * HA_LCD_W + 115], HA_WHITE); // check stroke
    CHECK_EQ(g_full[5 * HA_LCD_W + 120], HA_BLACK);
    render_full(&k[7].s, false);
    CHECK_EQ(g_full[74 * HA_LCD_W + 85], HA_ORANGE);
    CHECK_EQ(g_full[64 * HA_LCD_W + 120], HA_BLACK); // "!" bar
    CHECK(strcmp(ha_screen_name(HA_SCR_LINK_NOT_FOUND), "LINK_NOT_FOUND") == 0);
    // receiver/xiao: black idle and the low-battery notice.
    render_full(&k[9].s, false);
    int lit = 0;
    for (int i = 0; i < HA_LCD_W * HA_LCD_H; ++i) lit += g_full[i] != HA_BLACK;
    CHECK_EQ(lit, 0);
    render_full(&k[10].s, false);
    CHECK_EQ(g_full[(51 + 1) * HA_LCD_W + 120], HA_WHITE);      // battery outline (top)
    CHECK_EQ(g_full[(51 + 20) * HA_LCD_W + 72 + 10], HA_RED);   // red charge
    CHECK_EQ(g_full[(51 + 20) * HA_LCD_W + 72 + 50], HA_BLACK); // empty part
    CHECK_EQ(g_full[(51 + 20) * HA_LCD_W + 72 + 93], HA_WHITE); // + terminal
    CHECK(strcmp(ha_screen_name(HA_SCR_LOW_BATTERY), "LOW_BATTERY") == 0);
    CHECK(strcmp(ha_screen_name(HA_SCR_BLANK), "BLANK") == 0);
}

/* Every notice line fits the round glass at its row (2 px margin). */
static void test_link_text_fits(void) {
    struct { const char *t; int cy; } lines[] = {
        {"본체와", 142}, {"연결되었습니다", 175}, {"본체와 연결이", 142}, {"끊겼습니다", 175},
        {"본체를 찾을 수", 142}, {"없습니다", 175},
        {"배터리 부족", 142}, {"충전하세요", 175}, // low-battery notice (receiver/xiao)
        {"본체를", 142}, {"재시작합니다", 175}, {"재시작 요청", 142}, {"실패", 175}, // 2026-12-08
    };
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        int x1, y1, w, h;
        ha_gfx_text_bounds(&ha_font_notice, lines[i].t, &x1, &y1, &w, &h);
        CHECK(w > 0 && h > 10);
        // Worst row of the ink box (farthest from the centre).
        int dy1 = lines[i].cy - h / 2 - 120, dy2 = lines[i].cy + h / 2 - 120;
        int dy = abs(dy1) > abs(dy2) ? abs(dy1) : abs(dy2);
        double half_chord = sqrt(118.0 * 118.0 - (double)dy * dy);
        CHECK(w / 2.0 < half_chord - 10); // stays clear of the battery ring area too
        // Every character exists in the generated font.
        const unsigned char *p = (const unsigned char *)lines[i].t;
        while (*p) {
            uint32_t cp;
            if (*p < 0x80) cp = *p++;
            else { cp = (uint32_t)((p[0] & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F)); p += 3; }
            CHECK(ha_font_find(&ha_font_notice, cp) != NULL);
        }
    }
}

static void test_recovery(void) {
    const ha_rec_cfg_t cfg = {3000, 6000, 3};
    ha_rec_t r;
    int64_t next;
    ha_rec_init(&r, &cfg, 0);
    // Nothing waiting: nothing to do, no timer.
    CHECK_EQ(ha_rec_step(&r, false, 0, 100, &next), HA_REC_NONE);
    CHECK_EQ(next, INT64_MAX);
    // Alert accepted at t=1000, normal draw: no action, check again at 4000.
    CHECK_EQ(ha_rec_step(&r, true, 1000, 1050, &next), HA_REC_NONE);
    CHECK_EQ(next, 4000);
    // Stuck for 3 s: ask the UI once.
    CHECK_EQ(ha_rec_step(&r, true, 1000, 4000, &next), HA_REC_ASK_UI);
    CHECK_EQ(next, 7000);
    CHECK_EQ(ha_rec_step(&r, true, 1000, 5000, &next), HA_REC_NONE);
    // Still stuck at 6 s: reboot (budget 3).
    CHECK_EQ(ha_rec_step(&r, true, 1000, 7000, &next), HA_REC_REBOOT);
    CHECK_EQ(r.reboots, 1);

    // After 3 consecutive watchdog reboots (counter kept across reboots)...
    ha_rec_init(&r, &cfg, 3);
    CHECK_EQ(ha_rec_step(&r, true, 0, 3000, &next), HA_REC_ASK_UI); // still try the LCD
    CHECK_EQ(ha_rec_step(&r, true, 0, 6000, &next), HA_REC_DEGRADED);
    CHECK_EQ(next, INT64_MAX);
    CHECK_EQ(ha_rec_step(&r, true, 0, 9000, &next), HA_REC_NONE); // reported once only
    CHECK_EQ(r.reboots, 3);
    // A newer stuck alert is reported again (no reboot).
    CHECK_EQ(ha_rec_step(&r, true, 20000, 26000, &next), HA_REC_DEGRADED);

    // Display works again: budget refilled, next stuck alert may reboot.
    ha_rec_displayed_ok(&r);
    CHECK_EQ(r.reboots, 0);
    CHECK_EQ(ha_rec_step(&r, true, 30000, 36000, &next), HA_REC_REBOOT);
    CHECK(strcmp(ha_rec_action_name(HA_REC_REBOOT), "reboot") == 0);
}

/* 2026-12-08: short press acts on release, a 3 s hold is a long press. */
static void test_button(void) {
    ha_button_t b;
    ha_button_init(&b, 3000);
    CHECK_EQ(ha_button_update(&b, false, 0), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, true, 1000), HA_BTN_NONE);  // pressed
    CHECK_EQ(ha_button_update(&b, true, 1200), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, false, 1250), HA_BTN_SHORT); // released
    CHECK_EQ(ha_button_update(&b, false, 1300), HA_BTN_NONE);
    // Just under 3 s is still short.
    CHECK_EQ(ha_button_update(&b, true, 2000), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, true, 4999), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, false, 4999), HA_BTN_SHORT);
    // 3 s: LONG once while held, nothing on release.
    CHECK_EQ(ha_button_update(&b, true, 10000), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, true, 12980), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, true, 13000), HA_BTN_LONG);
    CHECK_EQ(ha_button_update(&b, true, 15000), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, true, 30000), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, false, 30020), HA_BTN_NONE);
    // The next press starts over.
    CHECK_EQ(ha_button_update(&b, true, 40000), HA_BTN_NONE);
    CHECK_EQ(ha_button_update(&b, false, 40100), HA_BTN_SHORT);
}

/* What the button dismisses: the alert(s) on screen, by event id. */
static void test_presenter_alert_ids(void) {
    ha_presenter_t p;
    uint32_t ids[2];
    ha_presenter_init(&p, &k_cfg);
    CHECK_EQ(ha_presenter_alert_ids(&p, ids), 0);
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 0);
    CHECK_EQ(ha_presenter_alert_ids(&p, ids), 1);
    CHECK_EQ(ids[0], HA_EVENT_DOORBELL);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 100); // doorbell cut off
    CHECK_EQ(ha_presenter_alert_ids(&p, ids), 1);
    CHECK_EQ(ids[0], HA_EVENT_FIRE_ALARM);
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 150); // ignored during the fire
    CHECK_EQ(ha_presenter_alert_ids(&p, ids), 1);
    CHECK_EQ(ids[0], HA_EVENT_FIRE_ALARM);
    ha_presenter_on_button(&p, 200);
    CHECK_EQ(ha_presenter_alert_ids(&p, ids), 0);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 300);
    CHECK_EQ(ha_presenter_alert_ids(&p, ids), 1);
    CHECK_EQ(ids[0], HA_EVENT_FIRE_ALARM);
}

int main(int argc, char **argv) {
    test_button();
    test_presenter_alert_ids();
    test_presenter_basic();
    test_presenter_priority();
    test_patterns();
    test_battery();
    test_batt_mon();
    test_recovery();
    test_font_and_text();
    test_scenes(argc > 1 ? argv[1] : NULL);
    test_link_text_fits();
    printf("%s: %d checks, %d failed\n", g_fail ? "HA_UI_HOST_TESTS_FAIL" : "HA_UI_HOST_TESTS_PASS",
           g_checks, g_fail);
    return g_fail ? 1 : 0;
}
