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
 *   doorbell      + fire      -> doorbell stops at once, FIRE (+ bell badge)
 *   fire          + doorbell  -> fire keeps going, bell badge added
 *   same kind again (S3 re-alert) -> pattern restarts, hold time extended
 *   button during an alert    -> back to idle, vibration off
 *   hold time over            -> back to idle, vibration off
 *
 * Idle screen (cfg.idle_blank, 2026-12-02 receiver/xiao):
 *   idle_blank = true   idle is a black screen (backlight off).
 *                       button in idle        -> watch face for watch_show_ms
 *                       button on watch face  -> black screen again
 *   idle_blank = false  idle is the watch face (2026-11-17 behaviour);
 *                       the button in idle changes nothing here.
 *
 * Low battery (no vibration, local only, never ACKed):
 *   idle / watch face + low battery -> LOW_BATTERY screen for lowbat_show_ms
 *   alert during it                 -> the alert replaces it at once
 *   button or time over             -> back to idle
 * Whether the battery is low, and how often to remind, is ha_batt_mon_t.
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
    HA_PAT_DOORBELL = 0, /* five short pulses, once */
    HA_PAT_FIRE,         /* urgent, continuously repeated */
    HA_PAT_SELFTEST,     /* one short pulse at boot */
    HA_PAT_COUNT
} ha_pattern_id_t;

const ha_vib_pattern_t *ha_vib_pattern(ha_pattern_id_t id);

/* ---- presenter ---- */
typedef enum {
    HA_UI_IDLE = 0,     /* black screen (idle_blank) or watch face */
    HA_UI_DOORBELL,
    HA_UI_FIRE,
    HA_UI_WATCH,        /* watch face shown by the button (idle_blank only) */
    HA_UI_LOW_BATTERY,  /* low-battery notice (no vibration) */
} ha_ui_state_t;

/* True while a received alert (doorbell/fire) is being presented. */
bool ha_ui_state_is_alert(ha_ui_state_t s);

#define HA_UI_KEEP (-1) /* screen/haptic: no change */
#define HA_HAP_STOP (-2)

typedef struct {
    int screen; /* HA_UI_KEEP or ha_screen_t */
    int haptic; /* HA_UI_KEEP, HA_HAP_STOP or ha_pattern_id_t */
    bool shown; /* the alert is on screen once `screen` is drawn -> ACK it */
} ha_ui_cmd_t;

typedef struct {
    uint32_t fire_hold_ms;     /* 0 = until the button */
    uint32_t doorbell_hold_ms; /* 0 = until the button */
    bool idle_blank;           /* idle = black screen; button shows the watch */
    uint32_t watch_show_ms;    /* idle_blank: watch face time after the button (0 = until button) */
    uint32_t lowbat_show_ms;   /* low-battery screen time (0 = until the button) */
} ha_presenter_cfg_t;

typedef struct {
    ha_presenter_cfg_t cfg;
    ha_ui_state_t state;
    bool doorbell_too; /* a doorbell arrived during (or just before) the fire */
    int64_t until_ms;  /* INT64_MAX = no timeout */
} ha_presenter_t;

void ha_presenter_init(ha_presenter_t *p, const ha_presenter_cfg_t *cfg);
ha_ui_cmd_t ha_presenter_on_alert(ha_presenter_t *p, uint32_t event_id, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_button(ha_presenter_t *p, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_tick(ha_presenter_t *p, int64_t now_ms);
/* Show the low-battery notice. Only from idle or the watch face: returns
 * screen = HA_UI_KEEP (not shown) while an alert or the notice is on. */
ha_ui_cmd_t ha_presenter_on_low_battery(ha_presenter_t *p, int64_t now_ms);
/* Next time on_tick() must run (INT64_MAX = none). */
int64_t ha_presenter_deadline(const ha_presenter_t *p);
ha_screen_t ha_presenter_screen(const ha_presenter_t *p);

/* ---- low-battery decision (2026-11-30 receiver2 demo rules) ----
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
    uint8_t below;   /* consecutive readings below low_mv */
    bool low;
    bool shown;      /* the notice was shown in this low period */
    int64_t shown_ms;
} ha_batt_mon_t;

void ha_batt_mon_init(ha_batt_mon_t *m, const ha_batt_mon_cfg_t *cfg);
/* One battery reading [mV] (< 0 = no reading). */
void ha_batt_mon_update(ha_batt_mon_t *m, int mv);
/* Should the notice be shown now? */
bool ha_batt_mon_due(const ha_batt_mon_t *m, int64_t now_ms);
/* The notice reached the screen. */
void ha_batt_mon_shown(ha_batt_mon_t *m, int64_t now_ms);

/* ---- watch face text ---- */
/* utc_ms -> "HH:MM" and "M월 D일 요일" at the given UTC offset (minutes).
 * Pure arithmetic (no TZ database); Korea has no DST. */
void ha_watch_format(int64_t utc_ms, int utc_offset_min, char time_out[8], char date_out[32]);
/* Text shown while no valid time exists. */
void ha_watch_format_unknown(char time_out[8], char date_out[32]);
/* Milliseconds until the displayed minute changes. */
int64_t ha_watch_ms_to_next_minute(int64_t utc_ms, int utc_offset_min);

/* DEMO ONLY: __DATE__ ("Nov 17 2026") + __TIME__ ("14:02:33"), taken as local
 * time at utc_offset_min, -> UTC ms. False if the strings do not parse. */
bool ha_watch_build_time_utc(const char *date, const char *time, int utc_offset_min,
                             int64_t *utc_ms);

/* Battery voltage [mV] -> 0..100 % (linear between empty and full). */
int ha_battery_pct(int mv, int empty_mv, int full_mv);

#ifdef __cplusplus
}
#endif
