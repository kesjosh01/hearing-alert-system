#include "led_pattern.h"

#include <math.h>
#include <string.h>

#define PI_F 3.14159265f

void ha_led_engine_init(ha_led_engine_t *e, const ha_led_cfg_t *cfg, int64_t now_ms) {
    memset(e, 0, sizeof(*e));
    e->cfg = *cfg;
    e->linked = false;
    e->shown = HA_LED_IDLE_UNLINKED;
    e->shown_since_ms = now_ms;
}

/* A dismissed sound that stayed away for its hold time is over. */
static void expire_mute(ha_led_engine_t *e, int s, int64_t now_ms) {
    if (e->muted[s] && now_ms - e->last_seen_ms[s] >= (int64_t)e->cfg.style[s].hold_ms)
        e->muted[s] = false;
}

/* Fire shown (active and within its hold time) right now? */
static bool fire_on(const ha_led_engine_t *e, int64_t now_ms) {
    return e->active[HA_LED_FIRE] &&
           now_ms - e->last_seen_ms[HA_LED_FIRE] < (int64_t)e->cfg.style[HA_LED_FIRE].hold_ms;
}

/* Doorbell swallowed by a fire: off and muted like a dismissed one. */
static void doorbell_hidden(ha_led_engine_t *e) {
    e->active[HA_LED_DOORBELL] = false;
    e->muted[HA_LED_DOORBELL] = true;
}

void ha_led_engine_detect(ha_led_engine_t *e, ha_led_state_t s, int64_t now_ms) {
    if (s < HA_LED_FIRST_ALERT || s >= HA_LED_STATE_COUNT) return;
    expire_mute(e, s, now_ms);
    if (!e->muted[s]) e->active[s] = true;
    e->last_seen_ms[s] = now_ms; // a muted sound that goes on keeps the mute
    if (s == HA_LED_FIRE && e->active[HA_LED_FIRE] && e->active[HA_LED_DOORBELL])
        doorbell_hidden(e); // the fire cuts a doorbell that is showing
    if (s == HA_LED_DOORBELL && fire_on(e, now_ms)) doorbell_hidden(e);
}

void ha_led_engine_dismiss(ha_led_engine_t *e, ha_led_state_t s, int64_t now_ms) {
    if (s != HA_LED_DOORBELL && s != HA_LED_FIRE) return;
    // Mute even if the alert already ended on the LED: the wearable may still
    // show it, and the sound may still be detected.
    if (!e->active[s] && !e->muted[s]) e->last_seen_ms[s] = now_ms;
    e->active[s] = false;
    e->muted[s] = true;
}

void ha_led_engine_rearm(ha_led_engine_t *e, ha_led_state_t s) {
    if (s < HA_LED_FIRST_ALERT || s >= HA_LED_STATE_COUNT) return;
    e->muted[s] = false;
}

void ha_led_engine_set_linked(ha_led_engine_t *e, bool linked, int64_t now_ms) {
    if (linked && !e->linked) ha_led_engine_detect(e, HA_LED_LINK, now_ms);
    if (!linked) e->active[HA_LED_LINK] = false;
    e->linked = linked;
}

void ha_led_engine_clear(ha_led_engine_t *e) {
    for (int s = 0; s < HA_LED_STATE_COUNT; ++s) e->active[s] = e->muted[s] = false;
}

ha_led_state_t ha_led_engine_state(ha_led_engine_t *e, int64_t now_ms) {
    ha_led_state_t want = e->linked ? HA_LED_IDLE : HA_LED_IDLE_UNLINKED;
    bool found = false;
    for (int s = HA_LED_STATE_COUNT - 1; s >= HA_LED_FIRST_ALERT; --s) {
        expire_mute(e, s, now_ms);
        if (!e->active[s]) continue;
        if (now_ms - e->last_seen_ms[s] >= (int64_t)e->cfg.style[s].hold_ms) {
            e->active[s] = false; // alert over
            continue;
        }
        if (!found) { // highest priority first
            want = (ha_led_state_t)s;
            found = true;
        }
    }
    if (want != e->shown) {
        e->shown = want;
        e->shown_since_ms = now_ms; // every pattern starts at its first (bright) phase
    }
    return want;
}

uint32_t ha_led_burst_ms(const ha_led_style_t *st) {
    return 3u * st->on_ms + 2u * st->off_ms;
}

uint16_t ha_led_wave_level(const ha_led_style_t *st, uint32_t t_ms) {
    switch (st->wave) {
    case HA_LED_WAVE_BREATHE: {
        if (st->period_ms == 0) return 1000;
        float ph = (float)(t_ms % st->period_ms) / (float)st->period_ms;
        float up = 0.5f * (1.0f + cosf(2.0f * PI_F * ph)); // 1 at t=0, 0 at half period
        float lo = (float)st->min_pct * 10.0f;
        return (uint16_t)(lo + (1000.0f - lo) * up + 0.5f);
    }
    case HA_LED_WAVE_TEMPORAL3: {
        uint32_t on = st->on_ms, off = st->off_ms;
        uint32_t cycle = ha_led_burst_ms(st) + st->gap_ms;
        if (cycle == 0) return 1000;
        uint32_t t = t_ms % cycle;
        for (int i = 0; i < 3; ++i) {
            if (t < on) return 1000;
            t -= on;
            if (i == 2) break; // after the third pulse comes the long gap
            if (t < off) return 0;
            t -= off;
        }
        return 0;
    }
    case HA_LED_WAVE_DIP: {
        if (st->period_ms == 0 || st->off_ms == 0) return 1000;
        return (t_ms % st->period_ms) >= (uint32_t)(st->period_ms - st->off_ms) ? 0 : 1000;
    }
    case HA_LED_WAVE_STEADY:
    default:
        return 1000;
    }
}

ha_led_state_t ha_led_engine_render(ha_led_engine_t *e, int64_t now_ms, uint8_t rgb[3]) {
    ha_led_state_t s = ha_led_engine_state(e, now_ms);
    const ha_led_style_t *st = &e->cfg.style[s];
    uint32_t t = (uint32_t)(now_ms - e->shown_since_ms);
    uint32_t level = ha_led_wave_level(st, t); // 0..1000
    uint32_t pct = st->brightness_pct > 100 ? 100 : st->brightness_pct;
    uint32_t max = e->cfg.max_level;
    for (int i = 0; i < 3; ++i) {
        uint32_t c = (st->rgb >> (16 - 8 * i)) & 0xFFu;
        // c/255 * max * pct/100 * level/1000, rounded
        uint64_t num = (uint64_t)c * max * pct * level;
        rgb[i] = (uint8_t)((num + 12750000u) / 25500000u);
    }
    return s;
}
