/*
 * Alert LED pattern engine (pure C, no ESP-IDF dependency -> host-testable).
 *
 * Colour-vision-deficiency rule: colour is only a hint. Every state must be
 * told apart by blink pattern and brightness alone:
 *
 *   IDLE           beige, low brightness, steady            (wearable linked)
 *   IDLE_UNLINKED  beige, low brightness, short dark dip every few seconds
 *   LINK           white, three quick flashes once           (wearable just linked)
 *   DOORBELL       cyan, full brightness, ~1 s "breathing" (raised cosine)
 *   FIRE           red, full brightness, temporal-3 (on/off x3, then a long gap)
 *
 * Every pattern must stay at or below 3 flashes per second (WCAG 2.3.1); the
 * Kconfig ranges for the timing values keep it there.
 *
 * Priority: a higher enum value wins (FIRE > DOORBELL > LINK > idle). Each
 * alert stays shown until hold_ms has passed since its last detection; then
 * the next active lower-priority state, or the idle state for the current
 * link status, is shown again. A state always starts at its first (bright)
 * phase when it becomes visible.
 *
 * Doorbell during a fire (2026-12-08): ignored, as on the wearable's screen.
 * A fire cuts a doorbell that is showing, and a doorbell detected while a fire
 * is shown does not light up, not even after the fire ends. Both are treated
 * like a dismissed doorbell (muted, see below), so a NEW doorbell alert or a
 * pause of the doorbell's hold time shows it again. A fire that the user
 * dismissed does not hide doorbells.
 *
 * Dismiss (2026-12-08): the wearable's button stops an alert on its screen
 * and tells the S3. ha_led_engine_dismiss() turns that alert off at once and
 * mutes it: further detections of the same, still ongoing sound do not light
 * it again. The mute ends when
 *   - the sound has not been detected for the alert's hold_ms (the alert
 *     would have ended anyway; the next detection is a new alert), or
 *   - ha_led_engine_rearm() is called because a NEW alert of that kind was
 *     sent to the wearable (re-alert / new episode), which shows it again.
 *
 * Output is plain 8-bit R, G, B so any LED driver can take it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HA_LED_IDLE = 0,        /* base state, wearable linked */
    HA_LED_IDLE_UNLINKED,   /* base state, wearable not linked */
    HA_LED_LINK,            /* alerts from here on (detect / hold) */
    HA_LED_DOORBELL,
    HA_LED_FIRE,
    HA_LED_STATE_COUNT
} ha_led_state_t;

#define HA_LED_FIRST_ALERT HA_LED_LINK

typedef enum {
    HA_LED_WAVE_STEADY = 0, /* always on */
    HA_LED_WAVE_BREATHE,    /* period_ms cycle, max -> min_pct -> max */
    HA_LED_WAVE_TEMPORAL3,  /* on, off, on, off, on, gap (e.g. 0.5/0.5/0.5/0.5/0.5/1.5 s) */
    HA_LED_WAVE_DIP,        /* on, except dark for the last off_ms of every period_ms */
} ha_led_wave_t;

/* One row of the state table: (colour, brightness, time function). */
typedef struct {
    uint32_t rgb;           /* 0xRRGGBB at 100 % */
    uint8_t brightness_pct; /* 0..100, scales rgb */
    ha_led_wave_t wave;
    uint16_t period_ms;     /* BREATHE / DIP: full cycle */
    uint8_t min_pct;        /* BREATHE: darkest point, % of the brightness */
    uint16_t on_ms;         /* TEMPORAL3 */
    uint16_t off_ms;        /* TEMPORAL3: short off between pulses; DIP: dark time */
    uint16_t gap_ms;        /* TEMPORAL3: long off after the third pulse */
    uint32_t hold_ms;       /* alerts: shown until this long after last detection */
} ha_led_style_t;

typedef struct {
    ha_led_style_t style[HA_LED_STATE_COUNT];
    uint8_t max_level;      /* driver value for 100 % (e.g. 255) */
} ha_led_cfg_t;

typedef struct {
    ha_led_cfg_t cfg;
    bool linked;
    bool active[HA_LED_STATE_COUNT];
    bool muted[HA_LED_STATE_COUNT]; /* dismissed by the user, sound still going on */
    int64_t last_seen_ms[HA_LED_STATE_COUNT];
    ha_led_state_t shown;
    int64_t shown_since_ms; /* pattern phase starts here */
} ha_led_engine_t;

/* Starts unlinked (IDLE_UNLINKED) until ha_led_engine_set_linked(true). */
void ha_led_engine_init(ha_led_engine_t *e, const ha_led_cfg_t *cfg, int64_t now_ms);

/* Report that an alert state (LINK, DOORBELL, FIRE) was (still) detected. Others are ignored. */
void ha_led_engine_detect(ha_led_engine_t *e, ha_led_state_t s, int64_t now_ms);

/* Wearable link status. A false -> true change plays LINK once; losing the link cancels it. */
void ha_led_engine_set_linked(ha_led_engine_t *e, bool linked, int64_t now_ms);

/* Clear every alert at once. */
void ha_led_engine_clear(ha_led_engine_t *e);

/* User dismissed this alert (DOORBELL or FIRE) on the wearable: off now and
 * muted while the same sound goes on (see above). Others are ignored. */
void ha_led_engine_dismiss(ha_led_engine_t *e, ha_led_state_t s, int64_t now_ms);

/* A new alert of this kind was published: lift a dismiss mute. */
void ha_led_engine_rearm(ha_led_engine_t *e, ha_led_state_t s);

/* State shown at now_ms (expires stale alerts, restarts the phase on change). */
ha_led_state_t ha_led_engine_state(ha_led_engine_t *e, int64_t now_ms);

/* Colour to drive at now_ms. Returns the state shown. */
ha_led_state_t ha_led_engine_render(ha_led_engine_t *e, int64_t now_ms, uint8_t rgb[3]);

/* Envelope of a style at t_ms into its pattern: 0..1000 (per mille). */
uint16_t ha_led_wave_level(const ha_led_style_t *st, uint32_t t_ms);

/* Length of one temporal-3 burst without the gap: 3 on + 2 off. */
uint32_t ha_led_burst_ms(const ha_led_style_t *st);

#ifdef __cplusplus
}
#endif
