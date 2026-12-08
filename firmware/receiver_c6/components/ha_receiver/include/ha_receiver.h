/*
 * C6 receiver (XIAO ESP32-C6): joins the S3 SoftAP, validates EVENTs, suppresses duplicates
 * and hands accepted alerts to the UI (display / vibration) consumer.
 *
 * Acceptance contract (2026-11-15, ACK timing changed 2026-11-17):
 *  - An EVENT is accepted only if a UI consumer is attached
 *    (ha_receiver_attach_consumer()) and the alert queue has room. Without a
 *    consumer, or with a full queue, nothing is ACKed or recorded; the S3
 *    keeps retransmitting the same event.
 *  - CONFIG_HA_RX_ACK_ON_DISPLAY (default y): the ACK is sent only when the UI
 *    calls ha_receiver_alert_displayed() after the alert's screen was drawn.
 *    ACK then means "the alert's frame was transferred to the LCD without
 *    error" (with HA_DISP_READBACK also "the LCD answered, display on").
 *    Without a read line an unplugged LCD or a dead backlight is NOT
 *    detected. It never means the user noticed it. Retransmissions before that stay unanswered (no re-alert).
 *  - With the option off, ACK means "accepted into the UI queue" (old rule).
 *
 * Typical UI task:
 *     ha_receiver_attach_consumer();
 *     for (;;) {
 *         ha_alert_t a;
 *         if (ha_receiver_wait_alert(&a, portMAX_DELAY) && draw_screen(a.event_id))
 *             ha_receiver_alert_displayed(&a);   // ACK goes out here
 *     }
 * Blocking in ha_receiver_wait_alert() lets the C6 auto light-sleep. Long
 * vibration patterns run in the UI task and never delay reception or ACKs.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "ha_events.h"
#include "ha_rx.h"
#include "ha_time.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t event_id;        /* canonical ID (ha_events.h) */
    uint32_t s3_session;      /* identity of this alert, for UI de-dup/logs */
    uint32_t seq;
    int64_t received_mono_ms; /* esp_timer based, not wall-clock */
} ha_alert_t;

/* Start STA, power management, UDP receive and HELLO/report tasks. */
esp_err_t ha_receiver_start(void);

/* UI declares it will drain alerts. Until called, EVENTs are not ACKed. */
esp_err_t ha_receiver_attach_consumer(void);
void ha_receiver_detach_consumer(void);
bool ha_receiver_consumer_attached(void);

/* Pop the next accepted alert (FIFO). Returns false on timeout. */
bool ha_receiver_wait_alert(ha_alert_t *out, TickType_t wait);

/* UI: the screen for this alert has been drawn -> send its ACK now.
 * ESP_ERR_NOT_FOUND if it is not waiting (already ACKed / aged out);
 * ESP_ERR_NOT_SUPPORTED when CONFIG_HA_RX_ACK_ON_DISPLAY is off (ACK was
 * already sent on acceptance). Safe to call from any task. */
esp_err_t ha_receiver_alert_displayed(const ha_alert_t *alert);

/* Display watchdog input: reception time (esp_timer ms) of the oldest alert
 * that was accepted but is still not on screen. False if none (or when
 * CONFIG_HA_RX_ACK_ON_DISPLAY is off). */
bool ha_receiver_oldest_undisplayed(int64_t *received_mono_ms);

/* Optional wall clock (TIME_SYNC extension). HA_CLOCK_UNSYNCED until the S3
 * sends a valid time; outputs untouched in that case. */
ha_clock_state_t ha_receiver_get_time(int64_t *utc_ms, uint32_t *uncertainty_ms);

void ha_receiver_get_stats(ha_rx_stats_t *out);

/* Link to the S3 base unit (2026-12-02, see ha_link.h): UP = Wi-Fi joined AND
 * the S3 answered (HELLO_ACK / EVENT / TIME_SYNC) recently. The callback runs
 * in the receiver housekeeping task on every UP/DOWN edge; it must not block
 * (post to the UI queue). */
typedef void (*ha_receiver_link_cb_t)(bool up, void *ctx);
void ha_receiver_set_link_callback(ha_receiver_link_cb_t cb, void *ctx);
bool ha_receiver_link_up(void);

/* Last-resort restart when the link stays down (CONFIG_HA_RX_LINK_REBOOT_S) is
 * only done while this returns true (e.g. no alert on screen). Must not block.
 * Without a guard the restart is always allowed. */
typedef bool (*ha_receiver_reboot_guard_t)(void *ctx);
void ha_receiver_set_reboot_guard(ha_receiver_reboot_guard_t guard, void *ctx);

/* ---- Button commands to the S3 (2026-12-08) ----
 * Both only queue the command and return at once. A command task sends it
 * with the receiver session and a new seq, waits HA_TX_ACK_WAIT_MS for the
 * S3's CMD_ACK and retries (HA_RX_CMD_ATTEMPTS in total, same seq). */

/* The user stopped this alert (FIRE_ALARM or DOORBELL) with the button: the S3
 * stops its own light pattern for it. ESP_ERR_INVALID_STATE when the S3 is not
 * linked (nothing is sent), ESP_ERR_NO_MEM when the command queue is full. */
esp_err_t ha_receiver_send_dismiss(uint32_t event_id);

/* Ask the S3 to restart (long button press). Same errors as above. */
esp_err_t ha_receiver_request_s3_reboot(void);

/* Outcome of every queued command: acked = the S3 answered CMD_ACK.
 * type is HA_MSG_DISMISS or HA_MSG_REBOOT_REQ. Called from the command task;
 * must not block (post to the UI queue). */
typedef void (*ha_receiver_cmd_cb_t)(uint8_t type, uint32_t value, bool acked, void *ctx);
void ha_receiver_set_command_callback(ha_receiver_cmd_cb_t cb, void *ctx);

#ifdef __cplusplus
}
#endif
