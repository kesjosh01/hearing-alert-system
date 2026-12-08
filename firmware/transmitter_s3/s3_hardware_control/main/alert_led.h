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
/* The wearable's button dismissed this alert (DOORBELL or FIRE): light off
 * now and kept off while the same sound goes on (2026-12-08, led_pattern.h). */
void ha_led_dismiss(ha_led_state_t state);
/* A new alert of this kind was published to the wearable: show it again. */
void ha_led_rearm(ha_led_state_t state);

#ifdef __cplusplus
}
#endif
