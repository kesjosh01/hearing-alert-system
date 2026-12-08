/*
 * What the C6 shows and plays for each received alert (pure C state machine).
 *
 * Inputs: alert (event id), button, time. Output: a command for the display
 * and the vibration motor, plus "shown" = the alert is visible once the screen
 * command has been drawn (the UI then sends the ACK).
 *
 * Priority rules (implementation_design 4-2):
 *   idle          + fire      -> FIRE screen, fire vibration
 *   idle          + doorbell  -> DOORBELL screen, doorbell vibration
 *   doorbell      + fire      -> doorbell stops at once, FIRE only
 *   fire          + doorbell  -> doorbell ignored: nothing changes, and it is
 *                                not shown after the fire either (2026-12-08);
 *                                `ignored` asks the UI to confirm (ACK) it
 *   same kind again (S3 re-alert) -> pattern restarts, hold time extended
 *   button during an alert    -> back to the idle screen, vibration off
 *   hold time over            -> back to the idle screen, vibration off
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ha_screens.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- vibration patterns ---- */
typedef struct {
    uint8_t duty; /* 0..255; the current driver is on/off (duty > 0 = on) */
    uint16_t ms;
} ha_vib_step_t;

typedef struct {
    const ha_vib_step_t *steps;
    uint8_t n;
    bool repeat; /* loop until stopped (or the driver's safety limit) */
} ha_vib_pattern_t;

typedef enum {
    HA_PAT_DOORBELL = 0, /* two short pulses, once */
    HA_PAT_FIRE,         /* urgent, continuously repeated */
    HA_PAT_SELFTEST,     /* one short pulse at boot */
    HA_PAT_LINK_LOST,    /* two short pulses: base unit no longer reachable (2026-12-02) */
    HA_PAT_COUNT
} ha_pattern_id_t;

const ha_vib_pattern_t *ha_vib_pattern(ha_pattern_id_t id);

/* ---- presenter ---- */
typedef enum { HA_UI_IDLE = 0, HA_UI_DOORBELL, HA_UI_FIRE } ha_ui_state_t;

#define HA_UI_KEEP (-1) /* screen/haptic: no change */
#define HA_HAP_STOP (-2)

typedef struct {
    int screen; /* HA_UI_KEEP or ha_screen_t */
    int haptic; /* HA_UI_KEEP, HA_HAP_STOP or ha_pattern_id_t */
    bool shown;   /* the alert is on screen once `screen` is drawn -> ACK it */
    bool ignored; /* deliberately not shown (doorbell during a fire): ACK it now */
} ha_ui_cmd_t;

typedef struct {
    uint32_t fire_hold_ms;     /* 0 = until the button */
    uint32_t doorbell_hold_ms; /* 0 = until the button */
} ha_presenter_cfg_t;

typedef struct {
    ha_presenter_cfg_t cfg;
    ha_ui_state_t state;
    int64_t until_ms;  /* INT64_MAX = no timeout */
} ha_presenter_t;

void ha_presenter_init(ha_presenter_t *p, const ha_presenter_cfg_t *cfg);
ha_ui_cmd_t ha_presenter_on_alert(ha_presenter_t *p, uint32_t event_id, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_button(ha_presenter_t *p, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_tick(ha_presenter_t *p, int64_t now_ms);
/* Next time on_tick() must run (INT64_MAX = none). */
int64_t ha_presenter_deadline(const ha_presenter_t *p);
ha_screen_t ha_presenter_screen(const ha_presenter_t *p);
/* Event id of the alert on screen now (FIRE_ALARM or DOORBELL). Returns how
 * many (0..1; ids has room for 2). Call before on_button() to know what the
 * button dismisses. */
int ha_presenter_alert_ids(const ha_presenter_t *p, uint32_t ids[2]);

/* Battery voltage [mV] -> 0..100 % (linear between empty and full). */
int ha_battery_pct(int mv, int empty_mv, int full_mv);

/* ---- low-battery decision (2026-11-30 receiver2 demo rules, receiver/xiao) ----
 *   below low_mv `need` measurements in a row -> low
 *   low and above ok_mv (e.g. charging)         -> not low (hysteresis)
 *   while low: notice due once, then every repeat_ms
 * Readings below none_mv (no battery, USB power only) are ignored. */
typedef struct {
    int none_mv, low_mv, ok_mv;
    uint8_t need;
    uint32_t repeat_ms; /* 0 = remind only once per low period */
} ha_batt_mon_cfg_t;

typedef struct {
    ha_batt_mon_cfg_t cfg;
    uint8_t below; /* consecutive readings below low_mv */
    bool low;
    bool shown;    /* the notice was shown in this low period */
    int64_t shown_ms;
} ha_batt_mon_t;

void ha_batt_mon_init(ha_batt_mon_t *m, const ha_batt_mon_cfg_t *cfg);
/* One battery reading [mV] (< 0 = no reading). */
void ha_batt_mon_update(ha_batt_mon_t *m, int mv);
/* Should the notice be shown now? */
bool ha_batt_mon_due(const ha_batt_mon_t *m, int64_t now_ms);
/* The notice reached the screen. */
void ha_batt_mon_shown(ha_batt_mon_t *m, int64_t now_ms);

#ifdef __cplusplus
}
#endif
