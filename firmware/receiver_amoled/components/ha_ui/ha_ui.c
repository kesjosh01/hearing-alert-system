/*
 * AMOLED sub-receiver UI glue: receiver alerts + BOOT button + touch + link
 * edges + battery + timers -> presenter -> display, and the ACK after the
 * alert's screen has been drawn. Structure follows the main receiver's
 * ha_ui.c (firmware/receiver_c6, main 03e0336); this board has no vibration
 * motor, so the screen is the only output.
 *
 * Tasks
 *  - ui        (prio 5): the only task that draws. Blocks on its event queue
 *                        with a timeout = next deadline (blink step, hold time,
 *                        clock minute, battery read), so it sleeps otherwise.
 *  - ui_pump   (prio 5): ha_receiver_wait_alert(portMAX_DELAY) -> event queue.
 *  - ui_button (prio 5): debounces BOOT (GPIO9) after its interrupt.
 *  - ui_touch  (prio 5): reads the FT3168 after its INT (GPIO15) goes low.
 *  - ui_guard  (prio 6): display watchdog. If an accepted alert is still not
 *                        on screen (= not ACKed) after a few seconds it asks
 *                        the UI to re-initialise the panel, then reboots
 *                        (bounded; see ha_recovery.h).
 */
#include "ha_ui.h"

#include <inttypes.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "ha_board.h"
#include "ha_display.h"
#include "ha_events.h"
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

typedef enum { EV_ALERT, EV_BUTTON, EV_TOUCH, EV_RECOVER, EV_LINK } ev_type_t;
typedef struct {
    ev_type_t type;
    ha_alert_t alert;
    bool link_up; /* EV_LINK */
} ui_ev_t;

static QueueHandle_t s_q;
static TaskHandle_t s_button_task, s_touch_task;
static ha_presenter_t s_pres;
static ha_scene_t s_scene;
static ha_batt_mon_t s_bmon;
static int64_t s_next_blink = INT64_MAX, s_next_watch = INT64_MAX, s_next_batt = 0;
static uint32_t s_acked, s_not_acked;
static bool s_ever_linked;
static volatile bool s_busy; /* alert on screen or still waiting for it: no link reboot */

/* Alerts accepted but not (yet) on screen. ACKed later if a recovery redraw
 * shows them while they are still represented on the current screen. */
#define UNSHOWN_MAX 8
static ha_alert_t s_unshown[UNSHOWN_MAX];
static int s_unshown_n;
static bool s_display_suspect;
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

/* Read the PMU into the scene and the low-battery monitor.
 * Returns true if what the watch face shows changed. */
static bool battery_refresh(int64_t now) {
    s_next_batt = now + (int64_t)CONFIG_HA_UI_BATT_CHECK_S * 1000;
    ha_pmu_status_t st;
    int pct = -1;
    bool charging = false;
    if (ha_pmu_read(&st) == ESP_OK) {
        charging = st.charging;
        if (st.battery && st.mv > 0) {
            // From the voltage, not the PMU fuel gauge: on this board the gauge
            // stayed at 19 % while Vbat rose 3770 -> 3902 mV (watch_test 12/2).
            pct = ha_battery_pct(st.mv, CONFIG_HA_UI_BATT_EMPTY_MV, CONFIG_HA_UI_BATT_FULL_MV);
            ha_batt_mon_update(&s_bmon, st.mv);
        }
        ESP_LOGI(TAG, "battery: %s %d mV -> %d%% (PMU gauge %d%%) charging=%d vbus=%d",
                 st.battery ? "yes" : "no", st.mv, pct, st.pct, st.charging, st.vbus);
    }
    bool changed = pct != s_scene.battery_pct || charging != s_scene.charging;
    s_scene.battery_pct = pct;
    s_scene.charging = charging;
    return changed;
}

/* ---------------------------------------------------------------- time */

#if CONFIG_HA_UI_DEMO_BUILD_TIME
static int64_t s_build_utc;
static bool s_build_utc_ok;
#endif

/* Real time from S3 TIME_SYNC, else (demo option only) the build time. */
static bool current_utc(int64_t *utc) {
    uint32_t unc;
    ha_clock_state_t st = ha_receiver_get_time(utc, &unc);
    if (st == HA_CLOCK_SYNCED || st == HA_CLOCK_STALE) return true;
#if CONFIG_HA_UI_DEMO_BUILD_TIME
    if (s_build_utc_ok) {
        *utc = s_build_utc + (int64_t)CONFIG_HA_UI_DEMO_BUILD_TIME_OFFSET_S * 1000 + now_ms();
        return true;
    }
#endif
    return false;
}

/* Refresh the watch text. Returns true if it changed. */
static bool watch_refresh(int64_t now) {
    char t[8], d[32];
    int64_t utc;
    if (current_utc(&utc)) {
        ha_watch_format(utc, CONFIG_HA_UI_UTC_OFFSET_MIN, t, d);
        s_next_watch = now + ha_watch_ms_to_next_minute(utc, CONFIG_HA_UI_UTC_OFFSET_MIN) + 20;
    } else {
        ha_watch_format_unknown(t, d);
        s_next_watch = now + 5000; // look for TIME_SYNC again soon
    }
    bool changed = strcmp(t, s_scene.time) || strcmp(d, s_scene.date);
    memcpy(s_scene.time, t, sizeof(t));
    memcpy(s_scene.date, d, sizeof(d));
    return changed;
}

/* ------------------------------------------------------------- output */

static void display_failed(int64_t now) {
    if (!s_display_suspect)
        ESP_LOGE(TAG, "display problem: retrying the panel every %d s",
                 CONFIG_HA_UI_DISPLAY_RETRY_S);
    s_display_suspect = true;
    if (s_next_display_retry == INT64_MAX)
        s_next_display_retry = now + (int64_t)CONFIG_HA_UI_DISPLAY_RETRY_S * 1000;
}

/* Put the current scene on the panel (BLANK = panel off). Never re-inits. */
static bool draw(void) {
    if (!ha_display_ok()) return false;
    if (s_scene.screen == HA_SCR_BLANK) return ha_display_off() == ESP_OK;
    return ha_display_show(&s_scene) == ESP_OK;
}

/* Draw an alert screen as reliably as we can, before ACKing it:
 * refresh the panel state -> draw -> on failure one reset + init + redraw. */
static bool draw_alert(void) {
    if (!ha_display_ok() && ha_display_reinit() != ESP_OK) return false;
    ha_display_refresh();
    if (ha_display_show(&s_scene) == ESP_OK) return true;
    if (ha_display_reinit() != ESP_OK) return false;
    return ha_display_show(&s_scene) == ESP_OK;
}

static bool is_alert_screen(ha_screen_t s) {
    return s == HA_SCR_DOORBELL || s == HA_SCR_FIRE || s == HA_SCR_FIRE_DOORBELL;
}

/* Apply a presenter command. Returns true if the screen was drawn. */
static bool apply(ha_ui_cmd_t cmd, int64_t now) {
    if (cmd.screen == HA_UI_KEEP) return false;
    s_scene.screen = (ha_screen_t)cmd.screen;
    s_scene.blink = false; // every alert starts with its first frame
    s_next_blink = ha_screen_blinks(s_scene.screen) ? now + HA_UI_BLINK_MS : INT64_MAX;
    s_next_watch = INT64_MAX;
    bool ok;
    if (is_alert_screen(s_scene.screen)) {
        ok = draw_alert();
    } else {
        s_unshown_n = 0; // alert over: what was never shown stays un-ACKed
        if (s_scene.screen == HA_SCR_WATCH) {
            watch_refresh(now);
            battery_refresh(now);
        }
        ok = draw();
        if (ok && s_scene.screen == HA_SCR_LOW_BATTERY) ha_batt_mon_shown(&s_bmon, now);
    }
    ESP_LOGI(TAG, "screen %s%s", ha_screen_name(s_scene.screen), ok ? "" : " (NOT drawn)");
    return ok;
}

/* Is this alert visible on the screen currently shown? */
static bool represented(uint32_t event_id) {
    switch (s_scene.screen) {
    case HA_SCR_FIRE: return event_id == HA_EVENT_FIRE_ALARM;
    case HA_SCR_DOORBELL: return event_id == HA_EVENT_DOORBELL;
    case HA_SCR_FIRE_DOORBELL:
        return event_id == HA_EVENT_FIRE_ALARM || event_id == HA_EVENT_DOORBELL;
    default: return false;
    }
}

static void acked_one(const ha_alert_t *a) {
    if (ha_receiver_alert_displayed(a) == ESP_OK) {
        ++s_acked;
        s_displayed_ok = true; // display proven: refill the watchdog reboot budget
        if (s_degraded) ESP_LOGW(TAG, "display works again");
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
                 "(watchdog will recover; total not shown=%" PRIu32 ")",
                 a->event_id, a->seq, s_not_acked);
    }
}

/* Full panel re-init + redraw of whatever should be on screen now. */
static void recover_display(const char *why) {
    int64_t now = now_ms();
    ESP_LOGW(TAG, "display recovery (%s)", why);
    bool ok = ha_display_reinit() == ESP_OK;
    if (ok) {
        if (s_scene.screen == HA_SCR_WATCH) watch_refresh(now);
        ok = draw();
    }
    if (ok) {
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

static void on_link(bool up) {
    int64_t now = now_ms();
    bool never = !s_ever_linked && !up;
    s_ever_linked |= up;
    s_scene.link = up ? HA_LINK_UI_UP : HA_LINK_UI_DOWN;
    ESP_LOGI(TAG, "base unit %s", up ? "connected" : never ? "NOT found" : "NOT connected");
    ha_ui_cmd_t cmd = ha_presenter_on_link(&s_pres, up, never, now);
    if (cmd.screen != HA_UI_KEEP) apply(cmd, now);
    else if (s_scene.screen == HA_SCR_WATCH) draw(); // the watch shows the link state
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

static void on_button(void) {
    int64_t now = now_ms();
#if CONFIG_HA_UI_DEMO_BUTTON_CYCLE
    // Demo: black -> doorbell -> fire -> black, local only (no radio, no ACK).
    if (!ha_ui_state_is_alert(s_pres.state)) {
        apply(ha_presenter_on_alert(&s_pres, HA_EVENT_DOORBELL, now), now);
        return;
    }
    if (s_pres.state == HA_UI_DOORBELL) {
        apply(ha_presenter_on_alert(&s_pres, HA_EVENT_FIRE_ALARM, now), now);
        return;
    }
#endif
    apply(ha_presenter_on_button(&s_pres, now), now);
}

static void on_touch(void) {
    int64_t now = now_ms();
    ha_ui_cmd_t cmd = ha_presenter_on_touch(&s_pres, now);
    if (cmd.screen == HA_UI_KEEP && ha_ui_state_is_alert(s_pres.state))
        ESP_LOGI(TAG, "touch ignored during an alert (BOOT button dismisses it)");
    apply(cmd, now);
}

static void on_timers(int64_t now) {
    apply(ha_presenter_on_tick(&s_pres, now), now);
    if (now >= s_next_blink) {
        s_scene.blink = !s_scene.blink;
        draw();
        s_next_blink += HA_UI_BLINK_MS;
        if (s_next_blink <= now) s_next_blink = now + HA_UI_BLINK_MS; // fell behind
    }
    if (s_scene.screen == HA_SCR_WATCH && now >= s_next_watch && watch_refresh(now)) draw();
    if (now >= s_next_batt) {
        bool changed = battery_refresh(now);
        if (ha_batt_mon_due(&s_bmon, now)) {
            ESP_LOGW(TAG, "battery low");
            if (apply(ha_presenter_on_low_battery(&s_pres, now), now)) changed = false;
        }
        if (changed && s_scene.screen == HA_SCR_WATCH) draw();
    }
    if (now >= s_next_display_retry) {
        s_next_display_retry = INT64_MAX;
        recover_display("periodic retry");
    }
}

static int64_t next_deadline(void) {
    int64_t d = ha_presenter_deadline(&s_pres);
    if (s_next_blink < d) d = s_next_blink;
    if (s_scene.screen == HA_SCR_WATCH && s_next_watch < d) d = s_next_watch;
    if (s_next_batt < d) d = s_next_batt;
    if (s_next_display_retry < d) d = s_next_display_retry;
    return d;
}

static void ui_task(void *arg) {
    (void)arg;
    int64_t now = now_ms();
    battery_refresh(now);
    if (!ha_display_ok()) display_failed(now); // keep retrying the panel in the background
    // Boot self-test: the watch face for HA_UI_WATCH_SHOW_S, then black.
    apply(ha_presenter_on_button(&s_pres, now), now);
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
            switch (ev.type) {
            case EV_ALERT: on_alert(&ev.alert); break;
            case EV_RECOVER: recover_display("alert not on screen"); break;
            case EV_LINK: on_link(ev.link_up); break;
            case EV_TOUCH: on_touch(); break;
            case EV_BUTTON: on_button(); break;
            }
        }
        on_timers(now_ms());
        s_busy = ha_ui_state_is_alert(s_pres.state) || s_unshown_n > 0;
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
            ESP_LOGW(TAG, "watchdog: alert not on screen for %" PRId64 " ms -> panel re-init",
                     now - since);
            ui_ev_t ev = {.type = EV_RECOVER};
            xQueueSend(s_q, &ev, 0);
        } else if (act == HA_REC_REBOOT) {
            ESP_LOGE(TAG, "watchdog: alert not on screen for %" PRId64 " ms -> REBOOT "
                     "(%u/%d); the S3 still holds the event and will resend it",
                     now - since, rec.reboots, CONFIG_HA_UI_MAX_RECOVERY_REBOOTS);
            s_rtc_magic = REC_MAGIC;
            s_rtc_reboots = rec.reboots;
            vTaskDelay(pdMS_TO_TICKS(100)); // let the log go out
            esp_restart();
        } else if (act == HA_REC_DEGRADED) {
            s_degraded = true;
            ESP_LOGE(TAG, "watchdog: %d reboots did not bring the display back. Alerts are "
                     "NOT ACKed (no other output on this board); panel retried every %d s",
                     CONFIG_HA_UI_MAX_RECOVERY_REBOOTS, CONFIG_HA_UI_DISPLAY_RETRY_S);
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

/* ------------------------------------------------------ button / touch */

/* Both inputs are active-low level interrupts (also the light-sleep wakeup
 * source). The ISR disables the pin; the task re-arms it after release. */
static void input_isr(void *arg) {
    int pin = (int)(intptr_t)arg;
    gpio_intr_disable(pin);
    BaseType_t woken = pdFALSE;
    vTaskNotifyGiveFromISR(pin == CONFIG_HA_UI_GPIO_BUTTON ? s_button_task : s_touch_task,
                           &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void button_task(void *arg) {
    (void)arg;
    const int pin = CONFIG_HA_UI_GPIO_BUTTON;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(30)); // debounce
        if (gpio_get_level(pin) == 0) {
            ui_ev_t ev = {.type = EV_BUTTON};
            xQueueSend(s_q, &ev, 0);
        }
        while (gpio_get_level(pin) == 0) vTaskDelay(pdMS_TO_TICKS(20)); // wait for release
        vTaskDelay(pdMS_TO_TICKS(30));
        gpio_intr_enable(pin);
    }
}

static void touch_task(void *arg) {
    (void)arg;
    const int pin = CONFIG_HA_UI_GPIO_TOUCH_INT;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(20)); // let the controller wake up and report
        if (ha_touch_fingers() > 0) {
            ui_ev_t ev = {.type = EV_TOUCH};
            xQueueSend(s_q, &ev, 0);
            // One event per touch: wait for the finger to lift (max ~5 s).
            for (int i = 0; i < 100 && ha_touch_fingers() > 0; ++i) vTaskDelay(pdMS_TO_TICKS(50));
        }
        for (int i = 0; i < 20 && gpio_get_level(pin) == 0; ++i) vTaskDelay(pdMS_TO_TICKS(10));
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_intr_enable(pin);
    }
}

static esp_err_t input_init(int pin, const char *name, TaskFunction_t fn, TaskHandle_t *task) {
    if (pin < 0) return ESP_ERR_NOT_SUPPORTED;
    const gpio_config_t io = {.pin_bit_mask = 1ULL << pin,
                              .mode = GPIO_MODE_INPUT,
                              .pull_up_en = GPIO_PULLUP_ENABLE,
                              .intr_type = GPIO_INTR_LOW_LEVEL};
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    if (xTaskCreate(fn, name, 2560, NULL, 5, task) != pdPASS) return ESP_ERR_NO_MEM;
    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    if ((err = gpio_isr_handler_add(pin, input_isr, (void *)(intptr_t)pin)) != ESP_OK) return err;
    // Wake from automatic light-sleep when pressed / touched.
    gpio_wakeup_enable(pin, GPIO_INTR_LOW_LEVEL);
    esp_sleep_enable_gpio_wakeup();
    return ESP_OK;
}

/* ---------------------------------------------------------------- start */

esp_err_t ha_ui_early_init(void) {
    ha_board_early_init(CONFIG_HA_UI_GPIO_PA_CTRL); // speaker amplifier off
    return ESP_OK;
}

esp_err_t ha_ui_start(void) {
    if (s_q) return ESP_OK;
    s_q = xQueueCreate(CONFIG_HA_RX_ALERT_QUEUE_LEN + 4, sizeof(ui_ev_t));
    if (!s_q) return ESP_ERR_NO_MEM;

    const ha_display_cfg_t dcfg = {
        .clk = CONFIG_HA_DISP_GPIO_CLK, .d0 = CONFIG_HA_DISP_GPIO_D0,
        .d1 = CONFIG_HA_DISP_GPIO_D1, .d2 = CONFIG_HA_DISP_GPIO_D2,
        .d3 = CONFIG_HA_DISP_GPIO_D3, .cs = CONFIG_HA_DISP_GPIO_CS,
        .rst = CONFIG_HA_DISP_GPIO_RST, .spi_hz = CONFIG_HA_DISP_SPI_HZ,
        .x_offset = CONFIG_HA_DISP_X_OFFSET, .y_offset = CONFIG_HA_DISP_Y_OFFSET,
        .brightness = (uint8_t)CONFIG_HA_DISP_BRIGHTNESS,
    };
    const uint8_t prior_reboots = boot_reboot_count();
    esp_err_t derr = ha_display_start(&dcfg);
    if (derr != ESP_OK)
        ESP_LOGE(TAG, "display FAILED (%s): alerts are NOT ACKed until it recovers "
                 "(retry every %d s)", esp_err_to_name(derr), CONFIG_HA_UI_DISPLAY_RETRY_S);

    esp_err_t ierr = ha_board_i2c_init(CONFIG_HA_UI_GPIO_I2C_SDA, CONFIG_HA_UI_GPIO_I2C_SCL, 400000);
    esp_err_t perr = ierr == ESP_OK ? ha_pmu_init() : ierr;
    esp_err_t terr = ESP_ERR_NOT_SUPPORTED;
    if (ierr == ESP_OK && CONFIG_HA_UI_GPIO_TOUCH_INT >= 0) {
        terr = ha_touch_init(CONFIG_HA_UI_GPIO_TOUCH_RST);
        if (terr == ESP_OK)
            terr = input_init(CONFIG_HA_UI_GPIO_TOUCH_INT, "ui_touch", touch_task, &s_touch_task);
    }
    if (terr != ESP_OK) ESP_LOGW(TAG, "touch unavailable (%s)", esp_err_to_name(terr));
    esp_err_t berr = input_init(CONFIG_HA_UI_GPIO_BUTTON, "ui_button", button_task, &s_button_task);
    if (berr != ESP_OK) ESP_LOGW(TAG, "button unavailable (%s)", esp_err_to_name(berr));

#if CONFIG_HA_UI_DEMO_BUILD_TIME
    s_build_utc_ok = ha_watch_build_time_utc(__DATE__, __TIME__, CONFIG_HA_UI_UTC_OFFSET_MIN,
                                             &s_build_utc);
    ESP_LOGW(TAG, "DEMO clock from build time %s %s (+%ds); not a real time source",
             __DATE__, __TIME__, CONFIG_HA_UI_DEMO_BUILD_TIME_OFFSET_S);
#endif

    const ha_presenter_cfg_t pcfg = {
        .fire_hold_ms = CONFIG_HA_UI_FIRE_HOLD_MS,
        .doorbell_hold_ms = CONFIG_HA_UI_DOORBELL_HOLD_MS,
        .watch_show_ms = (uint32_t)CONFIG_HA_UI_WATCH_SHOW_S * 1000u,
        .lowbat_show_ms = (uint32_t)CONFIG_HA_UI_LOWBAT_SHOW_S * 1000u,
        .link_ok_ms = CONFIG_HA_UI_LINK_OK_MS,
        .link_lost_ms = CONFIG_HA_UI_LINK_LOST_MS,
    };
    ha_presenter_init(&s_pres, &pcfg);
    const ha_batt_mon_cfg_t bcfg = {3000, CONFIG_HA_UI_BATT_LOW_MV, CONFIG_HA_UI_BATT_OK_MV,
                                    CONFIG_HA_UI_BATT_LOW_COUNT,
                                    (uint32_t)CONFIG_HA_UI_LOWBAT_REPEAT_S * 1000u};
    ha_batt_mon_init(&s_bmon, &bcfg);
    s_scene.screen = HA_SCR_BLANK;
    s_scene.battery_pct = -1;
    s_scene.link = HA_LINK_UI_SEARCHING;
    ha_watch_format_unknown(s_scene.time, s_scene.date);

    if (xTaskCreate(ui_task, "ui", 4096, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ha_receiver_set_reboot_guard(reboot_guard, NULL);
    ha_receiver_set_link_callback(link_cb, NULL);
    if (ha_receiver_link_up()) link_cb(true, NULL); // linked before the UI was ready
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    if (xTaskCreate(guard_task, "ui_guard", 3072, (void *)(uintptr_t)prior_reboots, 6,
                    &s_guard_task) != pdPASS)
        return ESP_ERR_NO_MEM;
#else
    (void)prior_reboots;
#endif
    if (xTaskCreate(pump_task, "ui_pump", 2048, NULL, 5, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "UI started: display=%s touch=%s button=%s pmu=%s; hold fire=%dms "
             "doorbell=%dms; touch=watch, BOOT=watch/dismiss",
             ha_display_ok() ? "ok" : "FAIL", terr == ESP_OK ? "ok" : "none",
             berr == ESP_OK ? "ok" : "none", perr == ESP_OK ? "ok" : "FAIL",
             CONFIG_HA_UI_FIRE_HOLD_MS, CONFIG_HA_UI_DOORBELL_HOLD_MS);
    return ESP_OK;
}
