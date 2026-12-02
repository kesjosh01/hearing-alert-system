/*
 * CO5300 AMOLED driver (Waveshare ESP32-C6-Touch-AMOLED-2.06, 410 x 502,
 * QSPI: CLK GPIO0, D0..D3 GPIO1..4, CS GPIO5, RESET GPIO11).
 *
 * No frame buffer (the C6 has no PSRAM; a frame is 412 KB): ha_display_show()
 * renders the scene band by band (ha_ui_core rasteriser) into two small DMA
 * buffers and streams them, one band drawn while the previous one is sent.
 * It returns only when every pixel has been transferred to the panel, which
 * the UI uses as "the alert is on screen" before sending the ACK.
 *
 * Panel power: an AMOLED pixel that is black uses no power, and the panel
 * has no backlight. Idle = ha_display_off() (DISPOFF + SLPIN). The next
 * ha_display_show() wakes it (SLPOUT, 120 ms), draws the new frame first and
 * only then turns the display on, so the old frame never flashes.
 *
 * Command protocol (Arduino_ESP32QSPI / Arduino_CO5300 of the Waveshare
 * examples): register writes are opcode 0x02 + 24-bit address (reg << 8) +
 * data, all on one line; pixel data is opcode 0x32 + address 0x002C00 on one
 * line and the pixels on four lines. CASET/RASET use the panel's column
 * offset 22 (Arduino col_offset1 = 22, watch_test 2026-12-02).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "ha_screens.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int clk, d0, d1, d2, d3, cs, rst; /* GPIOs; rst < 0 = software reset */
    int spi_hz;
    int x_offset, y_offset;           /* panel RAM offset of pixel (0, 0) */
    uint8_t brightness;               /* 0x51 value, 0..255 */
} ha_display_cfg_t;

/* Reset + init the panel. It stays dark until the first ha_display_show(). */
esp_err_t ha_display_start(const ha_display_cfg_t *cfg);
bool ha_display_ok(void); /* panel initialised (last init/re-init succeeded) */

/* Draw the whole scene and make it visible. Blocks until transferred. */
esp_err_t ha_display_show(const ha_scene_t *scene);
/* Panel dark and asleep (idle). Content is kept in panel RAM. */
esp_err_t ha_display_off(void);
bool ha_display_is_on(void);
esp_err_t ha_display_set_brightness(uint8_t level);

/* Recovery ------------------------------------------------------------- */
/* Hardware reset + full init sequence (dark afterwards). Redraw needed. */
esp_err_t ha_display_reinit(void);
/* Light re-send of the panel state (SLPOUT/COLMOD/brightness/DISPON when it
 * should be on). Done before each alert so a panel that reset itself (ESD,
 * supply dip) shows the alert. */
esp_err_t ha_display_refresh(void);
/* Read-back health check: not implemented for this panel (no verified QSPI
 * read path yet) -> always ESP_ERR_NOT_SUPPORTED. */
esp_err_t ha_display_check(void);

#ifdef __cplusplus
}
#endif
