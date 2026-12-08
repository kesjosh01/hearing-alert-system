#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "led_pattern.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Three WS2811 pixels show the same color and pattern, in priority order
 * (2026-12-03, colour-blind safe; the
 * pattern alone tells the states apart, see led_pattern.h):
 *   fire               red, full brightness, temporal-3 blink
 *   doorbell           cyan, full brightness, 1 s breathing
 *   receiver connected white, 3 quick flashes once (then idle)
 *   idle, linked       beige, low brightness, steady
 *   idle, not linked   beige, low brightness, short dark dip every 3 s
 * A render task updates the LED every 20 ms. All calls are thread-safe and
 * never block on the radio.
 */
esp_err_t ha_led_init(void);
/* Call for every decision window in which FIRE or DOORBELL is present; the
 * alert stays shown until its hold time (Kconfig) passes without a report. */
void ha_led_report(ha_led_state_t state);
/* Receiver link state from ha_sender_set_link_callback(). */
void ha_led_set_link(bool linked);

#ifdef __cplusplus
}
#endif
