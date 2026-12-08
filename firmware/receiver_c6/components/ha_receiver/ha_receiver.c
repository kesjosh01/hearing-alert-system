/*
 * C6 receiver (Seeed XIAO ESP32-C6) glue around the portable ha_rx / ha_time
 * core.
 *
 * Tasks:
 *  - rx task: blocks in recvfrom() (no timeout, no polling) so the CPU can
 *    auto light-sleep; owns s_rx (duplicate state) and sends ACKs.
 *  - housekeeping task: HELLO, POWER_STATE, PM_STATS every HELLO interval and
 *    immediately after (re)acquiring an IP; enables auto light-sleep after the
 *    boot grace period.
 *  - Wi-Fi/IP event handler: only calls the non-blocking esp_wifi_connect()
 *    and sets event bits.
 *
 * Power: WIFI_PS_MIN_MODEM keeps the association and wakes the radio for each
 * DTIM beacon of the S3 AP (100 TU x DTIM 3 = 307.2 ms nominal). Together with
 * PM + tickless idle the CPU enters light-sleep automatically when idle. No
 * manual esp_light_sleep_start() loop is used.
 */
#include "ha_receiver.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_pm.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "driver/gpio.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"

#include "ha_config.h"
#include "ha_link.h"
#include "ha_proto.h"
#include "ha_rx_pending.h"

#if !CONFIG_IDF_TARGET_ESP32C6
#error "ha_receiver is the ESP32-C6 (XIAO) STA receiver"
#endif
#if !CONFIG_PM_ENABLE || !CONFIG_FREERTOS_USE_TICKLESS_IDLE
#error "C6 receiver requires CONFIG_PM_ENABLE and CONFIG_FREERTOS_USE_TICKLESS_IDLE"
#endif
#if CONFIG_HA_RX_PM_REPORT && !CONFIG_PM_PROFILING
#error "CONFIG_HA_RX_PM_REPORT needs CONFIG_PM_PROFILING for the SDK sleep counters"
#endif

static const char *TAG = "ha_receiver";

#if CONFIG_HA_RX_ACK_ON_DISPLAY
#define HA_RX_ACK_MODE_STR "after display"
#else
#define HA_RX_ACK_MODE_STR "on acceptance"
#endif

#define GOT_IP_BIT BIT0
#define HELLO_DUE_BIT BIT1
#define LINK_BIT BIT2 /* wake housekeeping: Wi-Fi edge or first S3 frame while not linked */

static EventGroupHandle_t s_bits;
static QueueHandle_t s_alert_q;
static SemaphoreHandle_t s_state_lock; /* stats copy + clock */
static volatile bool s_consumer;
static ha_rx_t s_rx;
#if CONFIG_HA_RX_ACK_ON_DISPLAY
static ha_rx_pending_t s_pending; /* accepted, waiting for the screen; under s_state_lock */
#endif
static ha_clock_t s_clock;
static uint32_t s_rx_session; /* receiver boot session (HELLO session field) */
static int s_fd = -1;
static struct sockaddr_in s_ap;
static uint32_t s_not_accepted_logged;

/* Link to the S3 (ha_link.h). s_link is guarded by s_state_lock. */
static ha_link_t s_link;
static ha_receiver_link_cb_t s_link_cb;
static void *s_link_ctx;
static ha_receiver_reboot_guard_t s_reboot_guard;
static void *s_reboot_ctx;
static volatile bool s_link_up;
static esp_timer_handle_t s_rejoin_timer;
static uint32_t s_wifi_fails; /* consecutive drops without an IP (event loop task) */

/* Button commands to the S3 (2026-12-08). */
typedef struct {
    uint8_t type;   /* HA_MSG_DISMISS / HA_MSG_REBOOT_REQ */
    uint32_t value; /* event id / HA_REBOOT_MAGIC */
} rx_cmd_t;
static QueueHandle_t s_cmd_q;
static TaskHandle_t s_cmd_task;
static volatile uint32_t s_cmd_acked_seq; /* rx task -> command task */
static ha_receiver_cmd_cb_t s_cmd_cb;
static void *s_cmd_ctx;

/* Consecutive link restarts, kept across esp_restart(). */
#define LINK_RTC_MAGIC 0x484C4E4Bu /* "HLNK" */
static RTC_NOINIT_ATTR uint32_t s_rtc_link_magic;
static RTC_NOINIT_ATTR uint32_t s_rtc_link_reboots;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }
static void send_v1(uint8_t type, uint32_t session, uint32_t seq, uint32_t value);

/* ------------------------------------------------------------- public API */

esp_err_t ha_receiver_attach_consumer(void) {
    if (!s_alert_q) return ESP_ERR_INVALID_STATE;
    s_consumer = true;
    ESP_LOGI(TAG, "UI consumer attached; EVENTs will be accepted and ACKed");
    return ESP_OK;
}

void ha_receiver_detach_consumer(void) {
    s_consumer = false;
    ESP_LOGW(TAG, "UI consumer detached; EVENTs will not be ACKed");
}

bool ha_receiver_consumer_attached(void) { return s_consumer; }

bool ha_receiver_wait_alert(ha_alert_t *out, TickType_t wait) {
    return s_alert_q && xQueueReceive(s_alert_q, out, wait) == pdTRUE;
}

esp_err_t ha_receiver_alert_displayed(const ha_alert_t *a) {
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    if (!s_state_lock || !a) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    bool was_pending = ha_rx_pending_take(&s_pending, a->s3_session, a->seq, a->event_id);
    xSemaphoreGive(s_state_lock);
    if (!was_pending) {
        ESP_LOGW(TAG, "displayed seq=%" PRIu32 " was not waiting for display; no ACK", a->seq);
        return ESP_ERR_NOT_FOUND;
    }
    send_v1(HA_MSG_ACK, a->s3_session, a->seq, a->event_id);
    ESP_LOGI(TAG, "EVENT displayed id=0x%08" PRIx32 "(%s) seq=%" PRIu32 " -> ACK (%" PRId64
             " ms after reception)", a->event_id, ha_event_name(a->event_id), a->seq,
             now_ms() - a->received_mono_ms);
    return ESP_OK;
#else
    (void)a;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

bool ha_receiver_oldest_undisplayed(int64_t *since) {
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    if (!s_state_lock) return false;
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    bool any = ha_rx_pending_oldest(&s_pending, now_ms(), since);
    xSemaphoreGive(s_state_lock);
    return any;
#else
    (void)since;
    return false;
#endif
}

void ha_receiver_set_link_callback(ha_receiver_link_cb_t cb, void *ctx) {
    s_link_ctx = ctx;
    s_link_cb = cb;
}

bool ha_receiver_link_up(void) { return s_link_up; }

void ha_receiver_set_reboot_guard(ha_receiver_reboot_guard_t guard, void *ctx) {
    s_reboot_ctx = ctx;
    s_reboot_guard = guard;
}

static esp_err_t queue_command(uint8_t type, uint32_t value) {
    if (!s_cmd_q) return ESP_ERR_INVALID_STATE;
    if (!s_link_up) {
        ESP_LOGW(TAG, "%s not sent: S3 not linked", type == HA_MSG_DISMISS ? "DISMISS" : "REBOOT_REQ");
        return ESP_ERR_INVALID_STATE;
    }
    rx_cmd_t c = {type, value};
    // A restart request goes ahead of queued dismisses: the S3 may be the
    // reason they are not answered.
    BaseType_t ok = type == HA_MSG_REBOOT_REQ ? xQueueSendToFront(s_cmd_q, &c, 0)
                                              : xQueueSend(s_cmd_q, &c, 0);
    if (ok != pdTRUE) {
        ESP_LOGW(TAG, "command queue full: type=%u dropped", type);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ha_receiver_send_dismiss(uint32_t event_id) {
    if (event_id != HA_EVENT_FIRE_ALARM && event_id != HA_EVENT_DOORBELL) return ESP_ERR_INVALID_ARG;
    return queue_command(HA_MSG_DISMISS, event_id);
}

esp_err_t ha_receiver_request_s3_reboot(void) {
    return queue_command(HA_MSG_REBOOT_REQ, HA_REBOOT_MAGIC);
}

void ha_receiver_set_command_callback(ha_receiver_cmd_cb_t cb, void *ctx) {
    s_cmd_ctx = ctx;
    s_cmd_cb = cb;
}

/* One command at a time, in order: send, wait for CMD_ACK, retry same seq. */
static void cmd_task(void *arg) {
    (void)arg;
    uint32_t seq = 0;
    for (;;) {
        rx_cmd_t c;
        if (xQueueReceive(s_cmd_q, &c, portMAX_DELAY) != pdTRUE) continue;
        const char *name = c.type == HA_MSG_DISMISS ? "DISMISS" : "REBOOT_REQ";
        if (++seq == 0) seq = 1;
        bool acked = false;
        for (int attempt = 1; attempt <= CONFIG_HA_RX_CMD_ATTEMPTS && !acked; ++attempt) {
            if (!(xEventGroupGetBits(s_bits) & GOT_IP_BIT)) break; // Wi-Fi gone: give up
            ulTaskNotifyTake(pdTRUE, 0); // drop a stale wake-up
            send_v1(c.type, s_rx_session, seq, c.value);
            ESP_LOGI(TAG, "%s seq=%" PRIu32 " value=0x%08" PRIx32 " attempt=%d", name, seq, c.value,
                     attempt);
            int64_t until = now_ms() + HA_TX_ACK_WAIT_MS;
            for (;;) {
                if (s_cmd_acked_seq == seq) {
                    acked = true;
                    break;
                }
                int64_t left = until - now_ms();
                if (left <= 0) break;
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(left) + 1);
            }
        }
        if (acked) ESP_LOGI(TAG, "%s seq=%" PRIu32 " confirmed by the S3 (CMD_ACK)", name, seq);
        else ESP_LOGW(TAG, "%s seq=%" PRIu32 ": no CMD_ACK from the S3", name, seq);
        ha_receiver_cmd_cb_t cb = s_cmd_cb;
        if (cb) cb(c.type, c.value, acked, s_cmd_ctx);
    }
}

/* Any valid frame from the S3 proves its application is alive. */
static void link_heard(void) {
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    ha_link_heard(&s_link, now_ms());
    bool up = s_link.state == HA_LINK_UP;
    xSemaphoreGive(s_state_lock);
    if (!up) xEventGroupSetBits(s_bits, LINK_BIT); // report "connected" now
}

ha_clock_state_t ha_receiver_get_time(int64_t *utc_ms, uint32_t *uncertainty_ms) {
    if (!s_state_lock) return HA_CLOCK_UNSYNCED;
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    ha_clock_state_t st = ha_clock_now(&s_clock, now_ms(), utc_ms, uncertainty_ms);
    xSemaphoreGive(s_state_lock);
    return st;
}

void ha_receiver_get_stats(ha_rx_stats_t *out) {
    memset(out, 0, sizeof(*out));
    if (!s_state_lock) return;
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    *out = s_rx.stats;
    xSemaphoreGive(s_state_lock);
}

/* ------------------------------------------------------------------ power */

static void configure_pm(bool light_sleep) {
    const esp_pm_config_t cfg = {
        .max_freq_mhz = 160,
        .min_freq_mhz = 40,
        .light_sleep_enable = light_sleep,
    };
    ESP_ERROR_CHECK(esp_pm_configure(&cfg));
}

#if CONFIG_HA_RX_PM_REPORT
/* SDK successful/rejected light-sleep counters via the public profiling API
 * (same method as the 2026-10-30 verification). */
static bool get_sleep_counts(uint32_t *slept, uint32_t *rejected) {
    char *buffer = NULL;
    size_t length = 0;
    FILE *stream = open_memstream(&buffer, &length);
    if (!stream) return false;
    esp_err_t err = esp_pm_dump_locks(stream);
    fclose(stream);
    bool ok = false;
    if (err == ESP_OK && buffer) {
        const char *s = strstr(buffer, "light_sleep_counts:");
        ok = s && sscanf(s, "light_sleep_counts:%" SCNu32 " light_sleep_reject_counts:%" SCNu32,
                         slept, rejected) == 2;
    }
    free(buffer);
    return ok;
}
#endif

/* ------------------------------------------------------------------- send */

static void send_v1(uint8_t type, uint32_t session, uint32_t seq, uint32_t value) {
    ha_v1_frame_t f = {type, session, seq, value};
    uint8_t buf[HA_V1_LEN];
    ha_v1_encode(&f, buf);
    if (sendto(s_fd, buf, sizeof(buf), 0, (struct sockaddr *)&s_ap, sizeof(s_ap)) != sizeof(buf))
        ESP_LOGW(TAG, "sendto type=%u errno=%d", type, errno);
}

/* -------------------------------------------------------------- receive */

/* Consumer hand-off used by ha_rx_handle_event(): must not block. */
static bool accept_alert(void *ctx, const ha_v1_frame_t *f) {
    (void)ctx;
    if (!s_consumer) return false;
    int64_t now = now_ms();
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    // Runs under s_state_lock (inside ha_rx_handle_event).
    if (!ha_rx_pending_has_room(&s_pending, now)) return false;
#endif
    ha_alert_t a = {f->value, f->session, f->seq, now};
    if (xQueueSend(s_alert_q, &a, 0) != pdTRUE) return false;
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    ha_rx_pending_add(&s_pending, f->session, f->seq, f->value, now); // room checked above
#endif
    return true;
}

static void handle_event(const ha_v1_frame_t *f) {
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    ha_rx_outcome_t o = ha_rx_handle_event(&s_rx, f, accept_alert, NULL);
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    // Accepted but not on screen yet: the ACK is sent by ha_receiver_alert_displayed().
    bool waiting = ha_rx_pending_contains(&s_pending, f->session, f->seq);
#else
    bool waiting = false;
#endif
    xSemaphoreGive(s_state_lock);
    // ACK repeats the received three fields (only after acceptance/dup check).
    if (ha_rx_should_ack(o) && !waiting) send_v1(HA_MSG_ACK, f->session, f->seq, f->value);
    switch (o) {
    case HA_RX_ACK_NEW:
        ESP_LOGI(TAG, "EVENT accepted id=0x%08" PRIx32 "(%s) session=%" PRIu32 " seq=%" PRIu32 "%s",
                 f->value, ha_event_name(f->value), f->session, f->seq,
                 waiting ? "; ACK after display" : "");
        break;
    case HA_RX_ACK_DUPLICATE:
    case HA_RX_ACK_STALE:
        if (waiting)
            ESP_LOGI(TAG, "EVENT %s seq=%" PRIu32 "; not displayed yet, no ACK",
                     ha_rx_outcome_name(o), f->seq);
        else
            ESP_LOGI(TAG, "EVENT %s seq=%" PRIu32 "; re-ACK without new alert",
                     ha_rx_outcome_name(o), f->seq);
        break;
    case HA_RX_DROP_NOT_ACCEPTED:
        // Rate-limited: the S3 retransmits the same event until accepted.
        if (s_not_accepted_logged++ % 20 == 0)
            ESP_LOGW(TAG, "EVENT seq=%" PRIu32 " NOT accepted (%s); no ACK",
                     f->seq, s_consumer ? "alert queue full" : "no UI consumer attached");
        break;
    default:
        ESP_LOGW(TAG, "EVENT dropped (%s) session=%" PRIu32 " seq=%" PRIu32 " id=0x%08" PRIx32,
                 ha_rx_outcome_name(o), f->session, f->seq, f->value);
        break;
    }
}

static void handle_time(const uint8_t *buf, int n) {
    ha_time_sync_t m;
    ha_decode_result_t dr = ha_time_sync_decode(buf, (size_t)n, &m);
    if (dr != HA_DEC_OK) {
        ESP_LOGD(TAG, "TIME_SYNC dropped: %s", ha_decode_result_name(dr));
        return;
    }
    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    ha_time_apply_t r = ha_clock_apply(&s_clock, &m, now_ms());
    xSemaphoreGive(s_state_lock);
    link_heard();
    ESP_LOGI(TAG, "TIME_SYNC seq=%" PRIu32 " %s", m.seq,
             r == HA_TIME_APPLIED ? "applied" : "ignored (old)");
}

static void rx_task(void *arg) {
    (void)arg;
    for (;;) {
        uint8_t buf[HA_RX_BUFFER_LEN]; // one byte larger than any valid frame
        struct sockaddr_in from = {0};
        socklen_t from_len = sizeof(from);
        int n = recvfrom(s_fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &from_len);
        if (n < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                ESP_LOGW(TAG, "recvfrom errno=%d", errno);
                vTaskDelay(pdMS_TO_TICKS(100));
            }
            continue;
        }
        // Only the S3 AP address and the protocol port are accepted.
        if (from.sin_addr.s_addr != s_ap.sin_addr.s_addr || from.sin_port != s_ap.sin_port)
            continue;
        int ver = ha_frame_version(buf, (size_t)n);
        if (ver == HA_V2_VERSION) {
            handle_time(buf, n);
            continue;
        }
        ha_v1_frame_t f;
        ha_decode_result_t dr = ha_v1_decode(buf, (size_t)n, &f);
        if (dr != HA_DEC_OK) {
            ESP_LOGD(TAG, "drop len=%d: %s", n, ha_decode_result_name(dr));
            continue;
        }
        if (f.type == HA_MSG_EVENT) {
            link_heard();
            handle_event(&f);
        } else if (f.type == HA_MSG_HELLO_ACK) {
            if (ha_v1_hello_ack_fields_valid(&f, s_rx_session)) link_heard();
            else ESP_LOGD(TAG, "HELLO_ACK for another receiver boot ignored");
        } else if (f.type == HA_MSG_CMD_ACK) {
            if (ha_v1_cmd_ack_fields_valid(&f, s_rx_session)) {
                link_heard();
                s_cmd_acked_seq = f.seq;
                if (s_cmd_task) xTaskNotifyGive(s_cmd_task);
            }
        }
        // HELLO/ACK/PM/POWER are receiver->S3 only: wrong direction, ignored.
    }
}

/* ---------------------------------------------------------- housekeeping */

static int64_t min64(int64_t a, int64_t b) { return a < b ? a : b; }

static void link_reboot(uint8_t reboots) {
    ESP_LOGE(TAG, "LINK: no S3 for %d s -> restarting the receiver (%u/%d in a row)",
             CONFIG_HA_RX_LINK_REBOOT_S, reboots, CONFIG_HA_RX_LINK_MAX_REBOOTS);
    s_rtc_link_magic = LINK_RTC_MAGIC;
    s_rtc_link_reboots = reboots;
    vTaskDelay(pdMS_TO_TICKS(200)); // let the log go out
    esp_restart();
}

static void report_link(bool up, ha_link_state_t st) {
    s_link_up = up;
    if (up) {
        s_rtc_link_reboots = 0;
        ESP_LOGI(TAG, "LINK UP: S3 base unit answered");
    } else {
        ESP_LOGW(TAG, "LINK DOWN (%s): %s", ha_link_state_name(st),
                 (xEventGroupGetBits(s_bits) & GOT_IP_BIT) ? "Wi-Fi up but the S3 is silent"
                                                            : "S3 Wi-Fi not joined");
    }
    ha_receiver_link_cb_t cb = s_link_cb;
    if (cb) cb(up, s_link_ctx);
}

/* HELLO (fast while not linked), status reports, link monitor, auto light-sleep. */
static void housekeeping_task(void *arg) {
    (void)arg;
    bool light_sleep = false;
    int64_t next_hello = 0, next_report = 0;
    for (;;) {
        int64_t now = now_ms();
        if (!light_sleep && now >= CONFIG_HA_RX_LIGHT_SLEEP_DELAY_MS) {
            configure_pm(true);
            light_sleep = true;
            ESP_LOGI(TAG, "auto light-sleep enabled; USB console may pause (see S3 log C3_PM)");
        }
        bool ip = xEventGroupGetBits(s_bits) & GOT_IP_BIT;

        ha_receiver_reboot_guard_t guard = s_reboot_guard;
        bool may_reboot = !guard || guard(s_reboot_ctx);
        xSemaphoreTake(s_state_lock, portMAX_DELAY);
        ha_link_wifi(&s_link, ip, now);
        ha_link_action_t act = ha_link_poll(&s_link, now, may_reboot);
        ha_link_state_t st = s_link.state;
        uint8_t reboots = s_link.reboots;
        int64_t link_due = ha_link_deadline(&s_link);
        xSemaphoreGive(s_state_lock);
        if (act.became_up) {
            report_link(true, st);
            next_hello = now + HA_HELLO_INTERVAL_MS; // HELLO_ACK just proved the path
        }
        if (act.became_down) report_link(false, st);
        if (act.reconnect) {
            ESP_LOGW(TAG, "LINK: Wi-Fi up but no S3 answer -> rejoining");
            s_wifi_fails = 0;
            esp_wifi_disconnect(); // the disconnect event joins again at once
        }
        if (act.reboot) link_reboot(reboots);

        if (ip && now >= next_hello) {
            send_v1(HA_MSG_HELLO, s_rx_session, 0, 0);
            next_hello = now + (st == HA_LINK_UP ? HA_HELLO_INTERVAL_MS : HA_HELLO_FAST_MS);
        }
        if (ip && now >= next_report) {
            wifi_ps_type_t ps = WIFI_PS_NONE;
            esp_wifi_get_ps(&ps);
            send_v1(HA_MSG_POWER_STATE, s_rx_session, light_sleep ? 1 : 0, (uint32_t)ps);
#if CONFIG_HA_RX_PM_REPORT
            uint32_t slept = 0, rejected = 0;
            if (light_sleep && get_sleep_counts(&slept, &rejected))
                send_v1(HA_MSG_PM_STATS, s_rx_session, slept, rejected);
#endif
            next_report = now + HA_HELLO_INTERVAL_MS;
        }

        int64_t due = link_due;
        if (ip) due = min64(due, min64(next_hello, next_report));
        if (!light_sleep) due = min64(due, CONFIG_HA_RX_LIGHT_SLEEP_DELAY_MS);
        TickType_t wait = portMAX_DELAY;
        if (due != INT64_MAX) {
            int64_t left = due - now_ms();
            wait = left > 0 ? pdMS_TO_TICKS(left) + 1 : 0;
        }
        EventBits_t got = xEventGroupWaitBits(s_bits, HELLO_DUE_BIT | LINK_BIT, pdTRUE, pdFALSE, wait);
        if (got & HELLO_DUE_BIT) next_hello = next_report = 0; // new IP: HELLO immediately
    }
}

/* ------------------------------------------------------------------ Wi-Fi */

/* XIAO ESP32-C6 RF switch (Seeed wiki): GPIO3 LOW enables switch control,
 * GPIO14 selects the antenna (LOW on-board, HIGH U.FL). Must run before
 * esp_wifi_start(). Held so the level survives automatic light-sleep. */
#define XIAO_RF_SWITCH_EN_GPIO GPIO_NUM_3
#define XIAO_RF_ANT_SEL_GPIO GPIO_NUM_14

static esp_err_t board_rf_switch_init(void) {
#if CONFIG_HA_RX_ANTENNA_EXTERNAL
    const int ant_level = 1;
#else
    const int ant_level = 0;
#endif
    const gpio_config_t io = {
        .pin_bit_mask = (1ULL << XIAO_RF_SWITCH_EN_GPIO) | (1ULL << XIAO_RF_ANT_SEL_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    gpio_set_level(XIAO_RF_SWITCH_EN_GPIO, 0);
    gpio_set_level(XIAO_RF_ANT_SEL_GPIO, ant_level);
    gpio_hold_en(XIAO_RF_SWITCH_EN_GPIO);
    gpio_hold_en(XIAO_RF_ANT_SEL_GPIO);
    ESP_LOGI(TAG, "RF switch: GPIO3=0 GPIO14=%d (%s antenna)", ant_level,
             ant_level ? "external U.FL" : "on-board");
    return ESP_OK;
}

static void join(void) {
    esp_err_t err = esp_wifi_connect(); // non-blocking; result arrives as an event
    if (err != ESP_OK) ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
}

static void rejoin_timer_cb(void *arg) {
    (void)arg;
    join();
}

/* First three attempts at once, then 1 s, 2 s, 4 s ... up to the configured
 * maximum: the S3 may simply be off, and every attempt is a scan. */
static uint32_t rejoin_delay_ms(uint32_t fails) {
    if (fails <= 3) return 0;
    uint32_t shift = fails - 4 > 16 ? 16 : fails - 4;
    uint32_t d = 1000u << shift;
    return d > CONFIG_HA_RX_WIFI_RETRY_MAX_MS ? CONFIG_HA_RX_WIFI_RETRY_MAX_MS : d;
}

static void net_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) join();
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_bits, GOT_IP_BIT);
        xEventGroupSetBits(s_bits, LINK_BIT);
        const wifi_event_sta_disconnected_t *e = data;
        uint32_t delay = rejoin_delay_ms(++s_wifi_fails);
        if (s_wifi_fails <= 4 || s_wifi_fails % 10 == 0)
            ESP_LOGW(TAG, "STA disconnected reason=%u rssi=%d; rejoin in %" PRIu32 " ms (try %" PRIu32
                     ")", e->reason, e->rssi, delay, s_wifi_fails);
        if (delay == 0 || !s_rejoin_timer) {
            join();
        } else {
            esp_timer_stop(s_rejoin_timer); // harmless if not running
            esp_timer_start_once(s_rejoin_timer, (uint64_t)delay * 1000u);
        }
    }
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_wifi_fails = 0;
        xEventGroupSetBits(s_bits, GOT_IP_BIT | HELLO_DUE_BIT | LINK_BIT); // HELLO immediately
        ESP_LOGI(TAG, "STA got IP; sending HELLO, waiting for the S3 to answer");
    }
}

static esp_err_t start_sta(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) return err;
    err = board_rf_switch_init();
    if (err != ESP_OK) return err;
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, net_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, net_event, NULL));

    size_t ssid_len = strlen(HA_WIFI_SSID), pass_len = strlen(HA_WIFI_PASSWORD);
    if (ssid_len == 0 || ssid_len > 32 || pass_len < 8 || pass_len > 63) {
        ESP_LOGE(TAG, "invalid SSID/password length (password not printed)");
        return ESP_ERR_INVALID_ARG;
    }
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, HA_WIFI_SSID, ssid_len);
    memcpy(cfg.sta.password, HA_WIFI_PASSWORD, pass_len);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.sta.channel = HA_WIFI_CHANNEL; // scan hint only
    // Only used by WIFI_PS_MAX_MODEM; advertised to the AP. MIN_MODEM follows DTIM.
    cfg.sta.listen_interval = HA_AP_DTIM_PERIOD;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
#if CONFIG_HA_RX_MAX_TX_POWER_QDBM > 0
    // Optional cap (0.25 dBm units). The C3 SuperMini's 11 dBm workaround is not
    // assumed for the XIAO C6; set only after a bench comparison on this board.
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(CONFIG_HA_RX_MAX_TX_POWER_QDBM));
#endif
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
    int8_t txp = 0;
    esp_wifi_get_max_tx_power(&txp);
    ESP_LOGI(TAG, "C6 STA ready; SSID=%s UDP=%d MIN_MODEM (wake per AP DTIM; expected %" PRIu32
             "us with S3 defaults) max_tx_power=%d.%02d dBm", HA_WIFI_SSID, HA_UDP_PORT,
             (uint32_t)HA_NOMINAL_WAKE_US, txp / 4, (txp % 4) * 25);
    return ESP_OK;
}

#if CONFIG_HA_RX_DIAG_LOG_CONSUMER
/* DIAGNOSTIC ONLY (default off): drains alerts and logs them so radio tests
 * can run without UI hardware. This is NOT a display/vibration output. */
static void diag_consumer_task(void *arg) {
    (void)arg;
    ha_receiver_attach_consumer();
    for (;;) {
        ha_alert_t a;
        if (ha_receiver_wait_alert(&a, portMAX_DELAY)) {
            ESP_LOGW(TAG, "DIAG_CONSUMER id=0x%08" PRIx32 "(%s) seq=%" PRIu32
                     " (log only; no UI output)", a.event_id, ha_event_name(a.event_id), a.seq);
#if CONFIG_HA_RX_ACK_ON_DISPLAY
            ha_receiver_alert_displayed(&a); // diagnostic: no screen, confirm after the log
#endif
        }
    }
}
#endif

esp_err_t ha_receiver_start(void) {
    if (s_alert_q) return ESP_OK;
    configure_pm(false); // boot grace window for flashing/logs; enabled later
    s_bits = xEventGroupCreate();
    s_alert_q = xQueueCreate(HA_RX_ALERT_QUEUE_LEN, sizeof(ha_alert_t));
    s_state_lock = xSemaphoreCreateMutex();
    if (!s_bits || !s_alert_q || !s_state_lock) return ESP_ERR_NO_MEM;
    ha_rx_init(&s_rx, HA_ALLOW_TEST_EVENT);
#if CONFIG_HA_RX_ACK_ON_DISPLAY
    ha_rx_pending_init(&s_pending, 0); // keep entries up to the longest event TTL
#endif
    ha_clock_config_t ccfg;
    ha_clock_default_config(&ccfg);
    ha_clock_init(&s_clock, &ccfg);
    esp_reset_reason_t why = esp_reset_reason();
    uint8_t prior_reboots = 0;
    if (why == ESP_RST_SW && s_rtc_link_magic == LINK_RTC_MAGIC &&
        s_rtc_link_reboots <= CONFIG_HA_RX_LINK_MAX_REBOOTS)
        prior_reboots = (uint8_t)s_rtc_link_reboots;
    s_rtc_link_magic = LINK_RTC_MAGIC;
    s_rtc_link_reboots = prior_reboots;
    if (prior_reboots)
        ESP_LOGW(TAG, "started after link restart %u/%d", prior_reboots,
                 CONFIG_HA_RX_LINK_MAX_REBOOTS);
    ha_link_cfg_t lcfg;
    ha_link_default_config(&lcfg);
    ha_link_init(&s_link, &lcfg, now_ms(), prior_reboots);
    const esp_timer_create_args_t targs = {.callback = rejoin_timer_cb, .name = "ha_rejoin"};
    if (esp_timer_create(&targs, &s_rejoin_timer) != ESP_OK) s_rejoin_timer = NULL;
    s_rx_session = esp_random();
    s_ap = (struct sockaddr_in){.sin_family = AF_INET, .sin_port = htons(HA_UDP_PORT)};
    inet_pton(AF_INET, HA_AP_IP_STR, &s_ap.sin_addr);

    esp_err_t err = start_sta();
    if (err != ESP_OK) return err;
    s_fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (s_fd < 0) return ESP_FAIL;
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(HA_UDP_PORT),
                                .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(s_fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
        ESP_LOGE(TAG, "bind errno=%d", errno);
        close(s_fd);
        return ESP_FAIL;
    }
    s_cmd_q = xQueueCreate(4, sizeof(rx_cmd_t));
    if (!s_cmd_q) return ESP_ERR_NO_MEM;
    if (xTaskCreate(rx_task, "ha_rx", 4096, NULL, 6, NULL) != pdPASS ||
        xTaskCreate(housekeeping_task, "ha_hk", 3072, NULL, 4, NULL) != pdPASS ||
        xTaskCreate(cmd_task, "ha_cmd", 3072, NULL, 5, &s_cmd_task) != pdPASS)
        return ESP_ERR_NO_MEM;
    ESP_LOGI(TAG, "receiver started session=%" PRIu32 " alert_queue=%d ack=%s", s_rx_session,
             HA_RX_ALERT_QUEUE_LEN,
             HA_RX_ACK_MODE_STR);
#if CONFIG_HA_RX_DIAG_LOG_CONSUMER
    ESP_LOGW(TAG, "DIAGNOSTIC log consumer ENABLED (no real UI output)");
    xTaskCreate(diag_consumer_task, "ha_diag_ui", 3072, NULL, 3, NULL);
#endif
#if CONFIG_HA_DIAG_ALLOW_TEST_EVENT
    ESP_LOGW(TAG, "DIAGNOSTIC TEST(1) event id ENABLED (not a product build)");
#endif
    return ESP_OK;
}
