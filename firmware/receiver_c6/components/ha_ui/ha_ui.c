/*
 * C6 UI glue: receiver alerts + button + timers -> presenter -> display/motor,
 * and the ACK after the alert's screen has been drawn.
 *
 * Tasks
 *  - ui        (prio 5): the only task that draws. Blocks on its event queue
 *                        with a timeout = next deadline (blink step, hold time,
 *                        battery re-read), so it sleeps when nothing is due.
 *  - ui_pump   (prio 5): ha_receiver_wait_alert(portMAX_DELAY) -> event queue.
 *  - ui_button (prio 5): debounces the button after its interrupt; a press
 *                        released before HA_UI_LONG_PRESS_MS is a short press
 *                        (acted on at release), holding it that long is a
 *                        long press (2026-12-08).
 *  - ui_guard  (prio 6): display watchdog. If an accepted alert is still not
 *                        on screen (= not ACKed) after a few seconds it asks
 *                        the UI to re-initialise the LCD, then reboots the C6
 *                        (bounded; see ha_recovery.h). Independent of `ui`, so
 *                        a hung UI task is caught too.
 *  - ha_haptic (prio 4): plays vibration patterns (ha_haptic.c).
 *
 * Link to the S3 (2026-12-02): the receiver reports UP/DOWN edges (ha_link.h)
 * as EV_LINK. "Connected" is shown for HA_UI_LINK_NOTICE_MS while idle.
 * "Disconnected"/"not found" stays as the idle screen for as long as the link
 * is down (also after an alert ends) until the button dismisses it. The link
 * screens contain no time or date. Alerts always take the screen; a notice
 * never delays or replaces one.
 *
 * receiver/xiao (2026-12-02): with HA_UI_IDLE_BLANK the idle screen is black
 * with the backlight off. The button shows the battery screen for
 * HA_UI_IDLE_PEEK_S, a second press turns it off. Link-down screens still
 * show (backlight on). Every HA_UI_BATT_CHECK_S outside alerts the battery is
 * measured; when low (ha_batt_mon) a notice is shown without vibration.
 *
 * Button commands to the S3 (2026-12-08):
 *  - short press: besides stopping the alert on screen, the S3 is told to stop
 *    its light pattern for it (DISMISS with the alert's event id). On the idle
 *    screen a short press dismisses both FIRE and DOORBELL on the S3, since its
 *    light may outlast this screen's hold time.
 *  - long press (HA_UI_LONG_PRESS_MS): REBOOT_REQ. Idle: "본체를 재시작합니다"
 *    + one pulse; not linked or no answer: "재시작 요청 실패" + two pulses.
 *    During an alert only the vibration is given (the alert keeps the
 *    screen), and none during a fire so its repeating pattern is kept.
 */
#include "ha_ui.h"

#include <inttypes.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "ha_button.h"
#include "ha_display.h"
#include "ha_events.h"
#include "ha_haptic.h"
#include "ha_presenter.h"
#include "ha_receiver.h"
#include "ha_recovery.h"
#include "ha_screens.h"

#if CONFIG_HA_UI_REBOOT_AFTER_MS <= CONFIG_HA_UI_RECOVER_AFTER_MS
#error "HA_UI_REBOOT_AFTER_MS must be larger than HA_UI_RECOVER_AFTER_MS"
#endif
#if CONFIG_HA_RX_DIAG_LOG_CONSUMER
#error "Disable HA_RX_DIAG_LOG_CONSUMER: the real UI consumes (and ACKs) the alerts"
#endif

static const char *TAG = "ha_ui";

typedef enum { EV_ALERT, EV_BUTTON, EV_BUTTON_LONG, EV_RECOVER, EV_LINK, EV_CMD } ev_type_t;
typedef struct {
    ev_type_t type;
    ha_alert_t alert;
    bool link_up;     /* EV_LINK; EV_CMD: the S3 answered */
    uint8_t cmd_type; /* EV_CMD: HA_MSG_DISMISS / HA_MSG_REBOOT_REQ */
} ui_ev_t;

static QueueHandle_t s_q;
static TaskHandle_t s_button_task;
static ha_presenter_t s_pres;
static ha_scene_t s_scene;
static bool s_backlight;
static int64_t s_next_blink = INT64_MAX, s_next_batt = 0, s_backlight_off_at = INT64_MAX;

/* receiver/xiao: black idle (HA_UI_IDLE_BLANK) and the low-battery notice. */
static int64_t s_peek_until = INT64_MAX;   /* battery screen shown by the button ends */
static int64_t s_lowbat_until = INT64_MAX; /* low-battery notice ends */
static int64_t s_next_batt_check = INT64_MAX;
static uint32_t s_acked, s_not_acked;

/* Link notice state (ui task only, except s_busy which the receiver reads). */
static int64_t s_notice_until = INT64_MAX;  /* "connected" notice ends */
static bool s_ever_linked;
static ha_screen_t s_down_screen = HA_SCR_IDLE; /* idle screen while the link is down */
static volatile bool s_busy; /* alert on screen or still waiting for it: no link reboot */

/* Alerts accepted but not (yet) on screen. ACKed later if a recovery redraw
 * shows them while they are still represented on the current screen. */
#define UNSHOWN_MAX 8
static ha_alert_t s_unshown[UNSHOWN_MAX];
static int s_unshown_n;
static bool s_display_suspect;          /* an alert draw failed: keep retrying the LCD */
static int64_t s_next_display_retry = INT64_MAX;

/* Display watchdog state. The reboot counter survives esp_restart(). */
#define REC_MAGIC 0x48414443u /* "HADC" */
static RTC_NOINIT_ATTR uint32_t s_rtc_magic;
static RTC_NOINIT_ATTR uint32_t s_rtc_reboots;
static TaskHandle_t s_guard_task;
static volatile bool s_displayed_ok; /* ui -> guard: an alert reached the screen */
static bool s_degraded;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

/* ------------------------------------------------------------- battery */

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_adc_ch;
static bool s_batt_ok;

static void battery_init(void) {
#if CONFIG_HA_UI_BATT_DIVIDER_X100 > 0
    if (CONFIG_HA_UI_GPIO_BATT_ADC < 0) return;
    adc_unit_t unit;
    if (adc_oneshot_io_to_channel(CONFIG_HA_UI_GPIO_BATT_ADC, &unit, &s_adc_ch) != ESP_OK) return;
    const adc_oneshot_unit_init_cfg_t ucfg = {.unit_id = unit};
    const adc_oneshot_chan_cfg_t ccfg = {.atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    const adc_cali_curve_fitting_config_t cal = {
        .unit_id = unit, .chan = s_adc_ch, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT};
    if (adc_oneshot_new_unit(&ucfg, &s_adc) != ESP_OK ||
        adc_oneshot_config_channel(s_adc, s_adc_ch, &ccfg) != ESP_OK ||
        adc_cali_create_scheme_curve_fitting(&cal, &s_cali) != ESP_OK) {
        ESP_LOGW(TAG, "battery ADC unavailable");
        return;
    }
    s_batt_ok = true;
#endif
}

/* Battery voltage [mV] = ADC mV (16-sample average) x divider x calibration, or -1. */
static int battery_mv(void) {
    if (!s_batt_ok) return -1;
    int sum = 0, n = 0;
    for (int i = 0; i < 16; ++i) {
        int mv;
        if (adc_oneshot_get_calibrated_result(s_adc, s_cali, s_adc_ch, &mv) == ESP_OK) {
            sum += mv;
            ++n;
        }
    }
    if (!n) return -1;
    int64_t vbat = (int64_t)(sum / n) * CONFIG_HA_UI_BATT_DIVIDER_X100 * CONFIG_HA_UI_BATT_CAL_X1000;
    return (int)(vbat / 100000);
}

static int battery_pct(void) {
    int mv = battery_mv();
    if (mv < CONFIG_HA_UI_BATT_NONE_MV) return -1; // no battery / no reading: "--%"
    return ha_battery_pct(mv, CONFIG_HA_UI_BATT_EMPTY_MV, CONFIG_HA_UI_BATT_FULL_MV);
}

static ha_batt_mon_t s_batt_mon;

/* Idle screen: battery only (no time or date, 2026-12-02). Re-read once a
 * minute while idle; never when the battery is not measured. */
#define BATT_REFRESH_MS 60000

static bool battery_refresh(int64_t now) {
    s_next_batt = s_batt_ok ? now + BATT_REFRESH_MS : INT64_MAX;
    int pct = battery_pct();
    bool changed = pct != s_scene.battery_pct;
    s_scene.battery_pct = pct;
    return changed;
}

/* ------------------------------------------------------------- output */

static void backlight(bool on, int64_t now) {
    if (on != s_backlight) {
        ha_display_backlight(on);
        s_backlight = on;
    }
    s_backlight_off_at = INT64_MAX;
#if CONFIG_HA_UI_IDLE_BACKLIGHT_OFF_S > 0
    if (on && s_pres.state == HA_UI_IDLE)
        s_backlight_off_at = now + (int64_t)CONFIG_HA_UI_IDLE_BACKLIGHT_OFF_S * 1000;
#else
    (void)now;
#endif
}

/* Backlight follows the screen: off only on the black idle screen. */
static void backlight_for_screen(int64_t now) {
    backlight(s_scene.screen != HA_SCR_BLANK, now);
}

/* Screen to rest on when nothing else is shown: a pending link-down screen,
 * else black (HA_UI_IDLE_BLANK) or the battery screen. */
static ha_screen_t rest_screen(void) {
    if (s_down_screen != HA_SCR_IDLE) return s_down_screen;
#if CONFIG_HA_UI_IDLE_BLANK
    return HA_SCR_BLANK;
#else
    return HA_SCR_IDLE;
#endif
}

static void display_failed(int64_t now) {
    if (!s_display_suspect)
        ESP_LOGE(TAG, "display problem: retrying the LCD every %d s", CONFIG_HA_UI_DISPLAY_RETRY_S);
    s_display_suspect = true;
    if (s_next_display_retry == INT64_MAX)
        s_next_display_retry = now + (int64_t)CONFIG_HA_UI_DISPLAY_RETRY_S * 1000;
}

/* Plain redraw (blink, clock). Never re-initialises: the retry timer does. */
static bool draw(const ha_rect_t *area) {
    return ha_display_ok() && ha_display_draw(&s_scene, area) == ESP_OK;
}

/* Panel answered as expected (or read-back is off and cannot tell). */
static bool panel_healthy(void) {
    esp_err_t e = ha_display_check();
    return e == ESP_OK || e == ESP_ERR_NOT_SUPPORTED;
}

/* Draw an alert screen as reliably as we can, before ACKing it:
 * refresh the panel state -> (read-back check) -> draw -> on any failure
 * one hardware reset + full init + redraw. */
static bool draw_alert(void) {
    if (!ha_display_ok() && ha_display_reinit() != ESP_OK) return false;
    ha_display_refresh();
    if (!panel_healthy() && ha_display_reinit() != ESP_OK) return false;
    if (ha_display_draw(&s_scene, NULL) == ESP_OK && panel_healthy()) return true;
    if (ha_display_reinit() != ESP_OK) return false;
    return ha_display_draw(&s_scene, NULL) == ESP_OK && panel_healthy();
}

/* Apply a presenter command. Returns true if the screen was drawn. */
static bool apply(ha_ui_cmd_t cmd, int64_t now) {
    if (cmd.haptic == HA_HAP_STOP) ha_haptic_stop();
    else if (cmd.haptic >= 0) ha_haptic_play((ha_pattern_id_t)cmd.haptic);
    if (cmd.screen == HA_UI_KEEP) return false;
    s_notice_until = INT64_MAX; // an alert (or its end) replaces a link notice
    s_peek_until = s_lowbat_until = INT64_MAX;
    s_scene.screen = (ha_screen_t)cmd.screen;
    s_scene.blink = false; // every alert starts with the demo's first frame
    bool ok;
    if (s_scene.screen == HA_SCR_IDLE) {
        s_next_blink = INT64_MAX;
        s_unshown_n = 0; // alert over: what was never shown stays un-ACKed
        s_scene.screen = rest_screen(); // link still down: keep saying so; else black
        battery_refresh(now);
        ok = draw(NULL);
    } else {
        s_next_blink = now + HA_UI_BLINK_MS;
        ok = draw_alert();
    }
    backlight_for_screen(now);
    ESP_LOGI(TAG, "screen %s%s", ha_screen_name(s_scene.screen), ok ? "" : " (NOT drawn)");
    return ok;
}

/* Is this alert visible on the screen currently shown? */
static bool represented(uint32_t event_id) {
    switch (s_scene.screen) {
    case HA_SCR_FIRE: return event_id == HA_EVENT_FIRE_ALARM;
    case HA_SCR_DOORBELL: return event_id == HA_EVENT_DOORBELL;
    default: return false;
    }
}

static void acked_one(const ha_alert_t *a) {
    if (ha_receiver_alert_displayed(a) == ESP_OK) {
        ++s_acked;
        s_displayed_ok = true; // display proven: refill the watchdog reboot budget
        if (s_degraded) ESP_LOGW(TAG, "display works again; leaving vibration-only mode");
        s_degraded = false;
        s_display_suspect = false;
        s_next_display_retry = INT64_MAX;
    }
}

/* After a successful (re)draw: ACK earlier alerts that are now visible. */
static void ack_unshown(void) {
    int keep = 0;
    for (int i = 0; i < s_unshown_n; ++i) {
        if (represented(s_unshown[i].event_id)) {
            ESP_LOGW(TAG, "alert seq=%" PRIu32 " now on screen after recovery", s_unshown[i].seq);
            acked_one(&s_unshown[i]);
        } else {
            s_unshown[keep++] = s_unshown[i];
        }
    }
    s_unshown_n = keep;
}

static void on_alert(const ha_alert_t *a) {
    int64_t now = now_ms();
    ha_ui_cmd_t cmd = ha_presenter_on_alert(&s_pres, a->event_id, now);
    if (cmd.ignored) {
        // Doorbell during a fire (2026-12-08): deliberately not shown. Confirm
        // it so the S3 stops resending it and its next alerts are not held up.
        ESP_LOGI(TAG, "alert 0x%08" PRIx32 " seq=%" PRIu32 " ignored during the fire alarm; ACK",
                 a->event_id, a->seq);
        ha_receiver_alert_displayed(a);
        return;
    }
    bool drawn = apply(cmd, now);
    if (cmd.shown && drawn) {
        acked_one(a); // ACK: the alert is on screen
        ack_unshown();
    } else if (a->event_id == HA_EVENT_TEST) {
        ESP_LOGW(TAG, "TEST event: no screen; confirmed for diagnostics only");
        ha_receiver_alert_displayed(a);
    } else {
        ++s_not_acked;
        if (cmd.shown && s_unshown_n < UNSHOWN_MAX) s_unshown[s_unshown_n++] = *a;
        display_failed(now);
        ESP_LOGE(TAG, "alert 0x%08" PRIx32 " seq=%" PRIu32 " NOT on screen -> no ACK yet "
                 "(vibration %s; watchdog will recover; total not shown=%" PRIu32 ")",
                 a->event_id, a->seq, ha_haptic_ok() ? "on" : "unavailable", s_not_acked);
    }
}

/* Full LCD re-init + redraw of whatever should be on screen now. */
static void recover_display(const char *why) {
    int64_t now = now_ms();
    ESP_LOGW(TAG, "display recovery (%s)", why);
    bool ok = ha_display_reinit() == ESP_OK;
    if (ok) {
        if (s_scene.screen == HA_SCR_IDLE) battery_refresh(now);
        ok = ha_display_draw(&s_scene, NULL) == ESP_OK && panel_healthy();
    }
    if (ok) {
        const bool want = s_scene.screen != HA_SCR_BLANK;
        if (want && s_backlight) ha_display_backlight(true); // re-assert after the reset
        else backlight(want, now);
        ack_unshown();
        if (s_unshown_n == 0) {
            s_display_suspect = false;
            s_next_display_retry = INT64_MAX;
        }
        ESP_LOGW(TAG, "display recovered");
    } else {
        s_display_suspect = true;
        s_next_display_retry = now + (int64_t)CONFIG_HA_UI_DISPLAY_RETRY_S * 1000;
        ESP_LOGE(TAG, "display recovery failed; next try in %d s", CONFIG_HA_UI_DISPLAY_RETRY_S);
    }
}

/* Show a non-alert screen now (idle, battery peek, notice) with its backlight. */
static void show_screen(ha_screen_t scr, int64_t now) {
    s_scene.screen = scr;
    s_scene.blink = false;
    if (scr == HA_SCR_IDLE) battery_refresh(now);
    bool ok = draw(NULL);
    backlight_for_screen(now);
    ESP_LOGI(TAG, "screen %s%s", ha_screen_name(s_scene.screen), ok ? "" : " (NOT drawn)");
}

/* Idle screen (no alert): a link-down screen if one is pending, else black
 * (HA_UI_IDLE_BLANK) or the battery-only idle screen. */
static void show_idle(int64_t now) {
    s_notice_until = s_peek_until = s_lowbat_until = INT64_MAX;
    show_screen(rest_screen(), now);
}

/* Measure the battery (not during alerts) and show the notice when due. */
static void battery_check(int64_t now) {
    s_next_batt_check = now + (int64_t)CONFIG_HA_UI_BATT_CHECK_S * 1000;
    if (s_pres.state != HA_UI_IDLE) return; // motor current: try next time
    int mv = battery_mv();
    ha_batt_mon_update(&s_batt_mon, mv);
    ESP_LOGI(TAG, "battery: %d mV%s", mv,
             mv < CONFIG_HA_UI_BATT_NONE_MV ? " (no battery)" : s_batt_mon.low ? " (LOW)" : "");
    if (!ha_batt_mon_due(&s_batt_mon, now) || s_scene.screen == HA_SCR_LOW_BATTERY) return;
    s_notice_until = s_peek_until = INT64_MAX;
    s_lowbat_until = CONFIG_HA_UI_LOWBAT_SHOW_S > 0
                         ? now + (int64_t)CONFIG_HA_UI_LOWBAT_SHOW_S * 1000 : INT64_MAX;
    show_screen(HA_SCR_LOW_BATTERY, now); // no vibration
    ha_batt_mon_shown(&s_batt_mon, now);
}

static void on_link(bool up) {
    int64_t now = now_ms();
    bool never = !s_ever_linked && !up;
    s_ever_linked |= up;
    s_down_screen = up ? HA_SCR_IDLE : never ? HA_SCR_LINK_NOT_FOUND : HA_SCR_LINK_LOST;
    ESP_LOGI(TAG, "base unit %s", up ? "connected" : "NOT connected");
    if (s_pres.state != HA_UI_IDLE) return; // the alert keeps the screen; shown after it
#if CONFIG_HA_UI_LINK_LOST_VIBRATE
    if (!up) ha_haptic_play(HA_PAT_LINK_LOST);
#endif
    if (up && CONFIG_HA_UI_LINK_NOTICE_MS > 0) {
        s_peek_until = s_lowbat_until = INT64_MAX;
        show_screen(HA_SCR_LINK_OK, now);
        s_notice_until = now + CONFIG_HA_UI_LINK_NOTICE_MS;
    } else {
        show_idle(now);
    }
}

static void link_cb(bool up, void *ctx) {
    (void)ctx;
    ui_ev_t ev = {.type = EV_LINK, .link_up = up};
    if (xQueueSend(s_q, &ev, 0) != pdTRUE) ESP_LOGW(TAG, "UI queue full: link notice dropped");
}

static bool reboot_guard(void *ctx) {
    (void)ctx;
    return !s_busy;
}

/* Tell the S3 to stop its light pattern for these alerts (best effort; the
 * receiver logs a missing CMD_ACK). Nothing is sent while not linked. */
static void dismiss_on_s3(const uint32_t *ids, int n) {
    if (!ha_receiver_link_up()) return;
    for (int i = 0; i < n; ++i) ha_receiver_send_dismiss(ids[i]);
}

/* Restart notice / failure: only on a non-alert screen, for a few seconds. */
static void show_reboot_notice(bool ok, int64_t now) {
    if (s_pres.state != HA_UI_IDLE) {
        if (s_pres.state != HA_UI_FIRE) ha_haptic_play(ok ? HA_PAT_SELFTEST : HA_PAT_LINK_LOST);
        return;
    }
    ha_haptic_play(ok ? HA_PAT_SELFTEST : HA_PAT_LINK_LOST);
    s_peek_until = s_lowbat_until = INT64_MAX;
    show_screen(ok ? HA_SCR_S3_REBOOT : HA_SCR_S3_REBOOT_FAIL, now);
    s_notice_until = now + CONFIG_HA_UI_S3_REBOOT_NOTICE_MS;
}

static void on_long_press(void) {
    int64_t now = now_ms();
    esp_err_t err = ha_receiver_request_s3_reboot();
    ESP_LOGW(TAG, "button held %d ms: S3 restart %s", CONFIG_HA_UI_LONG_PRESS_MS,
             err == ESP_OK ? "requested" : "NOT possible (S3 not linked)");
    show_reboot_notice(err == ESP_OK, now);
}

/* Result of a button command from the receiver's command task. */
static void on_cmd_result(uint8_t type, bool acked) {
    if (type == HA_MSG_REBOOT_REQ && !acked) show_reboot_notice(false, now_ms());
    // acked: the S3 restarts now; the link screens follow on their own.
}

static void cmd_cb(uint8_t type, uint32_t value, bool acked, void *ctx) {
    (void)value;
    (void)ctx;
    ui_ev_t ev = {.type = EV_CMD, .link_up = acked, .cmd_type = type};
    if (xQueueSend(s_q, &ev, 0) != pdTRUE) ESP_LOGW(TAG, "UI queue full: command result dropped");
}

static void on_button(void) {
    int64_t now = now_ms();
#if CONFIG_HA_UI_DEMO_BUTTON_CYCLE
    // Demo: idle -> doorbell -> fire -> idle, local only (no radio, no ACK).
    if (s_pres.state == HA_UI_IDLE) {
        apply(ha_presenter_on_alert(&s_pres, HA_EVENT_DOORBELL, now), now);
        return;
    }
    if (s_pres.state == HA_UI_DOORBELL) {
        apply(ha_presenter_on_alert(&s_pres, HA_EVENT_FIRE_ALARM, now), now);
        return;
    }
#endif
    if (s_pres.state == HA_UI_IDLE) {
        // The S3 light may still show an alert this screen no longer does.
        static const uint32_t k_all[] = {HA_EVENT_FIRE_ALARM, HA_EVENT_DOORBELL};
        dismiss_on_s3(k_all, 2);
        switch (s_scene.screen) {
        case HA_SCR_LINK_LOST:
        case HA_SCR_LINK_NOT_FOUND: // dismiss a link screen
            s_down_screen = HA_SCR_IDLE;
            show_idle(now);
            break;
#if CONFIG_HA_UI_IDLE_BLANK
        case HA_SCR_BLANK: // black -> battery screen for a while
            s_peek_until = CONFIG_HA_UI_IDLE_PEEK_S > 0
                               ? now + (int64_t)CONFIG_HA_UI_IDLE_PEEK_S * 1000 : INT64_MAX;
            show_screen(HA_SCR_IDLE, now);
            break;
        default: // battery screen, link-ok or low-battery notice -> black
            show_idle(now);
            break;
#else
        case HA_SCR_LOW_BATTERY:
        case HA_SCR_LINK_OK:
        case HA_SCR_S3_REBOOT:
        case HA_SCR_S3_REBOOT_FAIL:
            show_idle(now);
            break;
        default:
            backlight(true, now); // wake the idle screen
            break;
#endif
        }
        return;
    }
    uint32_t ids[2];
    int n = ha_presenter_alert_ids(&s_pres, ids); // what this press stops
    apply(ha_presenter_on_button(&s_pres, now), now);
    dismiss_on_s3(ids, n);
}

static void on_timers(int64_t now) {
    apply(ha_presenter_on_tick(&s_pres, now), now);
    if (s_pres.state != HA_UI_IDLE && now >= s_next_blink) {
        s_scene.blink = !s_scene.blink;
        draw(NULL);
        s_next_blink += HA_UI_BLINK_MS;
        if (s_next_blink <= now) s_next_blink = now + HA_UI_BLINK_MS; // fell behind
    }
    if (s_pres.state == HA_UI_IDLE &&
        (now >= s_notice_until || now >= s_peek_until || now >= s_lowbat_until))
        show_idle(now);
    if (now >= s_next_batt_check) battery_check(now);
    if (s_pres.state == HA_UI_IDLE && s_scene.screen == HA_SCR_IDLE && now >= s_next_batt &&
        battery_refresh(now))
        draw(NULL);
    if (now >= s_next_display_retry) {
        s_next_display_retry = INT64_MAX;
        recover_display("periodic retry");
    }
    if (now >= s_backlight_off_at) {
        ha_display_backlight(false);
        s_backlight = false;
        s_backlight_off_at = INT64_MAX;
    }
}

static int64_t next_deadline(void) {
    int64_t d = ha_presenter_deadline(&s_pres);
    if (s_pres.state != HA_UI_IDLE) {
        if (s_next_blink < d) d = s_next_blink;
    } else if (s_scene.screen == HA_SCR_IDLE && s_next_batt < d) {
        d = s_next_batt; // battery % re-read only while it is on screen
    }
    if (s_peek_until < d) d = s_peek_until;
    if (s_lowbat_until < d) d = s_lowbat_until;
    if (s_next_batt_check < d) d = s_next_batt_check;
    if (s_backlight_off_at < d) d = s_backlight_off_at;
    if (s_next_display_retry < d) d = s_next_display_retry;
    if (s_notice_until < d) d = s_notice_until;
    return d;
}

static void ui_task(void *arg) {
    (void)arg;
    int64_t now = now_ms();
    battery_refresh(now);
    if (draw(NULL) && panel_healthy()) backlight_for_screen(now);
    else display_failed(now); // no LCD / init failed: keep retrying in the background
    if (s_batt_ok) s_next_batt_check = now + 5000; // first low-battery check soon after boot
    // Outputs are ready: from now on EVENTs are accepted (and ACKed once shown).
    ha_receiver_attach_consumer();
    for (;;) {
        int64_t d = next_deadline();
        TickType_t wait = portMAX_DELAY;
        if (d != INT64_MAX) {
            int64_t left = d - now_ms();
            wait = left > 0 ? pdMS_TO_TICKS(left) : 0;
        }
        ui_ev_t ev;
        if (xQueueReceive(s_q, &ev, wait) == pdTRUE) {
            if (ev.type == EV_ALERT) on_alert(&ev.alert);
            else if (ev.type == EV_RECOVER) recover_display("alert not on screen");
            else if (ev.type == EV_LINK) on_link(ev.link_up);
            else if (ev.type == EV_CMD) on_cmd_result(ev.cmd_type, ev.link_up);
            else if (ev.type == EV_BUTTON_LONG) on_long_press();
            else on_button();
        }
        on_timers(now_ms());
        s_busy = s_pres.state != HA_UI_IDLE || s_unshown_n > 0;
    }
}

static void pump_task(void *arg) {
    (void)arg;
    for (;;) {
        ui_ev_t ev = {.type = EV_ALERT};
        if (ha_receiver_wait_alert(&ev.alert, portMAX_DELAY)) {
            xQueueSend(s_q, &ev, portMAX_DELAY);
            if (s_guard_task) xTaskNotifyGive(s_guard_task); // start the display watchdog
        }
    }
}

/* ------------------------------------------------------- display watchdog */

static uint8_t boot_reboot_count(void) {
    esp_reset_reason_t why = esp_reset_reason();
    if (why == ESP_RST_SW && s_rtc_magic == REC_MAGIC && s_rtc_reboots <= 255) {
        ESP_LOGW(TAG, "restarted by the display watchdog (%u/%d consecutive)",
                 (unsigned)s_rtc_reboots, CONFIG_HA_UI_MAX_RECOVERY_REBOOTS);
        return (uint8_t)s_rtc_reboots;
    }
    s_rtc_magic = REC_MAGIC;
    s_rtc_reboots = 0;
    return 0;
}

#if CONFIG_HA_RX_ACK_ON_DISPLAY
static void guard_task(void *arg) {
    const ha_rec_cfg_t cfg = {CONFIG_HA_UI_RECOVER_AFTER_MS, CONFIG_HA_UI_REBOOT_AFTER_MS,
                              CONFIG_HA_UI_MAX_RECOVERY_REBOOTS};
    ha_rec_t rec;
    ha_rec_init(&rec, &cfg, (uint8_t)(uintptr_t)arg);
    for (;;) {
        if (s_displayed_ok) {
            s_displayed_ok = false;
            ha_rec_displayed_ok(&rec);
            s_rtc_reboots = 0;
        }
        int64_t since = 0, next, now = now_ms();
        bool waiting = ha_receiver_oldest_undisplayed(&since);
        ha_rec_action_t act = ha_rec_step(&rec, waiting, since, now, &next);
        if (act == HA_REC_ASK_UI) {
            ESP_LOGW(TAG, "watchdog: alert not on screen for %" PRId64 " ms -> LCD re-init",
                     now - since);
            ui_ev_t ev = {.type = EV_RECOVER};
            xQueueSend(s_q, &ev, 0);
        } else if (act == HA_REC_REBOOT) {
            ESP_LOGE(TAG, "watchdog: alert not on screen for %" PRId64 " ms -> REBOOT "
                     "(%u/%d); the S3 still holds the event and will resend it",
                     now - since, rec.reboots, CONFIG_HA_UI_MAX_RECOVERY_REBOOTS);
            s_rtc_magic = REC_MAGIC;
            s_rtc_reboots = rec.reboots;
            ha_haptic_stop();
            vTaskDelay(pdMS_TO_TICKS(100)); // let the log and motor-off go out
            esp_restart();
        } else if (act == HA_REC_DEGRADED) {
            s_degraded = true;
            ESP_LOGE(TAG, "watchdog: %d reboots did not bring the display back. "
                     "VIBRATION-ONLY mode: alerts still vibrate but are NOT ACKed; "
                     "LCD retried every %d s", CONFIG_HA_UI_MAX_RECOVERY_REBOOTS,
                     CONFIG_HA_UI_DISPLAY_RETRY_S);
        }
        TickType_t wait = portMAX_DELAY; // nothing waiting: sleep until the next alert
        if (next != INT64_MAX) {
            int64_t left = next - now_ms();
            wait = pdMS_TO_TICKS(left > 0 ? left + 10 : 10);
        }
        ulTaskNotifyTake(pdTRUE, wait);
    }
}
#endif /* CONFIG_HA_RX_ACK_ON_DISPLAY */

/* -------------------------------------------------------------- button */

static void button_isr(void *arg) {
    (void)arg;
    gpio_intr_disable(CONFIG_HA_UI_GPIO_BUTTON); // level interrupt: re-armed after release
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(s_button_task, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void button_task(void *arg) {
    (void)arg;
    const int pin = CONFIG_HA_UI_GPIO_BUTTON;
    ha_button_t btn;
    ha_button_init(&btn, CONFIG_HA_UI_LONG_PRESS_MS);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(30)); // debounce (demo: 30 ms)
        // Short press: sent on release. Long press: sent once while still held.
        bool pressed = gpio_get_level(pin) == 0;
        while (pressed) {
            if (ha_button_update(&btn, true, now_ms()) == HA_BTN_LONG) {
                ui_ev_t ev = {.type = EV_BUTTON_LONG};
                xQueueSend(s_q, &ev, 0);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            pressed = gpio_get_level(pin) == 0;
        }
        if (ha_button_update(&btn, false, now_ms()) == HA_BTN_SHORT) {
            ui_ev_t ev = {.type = EV_BUTTON};
            xQueueSend(s_q, &ev, 0);
        }
        vTaskDelay(pdMS_TO_TICKS(30));
        gpio_intr_enable(pin);
    }
}

static esp_err_t button_init(void) {
    const int pin = CONFIG_HA_UI_GPIO_BUTTON;
    if (pin < 0) return ESP_ERR_NOT_SUPPORTED;
    // The module has its own pull-up; the internal one only helps if unplugged.
    const gpio_config_t io = {.pin_bit_mask = 1ULL << pin,
                              .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE,
                              .intr_type = GPIO_INTR_LOW_LEVEL};
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    if (xTaskCreate(button_task, "ui_button", 2048, NULL, 5, &s_button_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    if ((err = gpio_isr_handler_add(pin, button_isr, NULL)) != ESP_OK) return err;
    // Wake from automatic light-sleep when pressed.
    gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    return ESP_OK;
}

/* ---------------------------------------------------------------- start */

esp_err_t ha_ui_early_init(void) {
    esp_err_t err = ha_haptic_init(CONFIG_HA_UI_GPIO_MOTOR, CONFIG_HA_UI_MOTOR_ACTIVE_HIGH);
    if (err != ESP_OK) ESP_LOGW(TAG, "motor pin: %s", esp_err_to_name(err));
    return err;
}

esp_err_t ha_ui_start(void) {
    if (s_q) return ESP_OK;
    s_q = xQueueCreate(CONFIG_HA_RX_ALERT_QUEUE_LEN + 2, sizeof(ui_ev_t));
    if (!s_q) return ESP_ERR_NO_MEM;

    const ha_display_cfg_t dcfg = {
        .sck = CONFIG_HA_DISP_GPIO_SCK, .mosi = CONFIG_HA_DISP_GPIO_MOSI,
        .cs = CONFIG_HA_DISP_GPIO_CS, .dc = CONFIG_HA_DISP_GPIO_DC,
        .rst = CONFIG_HA_DISP_GPIO_RST, .blk = CONFIG_HA_DISP_GPIO_BLK,
        .spi_hz = CONFIG_HA_DISP_SPI_HZ, .madctl = CONFIG_HA_DISP_MADCTL,
#if CONFIG_HA_DISP_INVERT
        .invert = true,
#endif
#if CONFIG_HA_DISP_READBACK
        .readback = true,
#endif
    };
    const uint8_t prior_reboots = boot_reboot_count();
    esp_err_t derr = ha_display_start(&dcfg);
    if (derr != ESP_OK)
        ESP_LOGE(TAG, "display FAILED (%s): alerts vibrate but are NOT ACKed until it "
                 "recovers (retry every %d s)", esp_err_to_name(derr), CONFIG_HA_UI_DISPLAY_RETRY_S);
    esp_err_t herr = ha_haptic_start(CONFIG_HA_UI_HAPTIC_MAX_MS);
    if (herr != ESP_OK) ESP_LOGE(TAG, "vibration FAILED (%s)", esp_err_to_name(herr));
    esp_err_t berr = button_init();
    if (berr != ESP_OK) ESP_LOGW(TAG, "button unavailable (%s)", esp_err_to_name(berr));
    battery_init();
#if CONFIG_HA_UI_SELFTEST
    if (ha_haptic_ok()) ha_haptic_play(HA_PAT_SELFTEST);
#endif
    if (!ha_display_ok() && !ha_haptic_ok()) {
        // Nothing can alert the user: stay detached so EVENTs are never ACKed.
        ESP_LOGE(TAG, "no output works; UI NOT attached (S3 log will show no ACK)");
        return ESP_FAIL;
    }

    const ha_presenter_cfg_t pcfg = {CONFIG_HA_UI_FIRE_HOLD_MS, CONFIG_HA_UI_DOORBELL_HOLD_MS};
    ha_presenter_init(&s_pres, &pcfg);
    const ha_batt_mon_cfg_t bcfg = {
        .none_mv = CONFIG_HA_UI_BATT_NONE_MV, .low_mv = CONFIG_HA_UI_BATT_LOW_MV,
        .ok_mv = CONFIG_HA_UI_BATT_OK_MV, .need = CONFIG_HA_UI_BATT_LOW_COUNT,
        .repeat_ms = (uint32_t)CONFIG_HA_UI_LOWBAT_REPEAT_S * 1000u,
    };
    ha_batt_mon_init(&s_batt_mon, &bcfg);
    s_scene.screen = rest_screen(); // black (HA_UI_IDLE_BLANK) or the battery screen
    s_scene.battery_pct = -1;
    if (xTaskCreate(ui_task, "ui", 4096, NULL, 5, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    ha_receiver_set_reboot_guard(reboot_guard, NULL);
    ha_receiver_set_link_callback(link_cb, NULL);
    ha_receiver_set_command_callback(cmd_cb, NULL);
    if (ha_receiver_link_up()) link_cb(true, NULL); // linked before the UI was ready
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    if (xTaskCreate(guard_task, "ui_guard", 3072, (void *)(uintptr_t)prior_reboots, 6,
                    &s_guard_task) != pdPASS)
        return ESP_ERR_NO_MEM;
#else
    (void)prior_reboots;
#endif
    if (xTaskCreate(pump_task, "ui_pump", 2048, NULL, 5, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "UI started: display=%s motor=%s button=%s battery=%s; "
             "hold fire=%dms doorbell=%dms; idle=%s",
             ha_display_ok() ? "ok" : "FAIL", ha_haptic_ok() ? "ok" : "FAIL",
             berr == ESP_OK ? "ok" : "none", s_batt_ok ? "ok" : "not measured",
             CONFIG_HA_UI_FIRE_HOLD_MS, CONFIG_HA_UI_DOORBELL_HOLD_MS,
             rest_screen() == HA_SCR_BLANK ? "black (button: battery)" : "battery screen");
    return ESP_OK;
}
