/*
 * Short / long press of the receiver button (2026-12-08), pure C.
 *
 *   pressed, released before long_ms  -> HA_BTN_SHORT on release
 *                                        (dismiss alert, battery screen, ...)
 *   held for long_ms                   -> HA_BTN_LONG once, while still held
 *                                        (restart the S3); the release after
 *                                        it gives nothing
 *
 * Feed the debounced level (true = pressed) with a monotonic time, on every
 * change and periodically while pressed.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { HA_BTN_NONE = 0, HA_BTN_SHORT, HA_BTN_LONG } ha_btn_event_t;

typedef struct {
    uint32_t long_ms;
    bool down;
    bool long_sent;
    int64_t down_ms;
} ha_button_t;

void ha_button_init(ha_button_t *b, uint32_t long_ms);
ha_btn_event_t ha_button_update(ha_button_t *b, bool pressed, int64_t now_ms);

#ifdef __cplusplus
}
#endif
