#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HA_LED_IDLE = 0,
    HA_LED_FIRE,
    HA_LED_DOORBELL,
} ha_led_state_t;

/*
 * One WS2812B shows, in priority order (2026-12-02):
 *   fire               red
 *   doorbell           blue
 *   receiver connected white, 3 short flashes (then the idle colour)
 *   idle, linked       green
 *   idle, not linked   amber  (wearable off, out of range or not answering)
 * Both setters are thread-safe and never block on the radio.
 */
esp_err_t ha_led_init(void);
esp_err_t ha_led_set_state(ha_led_state_t state);
/* Receiver link state from ha_sender_set_link_callback(). */
void ha_led_set_link(bool linked);

#ifdef __cplusplus
}
#endif
