/*
 * What the AMOLED sub receiver shows for each input (pure C state machine).
 * No vibration motor on this board (2026-12-02): the output is a screen only.
 *
 * Inputs: alert (event id), BOOT button, touch, low battery, link edges, time.
 * Output: the screen to draw, plus "shown" = the alert is visible once that
 * screen has been drawn (the UI then sends the ACK).
 *
 * Alert priority (same as the main receiver, implementation_design 4-2):
 *   idle          + fire      -> FIRE
 *   idle          + doorbell  -> DOORBELL
 *   doorbell      + fire      -> FIRE (+ bell badge)
 *   fire          + doorbell  -> fire keeps going, bell badge added
 *   same kind again (S3 re-alert) -> hold time extended
 *   hold time over            -> idle
 *
 * Inputs (2026-12-02 decision):
 *                      touch               BOOT button
 *   idle (black)       watch for watch_ms  watch for watch_ms
 *   watch face         idle                idle
 *   doorbell / fire    IGNORED             idle (alert dismissed)
 *   low battery        idle                idle
 *   link notice        idle                idle
 * Touch never dismisses an alert, so a sleeve brushing the screen cannot
 * clear a fire alarm.
 *
 * Low battery (local only, never ACKed):
 *   idle / watch / link notice + low battery -> LOW_BATTERY for lowbat_show_ms
 * Link notices (local only):
 *   link up   while idle/watch/notice -> LINK_OK for link_ok_ms
 *   link down while idle/watch/notice -> LINK_LOST (or LINK_NOT_FOUND if never
 *                                        linked) for link_lost_ms
 *   during an alert or the low-battery notice the edge is not shown; the watch
 *   face always shows the current link state.
 * An alert always replaces the watch face and any notice at once.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "ha_screens.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HA_UI_IDLE = 0,     /* black screen, panel off */
    HA_UI_DOORBELL,
    HA_UI_FIRE,
    HA_UI_WATCH,        /* watch face shown by touch / button */
    HA_UI_LOW_BATTERY,  /* low-battery notice */
    HA_UI_NOTICE,       /* link notice (connected / lost / not found) */
} ha_ui_state_t;

/* True while a received alert (doorbell/fire) is being presented. */
bool ha_ui_state_is_alert(ha_ui_state_t s);

#define HA_UI_KEEP (-1) /* screen: no change */

typedef struct {
    int screen; /* HA_UI_KEEP or ha_screen_t */
    bool shown; /* the alert is on screen once `screen` is drawn -> ACK it */
} ha_ui_cmd_t;

typedef struct {
    uint32_t fire_hold_ms;     /* 0 = until the button */
    uint32_t doorbell_hold_ms; /* 0 = until the button */
    uint32_t watch_show_ms;    /* watch face time after touch/button (0 = until next input) */
    uint32_t lowbat_show_ms;   /* low-battery screen time (0 = until input) */
    uint32_t link_ok_ms;       /* "connected" notice (0 = not shown) */
    uint32_t link_lost_ms;     /* "lost" / "not found" notice (0 = not shown) */
} ha_presenter_cfg_t;

typedef struct {
    ha_presenter_cfg_t cfg;
    ha_ui_state_t state;
    ha_screen_t notice;  /* screen of HA_UI_NOTICE */
    bool doorbell_too;   /* a doorbell arrived during (or just before) the fire */
    int64_t until_ms;    /* INT64_MAX = no timeout */
} ha_presenter_t;

void ha_presenter_init(ha_presenter_t *p, const ha_presenter_cfg_t *cfg);
ha_ui_cmd_t ha_presenter_on_alert(ha_presenter_t *p, uint32_t event_id, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_button(ha_presenter_t *p, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_touch(ha_presenter_t *p, int64_t now_ms);
ha_ui_cmd_t ha_presenter_on_tick(ha_presenter_t *p, int64_t now_ms);
/* Show the low-battery notice. Not over an alert or another low-battery
 * notice: returns screen = HA_UI_KEEP (not shown) then. */
ha_ui_cmd_t ha_presenter_on_low_battery(ha_presenter_t *p, int64_t now_ms);
/* Link edge. never_linked: down without any UP since boot ("not found"). */
ha_ui_cmd_t ha_presenter_on_link(ha_presenter_t *p, bool up, bool never_linked, int64_t now_ms);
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
