/*
 * Host tests for the alert-LED pattern engine (main/led_pattern.c).
 * Run: bash firmware/transmitter_s3/s3_hardware_control/test/host/run_tests.sh
 * Checks timing/priority logic only; colours and brightness on the real LED
 * still have to be checked by eye.
 */
#include <stdio.h>
#include <stdlib.h>

#include "led_pattern.h"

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
#define CHECK_RGB(v, r, g, b) CHECK((v)[0] == (r) && (v)[1] == (g) && (v)[2] == (b))

/* Same table as main/alert_led.c with the Kconfig defaults. */
static ha_led_cfg_t default_cfg(void) {
    ha_led_cfg_t c = {0};
    c.max_level = 255;
    c.style[HA_LED_IDLE] = (ha_led_style_t){.rgb = 0xFFC88C, .brightness_pct = 100,
                                            .wave = HA_LED_WAVE_DIP, .period_ms = 3000,
                                            .off_ms = 0};
    c.style[HA_LED_IDLE_UNLINKED] = c.style[HA_LED_IDLE];
    c.style[HA_LED_IDLE_UNLINKED].off_ms = 300;
    c.style[HA_LED_LINK] = (ha_led_style_t){.rgb = 0xFFFFFF, .brightness_pct = 100,
                                            .wave = HA_LED_WAVE_TEMPORAL3, .on_ms = 200,
                                            .off_ms = 200, .gap_ms = 1000, .hold_ms = 1000};
    c.style[HA_LED_DOORBELL] = (ha_led_style_t){.rgb = 0x00BEFF, .brightness_pct = 100,
                                                .wave = HA_LED_WAVE_BREATHE, .period_ms = 1000,
                                                .min_pct = 10, .hold_ms = 15000};
    c.style[HA_LED_FIRE] = (ha_led_style_t){.rgb = 0xFF0000, .brightness_pct = 100,
                                            .wave = HA_LED_WAVE_TEMPORAL3, .on_ms = 500,
                                            .off_ms = 500, .gap_ms = 1500, .hold_ms = 10000};
    return c;
}

/* Fastest timing the Kconfig ranges allow. */
static ha_led_cfg_t fastest_cfg(void) {
    ha_led_cfg_t c = default_cfg();
    c.style[HA_LED_IDLE_UNLINKED].period_ms = 1000;
    c.style[HA_LED_IDLE_UNLINKED].off_ms = 500; // longest dip at the shortest period
    c.style[HA_LED_DOORBELL].period_ms = 500;
    c.style[HA_LED_DOORBELL].min_pct = 0;
    c.style[HA_LED_FIRE].on_ms = 200;
    c.style[HA_LED_FIRE].off_ms = 200;
    c.style[HA_LED_FIRE].gap_ms = 500;
    return c;
}

static bool is_on(const ha_led_style_t *st, uint32_t t) { return ha_led_wave_level(st, t) > 500; }

static bool temporal3_on(uint32_t t) {
    uint32_t p = t % 4000;
    return p < 500 || (p >= 1000 && p < 1500) || (p >= 2000 && p < 2500);
}

/* temporal-3: on 0.5 / off 0.5 / on 0.5 / off 0.5 / on 0.5 / off 1.5, 4 s cycle. */
static void test_fire_temporal3(void) {
    ha_led_cfg_t c = default_cfg();
    const ha_led_style_t *f = &c.style[HA_LED_FIRE];
    CHECK_EQ(ha_led_burst_ms(f) + f->gap_ms, 4000);
    for (uint32_t t = 0; t < 12000; ++t) {
        CHECK(is_on(f, t) == temporal3_on(t));
        uint16_t v = ha_led_wave_level(f, t);
        CHECK(v == 0 || v == 1000); // hard on/off
    }
}

/* Fire through the engine: re-detecting every window must not restart the phase. */
static void test_fire_engine_phase(void) {
    ha_led_cfg_t c = default_cfg();
    ha_led_engine_t e;
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_clear(&e); // skip the link flash
    uint8_t rgb[3];
    for (int64_t t = 1000; t < 1000 + 8000; t += 10) {
        if ((t - 1000) % 200 == 0) ha_led_engine_detect(&e, HA_LED_FIRE, t); // detector hop
        CHECK_EQ(ha_led_engine_render(&e, t, rgb), HA_LED_FIRE);
        bool want = temporal3_on((uint32_t)(t - 1000));
        CHECK_RGB(rgb, want ? 255 : 0, 0, 0);
    }
}

/* Count off->on transitions in every 1 s window [t, t+1000). */
static int max_flashes_per_s(const ha_led_style_t *st, uint32_t span_ms) {
    bool *rise = calloc(span_ms, sizeof(bool));
    bool prev = false; // a pattern starting "on" counts as a flash
    for (uint32_t t = 0; t < span_ms; ++t) {
        bool on = is_on(st, t);
        rise[t] = on && !prev;
        prev = on;
    }
    int worst = 0, n = 0;
    for (uint32_t t = 0; t < span_ms; ++t) {
        n += rise[t];
        if (t >= 1000) n -= rise[t - 1000];
        if (n > worst) worst = n;
    }
    free(rise);
    return worst;
}

static void test_flash_rate(void) {
    ha_led_cfg_t cfgs[2] = {default_cfg(), fastest_cfg()};
    for (int i = 0; i < 2; ++i) {
        for (int s = 0; s < HA_LED_STATE_COUNT; ++s) {
            int n = max_flashes_per_s(&cfgs[i].style[s], 20000);
            if (n > 3) fprintf(stderr, "cfg %d state %d: %d flashes/s\n", i, s, n);
            CHECK(n <= 3);
        }
    }
    ha_led_cfg_t c = default_cfg();
    // Doorbell breathes: bright -> 10 % -> bright, once per second, smoothly.
    const ha_led_style_t *d = &c.style[HA_LED_DOORBELL];
    int rises = 0;
    for (uint32_t t = 1; t < 20000; ++t) rises += is_on(d, t) && !is_on(d, t - 1);
    CHECK_EQ(rises, 20);
    CHECK_EQ(ha_led_wave_level(d, 0), 1000);
    CHECK_EQ(ha_led_wave_level(d, 500), 100);
    CHECK(ha_led_wave_level(d, 250) > 500 && ha_led_wave_level(d, 250) < 600);
    // Idle (linked) is steady; unlinked dips dark for 300 ms every 3 s.
    for (uint32_t t = 0; t < 9000; ++t) {
        CHECK_EQ(ha_led_wave_level(&c.style[HA_LED_IDLE], t), 1000);
        CHECK(is_on(&c.style[HA_LED_IDLE_UNLINKED], t) == (t % 3000 < 2700));
    }
}

static void test_fire_beats_doorbell(void) {
    ha_led_cfg_t c = default_cfg();
    ha_led_engine_t e;
    uint8_t rgb[3];
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_clear(&e);

    ha_led_engine_detect(&e, HA_LED_DOORBELL, 100);
    CHECK_EQ(ha_led_engine_render(&e, 100, rgb), HA_LED_DOORBELL);
    CHECK_RGB(rgb, 0, 190, 255); // starts at its bright phase

    // Fire during the doorbell: switches at once, starting with an "on" pulse.
    ha_led_engine_detect(&e, HA_LED_FIRE, 600);
    CHECK_EQ(ha_led_engine_render(&e, 600, rgb), HA_LED_FIRE);
    CHECK_RGB(rgb, 255, 0, 0);

    // Doorbell during the fire: fire stays.
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 2000);
    CHECK_EQ(ha_led_engine_render(&e, 2000, rgb), HA_LED_FIRE);

    // Link flash during the fire: fire stays.
    ha_led_engine_set_linked(&e, false, 2500);
    ha_led_engine_set_linked(&e, true, 2500);
    CHECK_EQ(ha_led_engine_render(&e, 2500, rgb), HA_LED_FIRE);

    // Fire over (10 s after its last detection) while the doorbell hold
    // (15 s after 2000 ms) would still run: the doorbell is NOT shown late
    // (2026-12-08: a doorbell during a fire is ignored, like on the wearable).
    CHECK_EQ(ha_led_engine_state(&e, 10599), HA_LED_FIRE);
    CHECK_EQ(ha_led_engine_render(&e, 10600, rgb), HA_LED_IDLE);
    // The same ring still heard after the fire stays dark ...
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 11000);
    CHECK_EQ(ha_led_engine_state(&e, 11000), HA_LED_IDLE);
    // ... until the S3 sends a new doorbell alert (re-armed after 5 s silence).
    ha_led_engine_rearm(&e, HA_LED_DOORBELL);
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 17000);
    CHECK_EQ(ha_led_engine_render(&e, 17000, rgb), HA_LED_DOORBELL);
    CHECK_RGB(rgb, 0, 190, 255); // breathing starts bright

    // Fire and doorbell in the same window (fire reported first): fire only.
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_clear(&e);
    ha_led_engine_rearm(&e, HA_LED_FIRE);     // both published together
    ha_led_engine_rearm(&e, HA_LED_DOORBELL);
    ha_led_engine_detect(&e, HA_LED_FIRE, 1000);
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 1000);
    CHECK_EQ(ha_led_engine_state(&e, 1000), HA_LED_FIRE);
    CHECK_EQ(ha_led_engine_state(&e, 11000), HA_LED_IDLE); // never cyan after it

    // A fire the user dismissed on the wearable does not hide a doorbell:
    // the wearable shows that doorbell too.
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_clear(&e);
    ha_led_engine_detect(&e, HA_LED_FIRE, 1000);
    ha_led_engine_dismiss(&e, HA_LED_FIRE, 1500);
    ha_led_engine_detect(&e, HA_LED_FIRE, 2000); // alarm still sounding, muted
    ha_led_engine_rearm(&e, HA_LED_DOORBELL);    // new doorbell event sent
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 2000);
    CHECK_EQ(ha_led_engine_state(&e, 2000), HA_LED_DOORBELL);
}

static void test_back_to_idle(void) {
    ha_led_cfg_t c = default_cfg();
    ha_led_engine_t e;
    uint8_t rgb[3];
    ha_led_engine_init(&e, &c, 0);

    // Boot: not linked -> beige 100 % with a dark dip at 2.7..3.0 s.
    CHECK_EQ(ha_led_engine_render(&e, 0, rgb), HA_LED_IDLE_UNLINKED);
    CHECK_RGB(rgb, 255, 200, 140); // 0xFF,0xC8,0x8C at 100 % (2026-12-08)
    ha_led_engine_render(&e, 2800, rgb);
    CHECK_RGB(rgb, 0, 0, 0);

    // Wearable links: three white flashes (200 ms), then steady beige.
    ha_led_engine_set_linked(&e, true, 5000);
    for (int64_t t = 5000; t < 6000; t += 10) {
        CHECK_EQ(ha_led_engine_render(&e, t, rgb), HA_LED_LINK);
        bool on = (t - 5000) % 400 < 200;
        CHECK_RGB(rgb, on ? 255 : 0, on ? 255 : 0, on ? 255 : 0);
    }
    for (int64_t t = 6000; t < 12000; t += 7) {
        CHECK_EQ(ha_led_engine_render(&e, t, rgb), HA_LED_IDLE);
        CHECK_RGB(rgb, 255, 200, 140);
    }

    ha_led_engine_detect(&e, HA_LED_FIRE, 13000);
    CHECK_EQ(ha_led_engine_render(&e, 13000, rgb), HA_LED_FIRE);
    CHECK_EQ(ha_led_engine_render(&e, 22999, rgb), HA_LED_FIRE);
    CHECK_EQ(ha_led_engine_render(&e, 23000, rgb), HA_LED_IDLE);
    CHECK_RGB(rgb, 255, 200, 140);

    ha_led_engine_detect(&e, HA_LED_DOORBELL, 30000);
    CHECK_EQ(ha_led_engine_render(&e, 44999, rgb), HA_LED_DOORBELL);
    CHECK_EQ(ha_led_engine_render(&e, 45000, rgb), HA_LED_IDLE);

    // Link lost during a doorbell: the doorbell stays, then unlinked idle.
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 50000);
    ha_led_engine_set_linked(&e, false, 51000);
    CHECK_EQ(ha_led_engine_render(&e, 51000, rgb), HA_LED_DOORBELL);
    CHECK_EQ(ha_led_engine_render(&e, 65000, rgb), HA_LED_IDLE_UNLINKED);

    // Losing the link cancels a running link flash.
    ha_led_engine_set_linked(&e, true, 70000);
    ha_led_engine_set_linked(&e, false, 70100);
    CHECK_EQ(ha_led_engine_state(&e, 70100), HA_LED_IDLE_UNLINKED);

    // Idle states are not alerts.
    ha_led_engine_detect(&e, HA_LED_IDLE, 80000);
    ha_led_engine_detect(&e, HA_LED_IDLE_UNLINKED, 80000);
    CHECK_EQ(ha_led_engine_state(&e, 80000), HA_LED_IDLE_UNLINKED);
}

static void test_max_level(void) {
    ha_led_cfg_t c = default_cfg();
    c.max_level = 32; // the old fixed brightness
    ha_led_engine_t e;
    uint8_t rgb[3];
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_detect(&e, HA_LED_FIRE, 0);
    ha_led_engine_render(&e, 0, rgb);
    CHECK_RGB(rgb, 32, 0, 0);
}

/* 2026-12-08: the wearable's button dismisses an alert; the S3 light follows. */
static void test_dismiss(void) {
    ha_led_cfg_t c = default_cfg();
    ha_led_engine_t e;
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_state(&e, 5000); // link flashes are over
    CHECK_EQ(ha_led_engine_state(&e, 5000), HA_LED_IDLE);

    // Fire is shown, the user dismisses it on the wearable: off at once.
    ha_led_engine_detect(&e, HA_LED_FIRE, 10000);
    CHECK_EQ(ha_led_engine_state(&e, 10000), HA_LED_FIRE);
    ha_led_engine_dismiss(&e, HA_LED_FIRE, 11000);
    CHECK_EQ(ha_led_engine_state(&e, 11000), HA_LED_IDLE);
    // The alarm keeps sounding (a window every 500 ms): stays off.
    for (int64_t t = 11500; t <= 30000; t += 500) {
        ha_led_engine_detect(&e, HA_LED_FIRE, t);
        CHECK_EQ(ha_led_engine_state(&e, t), HA_LED_IDLE);
    }
    // The S3 sends the 30 s re-alert to the wearable: the light comes back.
    ha_led_engine_rearm(&e, HA_LED_FIRE);
    ha_led_engine_detect(&e, HA_LED_FIRE, 40000);
    CHECK_EQ(ha_led_engine_state(&e, 40000), HA_LED_FIRE);

    // Dismiss again; the sound stops, and a new alarm later is a new alert
    // (even before the detector re-arms the event, the light shows again).
    ha_led_engine_dismiss(&e, HA_LED_FIRE, 41000);
    CHECK_EQ(ha_led_engine_state(&e, 41000), HA_LED_IDLE);
    ha_led_engine_detect(&e, HA_LED_FIRE, 49999); // still muted: < hold since 40000
    CHECK_EQ(ha_led_engine_state(&e, 49999), HA_LED_IDLE);
    CHECK_EQ(ha_led_engine_state(&e, 59999), HA_LED_IDLE); // silence ...
    ha_led_engine_detect(&e, HA_LED_FIRE, 60000);          // ... for the 10 s hold: new
    CHECK_EQ(ha_led_engine_state(&e, 60000), HA_LED_FIRE);
    CHECK_EQ(ha_led_engine_state(&e, 69999), HA_LED_FIRE);
    CHECK_EQ(ha_led_engine_state(&e, 70000), HA_LED_IDLE); // normal hold end

    // A doorbell cut off by a fire does not come back when the fire is
    // dismissed (the wearable shows only the fire, 2026-12-08).
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 100000);
    CHECK_EQ(ha_led_engine_state(&e, 100000), HA_LED_DOORBELL);
    ha_led_engine_detect(&e, HA_LED_FIRE, 100500);
    CHECK_EQ(ha_led_engine_state(&e, 100500), HA_LED_FIRE);
    ha_led_engine_dismiss(&e, HA_LED_FIRE, 101000);
    CHECK_EQ(ha_led_engine_state(&e, 101000), HA_LED_IDLE);
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 102000); // same ring still heard
    CHECK_EQ(ha_led_engine_state(&e, 102000), HA_LED_IDLE);
    ha_led_engine_rearm(&e, HA_LED_DOORBELL);           // new doorbell event sent
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 120000);
    CHECK_EQ(ha_led_engine_state(&e, 120000), HA_LED_DOORBELL);

    // A dismiss after the light already ended still mutes the ongoing sound.
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 1000);
    CHECK_EQ(ha_led_engine_state(&e, 16000), HA_LED_IDLE); // hold over
    ha_led_engine_dismiss(&e, HA_LED_DOORBELL, 16500);
    ha_led_engine_detect(&e, HA_LED_DOORBELL, 17000);
    CHECK_EQ(ha_led_engine_state(&e, 17000), HA_LED_IDLE);

    // Only alerts can be dismissed; the link flashes and idle are untouched.
    ha_led_engine_init(&e, &c, 0);
    ha_led_engine_set_linked(&e, true, 0);
    ha_led_engine_dismiss(&e, HA_LED_LINK, 100);
    ha_led_engine_dismiss(&e, HA_LED_IDLE, 100);
    CHECK_EQ(ha_led_engine_state(&e, 100), HA_LED_LINK);
    // clear() also forgets mutes.
    ha_led_engine_dismiss(&e, HA_LED_FIRE, 200);
    ha_led_engine_clear(&e);
    ha_led_engine_detect(&e, HA_LED_FIRE, 300);
    CHECK_EQ(ha_led_engine_state(&e, 300), HA_LED_FIRE);
}

int main(void) {
    test_dismiss();
    test_fire_temporal3();
    test_fire_engine_phase();
    test_flash_rate();
    test_fire_beats_doorbell();
    test_back_to_idle();
    test_max_level();
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
