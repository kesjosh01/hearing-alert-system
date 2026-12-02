/*
 * AMOLED sub-receiver UI: turns received alerts into screens and sends the
 * ACK once the alert is on screen (ACK-on-display, same rule as the main
 * receiver).
 *
 * Boot order:
 *   ha_ui_early_init()   speaker amplifier off before anything else
 *   ha_receiver_start()  radio first (association takes time)
 *   ha_ui_start()        display, I2C (PMU, touch), button, then the UI task
 *                        attaches as the receiver's consumer
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ha_ui_early_init(void);
esp_err_t ha_ui_start(void);

#ifdef __cplusplus
}
#endif
