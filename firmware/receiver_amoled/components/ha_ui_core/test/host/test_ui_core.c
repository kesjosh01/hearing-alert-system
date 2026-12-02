/*
 * Host tests for the AMOLED sub receiver's ha_ui_core (presenter rules, watch
 * text, rasteriser, 410x502 screens).
 * Run: bash firmware/receiver_amoled/components/ha_ui_core/test/host/run_tests.sh [preview_dir]
 * With preview_dir, every screen is also written as a PPM image for review.
 * Not a substitute for checking the real AMOLED / touch / button.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static const ha_presenter_cfg_t k_cfg = {60000, 15000, 10000, 60000, 3000, 60000};

static void test_presenter_alerts(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    CHECK_EQ(ha_presenter_screen(&p), HA_SCR_BLANK);
    CHECK_EQ(ha_presenter_deadline(&p), INT64_MAX);

    ha_ui_cmd_t c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 1000);
    CHECK_EQ(c.screen, HA_SCR_DOORBELL);
    CHECK(c.shown);
    CHECK_EQ(ha_presenter_deadline(&p), 16000);
    CHECK_EQ(ha_presenter_on_tick(&p, 15999).screen, HA_UI_KEEP);
    c = ha_presenter_on_tick(&p, 16000);
    CHECK_EQ(c.screen, HA_SCR_BLANK);
    CHECK(!c.shown);
    CHECK_EQ(p.state, HA_UI_IDLE);

    // Fire, then the button dismisses it.
    c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 20000);
    CHECK_EQ(c.screen, HA_SCR_FIRE);
    CHECK_EQ(ha_presenter_deadline(&p), 80000);
    c = ha_presenter_on_button(&p, 21000);
    CHECK_EQ(c.screen, HA_SCR_BLANK);

    // Unknown / test events draw nothing and are not "shown".
    c = ha_presenter_on_alert(&p, HA_EVENT_TEST, 22000);
    CHECK_EQ(c.screen, HA_UI_KEEP);
    CHECK(!c.shown);
}

static void test_presenter_priority(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 0);
    ha_ui_cmd_t c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 1000);
    CHECK_EQ(c.screen, HA_SCR_FIRE_DOORBELL); // doorbell cut off, badge kept
    CHECK(c.shown);
    CHECK_EQ(ha_presenter_deadline(&p), 61000);
    c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 2000); // fire keeps priority
    CHECK_EQ(c.screen, HA_SCR_FIRE_DOORBELL);
    CHECK(c.shown);
    CHECK_EQ(ha_presenter_deadline(&p), 61000); // hold not extended by the doorbell
    c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 30000); // S3 re-alert
    CHECK_EQ(ha_presenter_deadline(&p), 90000);
    CHECK_EQ(ha_presenter_screen(&p), HA_SCR_FIRE_DOORBELL);
    ha_presenter_on_button(&p, 31000);
    c = ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 32000);
    CHECK_EQ(c.screen, HA_SCR_FIRE); // badge cleared after the button

    // Fire without hold time: only the button ends it.
    const ha_presenter_cfg_t forever = {0, 0, 10000, 60000, 3000, 60000};
    ha_presenter_init(&p, &forever);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 0);
    CHECK_EQ(ha_presenter_deadline(&p), INT64_MAX);
    CHECK_EQ(ha_presenter_on_tick(&p, 999999999).screen, HA_UI_KEEP);
}

static void test_presenter_touch_and_button(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    // Touch in idle: watch face for 10 s; touch again: black.
    ha_ui_cmd_t c = ha_presenter_on_touch(&p, 1000);
    CHECK_EQ(c.screen, HA_SCR_WATCH);
    CHECK_EQ(ha_presenter_deadline(&p), 11000);
    c = ha_presenter_on_touch(&p, 2000);
    CHECK_EQ(c.screen, HA_SCR_BLANK);
    // Button does the same.
    CHECK_EQ(ha_presenter_on_button(&p, 3000).screen, HA_SCR_WATCH);
    CHECK_EQ(ha_presenter_on_tick(&p, 13000).screen, HA_SCR_BLANK); // timed out
    CHECK_EQ(ha_presenter_on_button(&p, 14000).screen, HA_SCR_WATCH);
    CHECK_EQ(ha_presenter_on_button(&p, 15000).screen, HA_SCR_BLANK);

    // Touch never dismisses an alert; the button does.
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 20000);
    CHECK_EQ(ha_presenter_on_touch(&p, 21000).screen, HA_UI_KEEP);
    CHECK_EQ(p.state, HA_UI_DOORBELL);
    CHECK_EQ(ha_presenter_on_button(&p, 22000).screen, HA_SCR_BLANK);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 23000);
    CHECK_EQ(ha_presenter_on_touch(&p, 24000).screen, HA_UI_KEEP);
    CHECK_EQ(ha_presenter_screen(&p), HA_SCR_FIRE);
    CHECK_EQ(ha_presenter_deadline(&p), 83000); // touch did not touch the hold time
    CHECK_EQ(ha_presenter_on_button(&p, 25000).screen, HA_SCR_BLANK);

    // An alert replaces the watch face at once.
    ha_presenter_on_touch(&p, 30000);
    c = ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 31000);
    CHECK_EQ(c.screen, HA_SCR_DOORBELL);
    CHECK(c.shown);
}

static void test_presenter_low_battery(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    ha_ui_cmd_t c = ha_presenter_on_low_battery(&p, 1000);
    CHECK_EQ(c.screen, HA_SCR_LOW_BATTERY);
    CHECK(!c.shown);
    CHECK_EQ(ha_presenter_deadline(&p), 61000);
    CHECK_EQ(ha_presenter_on_low_battery(&p, 2000).screen, HA_UI_KEEP); // already on
    CHECK_EQ(ha_presenter_on_touch(&p, 3000).screen, HA_SCR_BLANK);     // touch closes it
    ha_presenter_on_low_battery(&p, 4000);
    CHECK_EQ(ha_presenter_on_tick(&p, 64000).screen, HA_SCR_BLANK);
    // From the watch face: yes. Over an alert: no.
    ha_presenter_on_touch(&p, 70000);
    CHECK_EQ(ha_presenter_on_low_battery(&p, 71000).screen, HA_SCR_LOW_BATTERY);
    ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 72000); // alert replaces it
    CHECK_EQ(p.state, HA_UI_FIRE);
    CHECK_EQ(ha_presenter_on_low_battery(&p, 73000).screen, HA_UI_KEEP);
}

static void test_presenter_link(void) {
    ha_presenter_t p;
    ha_presenter_init(&p, &k_cfg);
    // Down before any UP since boot: "not found".
    ha_ui_cmd_t c = ha_presenter_on_link(&p, false, true, 1000);
    CHECK_EQ(c.screen, HA_SCR_LINK_NOT_FOUND);
    CHECK_EQ(ha_presenter_deadline(&p), 61000);
    c = ha_presenter_on_link(&p, true, false, 2000); // up replaces it
    CHECK_EQ(c.screen, HA_SCR_LINK_OK);
    CHECK_EQ(ha_presenter_deadline(&p), 5000);
    CHECK_EQ(ha_presenter_on_tick(&p, 5000).screen, HA_SCR_BLANK);
    c = ha_presenter_on_link(&p, false, false, 6000);
    CHECK_EQ(c.screen, HA_SCR_LINK_LOST);
    CHECK_EQ(ha_presenter_on_touch(&p, 7000).screen, HA_SCR_BLANK); // dismissed
    // Not over an alert or the low-battery notice.
    ha_presenter_on_alert(&p, HA_EVENT_DOORBELL, 8000);
    CHECK_EQ(ha_presenter_on_link(&p, false, false, 9000).screen, HA_UI_KEEP);
    CHECK_EQ(p.state, HA_UI_DOORBELL);
    ha_presenter_on_button(&p, 10000);
    ha_presenter_on_low_battery(&p, 11000);
    CHECK_EQ(ha_presenter_on_link(&p, true, false, 12000).screen, HA_UI_KEEP);
    // A notice is replaced by an alert, and by the low-battery notice.
    ha_presenter_on_button(&p, 13000);
    ha_presenter_on_link(&p, false, false, 14000);
    CHECK_EQ(ha_presenter_on_low_battery(&p, 15000).screen, HA_SCR_LOW_BATTERY);
    ha_presenter_on_button(&p, 16000);
    ha_presenter_on_link(&p, false, false, 17000);
    CHECK_EQ(ha_presenter_on_alert(&p, HA_EVENT_FIRE_ALARM, 18000).screen, HA_SCR_FIRE);
    // 0 ms = notice disabled.
    const ha_presenter_cfg_t off = {60000, 15000, 10000, 60000, 0, 0};
    ha_presenter_init(&p, &off);
    CHECK_EQ(ha_presenter_on_link(&p, true, false, 0).screen, HA_UI_KEEP);
    CHECK_EQ(ha_presenter_on_link(&p, false, false, 0).screen, HA_UI_KEEP);
}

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
    // Between low and ok: still low (hysteresis).
    ha_batt_mon_update(&m, 3600);
    CHECK(m.low);
    ha_batt_mon_update(&m, 3700); // charging
    CHECK(!m.low);
    CHECK(!ha_batt_mon_due(&m, 999999));
    // A new low period shows the notice again at once.
    for (int i = 0; i < 3; ++i) ha_batt_mon_update(&m, 3400);
    CHECK(ha_batt_mon_due(&m, 400000));
}

static void test_watch_text(void) {
    char t[8], d[32];
    // 2026-11-17 05:04:59 UTC = 14:04 KST, Tuesday.
    int64_t ms = 1794891899000LL;
    ha_watch_format(ms, 540, t, d);
    CHECK_STR(t, "14:04");
    CHECK_STR(d, "11월 17일 화");
    CHECK_EQ(ha_watch_ms_to_next_minute(ms, 540), 1000);
    // UTC 15:00 on Dec 31 -> KST 00:00 on Jan 1 (year rollover), Thursday 2026-01-01.
    ha_watch_format(1767193200000LL, 540, t, d);
    CHECK_STR(t, "00:00");
    CHECK_STR(d, "1월 1일 목");
    CHECK_EQ(ha_watch_ms_to_next_minute(1767193200000LL, 540), 60000);
    // Leap day 2028-02-29 12:00 KST (Tuesday).
    ha_watch_format(1835406000000LL, 540, t, d);
    CHECK_STR(t, "12:00");
    CHECK_STR(d, "2월 29일 화");
    ha_watch_format(0, 0, t, d);
    CHECK_STR(t, "00:00");
    CHECK_STR(d, "1월 1일 목");
    int64_t bt = 0;
    CHECK(ha_watch_build_time_utc("Nov 17 2026", "14:04:59", 540, &bt));
    CHECK_EQ(bt, ms);
    CHECK(ha_watch_build_time_utc("Feb 29 2028", "12:00:00", 540, &bt));
    CHECK_EQ(bt, 1835406000000LL);
    CHECK(!ha_watch_build_time_utc("Foo 1 2026", "00:00:00", 540, &bt));
    CHECK(!ha_watch_build_time_utc("Nov 17 2026", "xx", 540, &bt));
    ha_watch_format_unknown(t, d);
    CHECK_STR(t, "--:--");
    CHECK_STR(d, "시간 없음");
}

static void test_battery(void) {
    CHECK_EQ(ha_battery_pct(3300, 3300, 4200), 0);
    CHECK_EQ(ha_battery_pct(3000, 3300, 4200), 0);
    CHECK_EQ(ha_battery_pct(4200, 3300, 4200), 100);
    CHECK_EQ(ha_battery_pct(4500, 3300, 4200), 100);
    CHECK_EQ(ha_battery_pct(3750, 3300, 4200), 50);
    CHECK_EQ(ha_battery_pct(3900, 4200, 3300), -1);
}

static void test_font_and_text(void) {
    // Every character the screens print exists in the generated fonts.
    struct { const ha_font_t *f; const char *s; } need[] = {
        {&ha_font_huge, "긴급"},
        {&ha_font_big, "초인종"},
        {&ha_font_clock, "0123456789:-"},
        {&ha_font_title, "0123456789%- 배터리 부족 본체와 연결되었습니다 연결이 끊겼습니다 본체를 찾을 수 없습니다"},
        {&ha_font_body, "0123456789 월일화수목금토 시간 없음 충전하세요 충전 중 버튼을 눌러 끄기 본체 연결됨 연결 끊김 연결 중"},
    };
    for (size_t i = 0; i < sizeof(need) / sizeof(need[0]); ++i) {
        const char *p = need[i].s;
        while (*p) {
            const char *q = p;
            uint32_t cp = (unsigned char)*q++;
            if (cp >= 0xE0) { cp = ((cp & 0x0F) << 12) | ((unsigned)(q[0] & 0x3F) << 6) | (q[1] & 0x3F); q += 2; }
            CHECK(ha_font_find(need[i].f, cp) != NULL);
            if (!ha_font_find(need[i].f, cp)) fprintf(stderr, "  missing U+%04X in font %zu\n", (unsigned)cp, i);
            p = q;
        }
    }
    CHECK(ha_font_find(&ha_font_clock, 'A') == NULL);
    // Widest strings fit the 410 px panel with a margin.
    struct { const ha_font_t *f; const char *s; } wide[] = {
        {&ha_font_clock, "00:00"}, {&ha_font_huge, "긴급"}, {&ha_font_big, "초인종"},
        {&ha_font_title, "연결되었습니다"}, {&ha_font_title, "본체를 찾을 수"},
        {&ha_font_body, "12월 31일 수"}, {&ha_font_body, "버튼을 눌러 끄기"},
    };
    for (size_t i = 0; i < sizeof(wide) / sizeof(wide[0]); ++i) {
        int x1, y1, w, h;
        ha_gfx_text_bounds(wide[i].f, wide[i].s, &x1, &y1, &w, &h);
        CHECK(w > 0 && w <= HA_LCD_W - 40);
    }
}

/* -------------------------------------------------- raster + preview */

static uint16_t g_full[HA_LCD_W * HA_LCD_H];

static void render_full(const ha_scene_t *s, bool be) {
    ha_canvas_t c = {g_full, 0, 0, HA_LCD_W, HA_LCD_H, be};
    ha_scene_draw(s, &c);
}

static uint16_t px(int x, int y) { return g_full[y * HA_LCD_W + x]; }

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
            unsigned char rgb[3] = {(unsigned char)((v >> 11) * 255 / 31),
                                    (unsigned char)(((v >> 5) & 63) * 255 / 63),
                                    (unsigned char)((v & 31) * 255 / 31)};
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

#define SCENE(scr, bl, t, d, pct, chg, lk) {scr, bl, t, d, pct, chg, lk}

static void test_scenes(const char *preview_dir) {
    struct { const char *name; ha_scene_t s; } k[] = {
        {"01_blank", SCENE(HA_SCR_BLANK, false, "", "", 0, false, HA_LINK_UI_UP)},
        {"02_watch", SCENE(HA_SCR_WATCH, false, "14:04", "12월 2일 수", 76, false, HA_LINK_UI_UP)},
        {"03_watch_charging_lost", SCENE(HA_SCR_WATCH, false, "21:49", "12월 31일 목", 18, true, HA_LINK_UI_DOWN)},
        {"04_watch_no_time", SCENE(HA_SCR_WATCH, false, "--:--", "시간 없음", -1, false, HA_LINK_UI_SEARCHING)},
        {"05_doorbell_a", SCENE(HA_SCR_DOORBELL, false, "", "", 0, false, HA_LINK_UI_UP)},
        {"06_doorbell_b", SCENE(HA_SCR_DOORBELL, true, "", "", 0, false, HA_LINK_UI_UP)},
        {"07_fire_a", SCENE(HA_SCR_FIRE, false, "", "", 0, false, HA_LINK_UI_UP)},
        {"08_fire_b", SCENE(HA_SCR_FIRE, true, "", "", 0, false, HA_LINK_UI_UP)},
        {"09_fire_doorbell_a", SCENE(HA_SCR_FIRE_DOORBELL, false, "", "", 0, false, HA_LINK_UI_UP)},
        {"10_fire_doorbell_b", SCENE(HA_SCR_FIRE_DOORBELL, true, "", "", 0, false, HA_LINK_UI_UP)},
        {"11_low_battery", SCENE(HA_SCR_LOW_BATTERY, false, "", "", 0, false, HA_LINK_UI_UP)},
        {"12_link_ok", SCENE(HA_SCR_LINK_OK, false, "", "", 0, false, HA_LINK_UI_UP)},
        {"13_link_lost", SCENE(HA_SCR_LINK_LOST, false, "", "", 0, false, HA_LINK_UI_DOWN)},
        {"14_link_not_found", SCENE(HA_SCR_LINK_NOT_FOUND, false, "", "", 0, false, HA_LINK_UI_DOWN)},
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); ++i) {
        CHECK(bands_match(&k[i].s, 16)); // device band height
        CHECK(bands_match(&k[i].s, 7));
        render_full(&k[i].s, false);
        if (preview_dir) write_ppm(preview_dir, k[i].name);
    }
    render_full(&k[0].s, false);
    int lit = 0;
    for (int i = 0; i < HA_LCD_W * HA_LCD_H; ++i) lit += g_full[i] != HA_BLACK;
    CHECK_EQ(lit, 0); // blank is all black
    render_full(&k[4].s, false);
    CHECK_EQ(px(0, 0), HA_NAVY);
    CHECK_EQ(px(205, 160), HA_YELLOW); // bell dome
    render_full(&k[5].s, false);
    CHECK_EQ(px(0, 0), HA_WHITE);       // frame on
    CHECK_EQ(px(205, 495), HA_WHITE);
    render_full(&k[6].s, false);
    CHECK_EQ(px(0, 0), HA_RED);
    CHECK_EQ(px(205, 140), HA_RED); // "!" bar in background colour
    CHECK_EQ(px(205, 90), HA_YELLOW);
    render_full(&k[7].s, false);
    CHECK_EQ(px(0, 0), HA_BLACK);
    CHECK_EQ(px(205, 100), HA_ORANGE);
    render_full(&k[8].s, false);
    CHECK_EQ(px(330, 50), HA_WHITE); // badge
    render_full(&k[11].s, false);
    CHECK_EQ(px(205, 100), HA_GREEN);
    render_full(&k[12].s, false);
    CHECK_EQ(px(205, 100), HA_ORANGE);
    CHECK(ha_screen_blinks(HA_SCR_FIRE) && !ha_screen_blinks(HA_SCR_WATCH));
    CHECK_STR(ha_screen_name(HA_SCR_LINK_NOT_FOUND), "LINK_NOT_FOUND");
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

int main(int argc, char **argv) {
    test_presenter_alerts();
    test_presenter_priority();
    test_presenter_touch_and_button();
    test_presenter_low_battery();
    test_presenter_link();
    test_batt_mon();
    test_watch_text();
    test_battery();
    test_recovery();
    test_font_and_text();
    test_scenes(argc > 1 ? argv[1] : NULL);
    printf("%s: %d checks, %d failed\n", g_fail ? "HA_UI_HOST_TESTS_FAIL" : "HA_UI_HOST_TESTS_PASS",
           g_checks, g_fail);
    return g_fail ? 1 : 0;
}
