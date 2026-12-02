#include "ha_presenter.h"

#include <stdio.h>
#include <string.h>

#include "ha_events.h"

/* ---------------------------------------------------------- patterns */

static const ha_vib_step_t k_doorbell[] = {
    {255, 180}, {0, 220}, {255, 180}, {0, 220}, {255, 180},
    {0, 220}, {255, 180}, {0, 220}, {255, 180},
};
static const ha_vib_step_t k_fire[] = {{255, 350}, {0, 100}};
static const ha_vib_step_t k_selftest[] = {{255, 150}};
static const ha_vib_step_t k_link_lost[] = {{255, 120}, {0, 150}, {255, 120}};

static const ha_vib_pattern_t k_patterns[HA_PAT_COUNT] = {
    [HA_PAT_DOORBELL] = {k_doorbell, sizeof(k_doorbell) / sizeof(k_doorbell[0]), false},
    [HA_PAT_FIRE] = {k_fire, 2, true},
    [HA_PAT_SELFTEST] = {k_selftest, 1, false},
    [HA_PAT_LINK_LOST] = {k_link_lost, 3, false},
};

const ha_vib_pattern_t *ha_vib_pattern(ha_pattern_id_t id) {
    return (id >= 0 && id < HA_PAT_COUNT) ? &k_patterns[id] : NULL;
}

/* --------------------------------------------------------- presenter */

static int64_t hold_until(int64_t now, uint32_t hold_ms) {
    return hold_ms ? now + (int64_t)hold_ms : INT64_MAX;
}

static ha_screen_t fire_screen(const ha_presenter_t *p) {
    return p->doorbell_too ? HA_SCR_FIRE_DOORBELL : HA_SCR_FIRE;
}

void ha_presenter_init(ha_presenter_t *p, const ha_presenter_cfg_t *cfg) {
    memset(p, 0, sizeof(*p));
    p->cfg = *cfg;
    p->state = HA_UI_IDLE;
    p->until_ms = INT64_MAX;
}

static ha_ui_cmd_t to_idle(ha_presenter_t *p) {
    p->state = HA_UI_IDLE;
    p->doorbell_too = false;
    p->until_ms = INT64_MAX;
    return (ha_ui_cmd_t){HA_SCR_IDLE, HA_HAP_STOP, false};
}

ha_ui_cmd_t ha_presenter_on_alert(ha_presenter_t *p, uint32_t event_id, int64_t now) {
    switch (event_id) {
    case HA_EVENT_FIRE_ALARM:
        // A doorbell that was on screen is cut off but stays visible as a badge.
        if (p->state == HA_UI_DOORBELL) p->doorbell_too = true;
        p->state = HA_UI_FIRE;
        p->until_ms = hold_until(now, p->cfg.fire_hold_ms);
        return (ha_ui_cmd_t){fire_screen(p), HA_PAT_FIRE, true};
    case HA_EVENT_DOORBELL:
        if (p->state == HA_UI_FIRE) {
            // Fire keeps priority (vibration and hold time unchanged).
            p->doorbell_too = true;
            return (ha_ui_cmd_t){HA_SCR_FIRE_DOORBELL, HA_UI_KEEP, true};
        }
        p->state = HA_UI_DOORBELL;
        p->until_ms = hold_until(now, p->cfg.doorbell_hold_ms);
        return (ha_ui_cmd_t){HA_SCR_DOORBELL, HA_PAT_DOORBELL, true};
    default:
        return (ha_ui_cmd_t){HA_UI_KEEP, HA_UI_KEEP, false}; // no screen for it
    }
}

ha_ui_cmd_t ha_presenter_on_button(ha_presenter_t *p, int64_t now) {
    (void)now;
    if (p->state == HA_UI_IDLE) return (ha_ui_cmd_t){HA_UI_KEEP, HA_UI_KEEP, false};
    return to_idle(p);
}

ha_ui_cmd_t ha_presenter_on_tick(ha_presenter_t *p, int64_t now) {
    if (p->state != HA_UI_IDLE && now >= p->until_ms) return to_idle(p);
    return (ha_ui_cmd_t){HA_UI_KEEP, HA_UI_KEEP, false};
}

int64_t ha_presenter_deadline(const ha_presenter_t *p) {
    return p->state == HA_UI_IDLE ? INT64_MAX : p->until_ms;
}

ha_screen_t ha_presenter_screen(const ha_presenter_t *p) {
    switch (p->state) {
    case HA_UI_FIRE: return fire_screen(p);
    case HA_UI_DOORBELL: return HA_SCR_DOORBELL;
    default: return HA_SCR_IDLE;
    }
}

/* ----------------------------------------------------------- battery */

int ha_battery_pct(int mv, int empty_mv, int full_mv) {
    if (full_mv <= empty_mv) return -1;
    if (mv <= empty_mv) return 0;
    if (mv >= full_mv) return 100;
    return (int)(((long)(mv - empty_mv) * 100 + (full_mv - empty_mv) / 2) / (full_mv - empty_mv));
}
