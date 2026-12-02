/*
 * Board support for the Waveshare ESP32-C6-Touch-AMOLED-2.06 sub receiver:
 * the shared I2C bus (GPIO8 SDA, GPIO7 SCL: touch, AXP2101 PMU, IMU, RTC),
 * the AXP2101 battery readings, the FT3168 touch controller and the speaker
 * amplifier enable pin (kept off: the receiver never plays sound).
 *
 * Pins come from the board schematic V1.0 / Waveshare docs/hardware.md.
 */
#pragma once

#include <stdbool.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Speaker amplifier off. Call first at boot (before anything can pop). */
void ha_board_early_init(int pa_ctrl_gpio);

/* Create the shared I2C master bus (idempotent). */
esp_err_t ha_board_i2c_init(int sda, int scl, uint32_t hz);
i2c_master_bus_handle_t ha_board_i2c(void);

/* ---- AXP2101 PMU (address 0x34) ---- */
typedef struct {
    bool battery;   /* battery connected */
    int mv;         /* battery voltage [mV], -1 if no battery */
    int pct;        /* fuel gauge 0..100, -1 if no battery / invalid. Logged only:
                     * it stayed at 19 % on this board (watch_test 2026-12-02) */
    bool charging;
    bool vbus;      /* USB power present */
} ha_pmu_status_t;

/* Probe, enable battery detection + battery voltage ADC, log the rails.
 * The power rails are NOT changed (the display already works with the
 * factory defaults, watch_test 2026-12-02). */
esp_err_t ha_pmu_init(void);
bool ha_pmu_ok(void);
esp_err_t ha_pmu_read(ha_pmu_status_t *out);

/* ---- FT3168 touch (address 0x38) ---- */
/* Optional hardware reset (rst_gpio >= 0), probe, monitor power mode (the chip
 * sleeps and wakes itself on a touch, then pulls INT low). */
esp_err_t ha_touch_init(int rst_gpio);
bool ha_touch_ok(void);
/* Number of fingers now on the panel (0..2), or -1 on a bus error. */
int ha_touch_fingers(void);

#ifdef __cplusplus
}
#endif
