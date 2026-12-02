/*
 * CO5300 over esp_lcd panel IO (SPI, quad mode). Init sequence and timing
 * from Arduino_CO5300 (Arduino_GFX 1.6.0 bundled with the Waveshare
 * ESP32-C6-Touch-AMOLED-2.06 examples, BSD license), which drove this panel
 * correctly in watch_test.ino (2026-12-02).
 */
#include "ha_display.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ha_display";

#define LCD_HOST SPI2_HOST
/* 16 rows: even band start/end as the CO5300 address window needs
 * (start even, end odd); the last band (rows 496..501) also satisfies it. */
#define BAND_ROWS 16
#define BAND_PIXELS (HA_LCD_W * BAND_ROWS) /* 13 120 bytes per buffer */

#define OP_WRITE_REG 0x02
#define OP_WRITE_PIXELS 0x32

#define CMD_SLPIN 0x10
#define CMD_SLPOUT 0x11
#define CMD_INVOFF 0x20
#define CMD_DISPOFF 0x28
#define CMD_DISPON 0x29
#define CMD_CASET 0x2A
#define CMD_RASET 0x2B
#define CMD_RAMWR 0x2C
#define CMD_MADCTL 0x36
#define CMD_COLMOD 0x3A
#define CMD_BRIGHTNESS 0x51
#define CMD_CTRL_DISPLAY1 0x53
#define CMD_CE 0x58
#define CMD_HBM_BRIGHTNESS 0x63
#define CMD_SPI_MODE_CTL 0xC4
#define CMD_PAGE 0xFE

#define RST_DELAY_MS 200
#define SLEEP_DELAY_MS 120

static esp_lcd_panel_io_handle_t s_io;
static uint16_t *s_buf[2];
static SemaphoreHandle_t s_free; /* counts buffers not owned by DMA */
static ha_display_cfg_t s_cfg;
static bool s_io_ready; /* SPI bus + panel IO exist (re-init possible) */
static bool s_ok;       /* panel initialised */
static bool s_awake;    /* SLPOUT sent (panel RAM writable) */
static bool s_on;       /* DISPON sent (visible) */

static bool IRAM_ATTR on_trans_done(esp_lcd_panel_io_handle_t io,
                                    esp_lcd_panel_io_event_data_t *edata, void *ctx) {
    (void)io;
    (void)edata;
    (void)ctx;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_free, &woken);
    return woken == pdTRUE;
}

static esp_err_t tx(uint8_t cmd, const void *data, size_t len) {
    return esp_lcd_panel_io_tx_param(s_io, ((uint32_t)OP_WRITE_REG << 24) | ((uint32_t)cmd << 8),
                                     data, len);
}

static esp_err_t tx8(uint8_t cmd, uint8_t v) { return tx(cmd, &v, 1); }

bool ha_display_ok(void) { return s_ok; }
bool ha_display_is_on(void) { return s_on; }

/* Hardware (or software) reset + the Arduino_CO5300 init sequence, except
 * DISPON: the panel stays dark until a frame has been drawn. */
static esp_err_t panel_init(void) {
    esp_err_t err;
    s_awake = s_on = false;
    if (s_cfg.rst >= 0) {
        gpio_set_level(s_cfg.rst, 1);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(s_cfg.rst, 0);
        vTaskDelay(pdMS_TO_TICKS(RST_DELAY_MS));
        gpio_set_level(s_cfg.rst, 1);
        vTaskDelay(pdMS_TO_TICKS(RST_DELAY_MS));
    } else if ((err = tx(0x01, NULL, 0)) != ESP_OK) { // SWRESET
        return err;
    } else {
        vTaskDelay(pdMS_TO_TICKS(RST_DELAY_MS));
    }
    if ((err = tx(CMD_SLPOUT, NULL, 0)) != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(SLEEP_DELAY_MS));
    s_awake = true;
    if ((err = tx8(CMD_PAGE, 0x00)) != ESP_OK) return err;
    if ((err = tx8(CMD_SPI_MODE_CTL, 0x80)) != ESP_OK) return err;
    if ((err = tx8(CMD_COLMOD, 0x55)) != ESP_OK) return err; // RGB565
    if ((err = tx8(CMD_CTRL_DISPLAY1, 0x20)) != ESP_OK) return err; // brightness control on
    if ((err = tx8(CMD_HBM_BRIGHTNESS, 0xFF)) != ESP_OK) return err;
    if ((err = tx8(CMD_BRIGHTNESS, s_cfg.brightness)) != ESP_OK) return err;
    if ((err = tx8(CMD_CE, 0x00)) != ESP_OK) return err;           // contrast enhance off
    if ((err = tx(CMD_INVOFF, NULL, 0)) != ESP_OK) return err;     // Arduino invertDisplay(false)
    if ((err = tx8(CMD_MADCTL, 0x00)) != ESP_OK) return err;       // rotation 0, RGB
    vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

esp_err_t ha_display_start(const ha_display_cfg_t *cfg) {
    if (s_ok) return ESP_OK;
    if (cfg->clk < 0 || cfg->d0 < 0 || cfg->d1 < 0 || cfg->d2 < 0 || cfg->d3 < 0 || cfg->cs < 0)
        return ESP_ERR_INVALID_ARG;
    esp_err_t err;
    s_cfg = *cfg;
    if (cfg->rst >= 0) {
        gpio_set_level(cfg->rst, 1);
        const gpio_config_t rst = {.pin_bit_mask = 1ULL << cfg->rst, .mode = GPIO_MODE_OUTPUT};
        if ((err = gpio_config(&rst)) != ESP_OK) return err;
    }
    const spi_bus_config_t bus = {
        .sclk_io_num = cfg->clk,
        .data0_io_num = cfg->d0,
        .data1_io_num = cfg->d1,
        .data2_io_num = cfg->d2,
        .data3_io_num = cfg->d3,
        .max_transfer_sz = BAND_PIXELS * 2,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD,
    };
    if ((err = spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO)) != ESP_OK) return err;
    s_free = xSemaphoreCreateCounting(2, 2);
    s_buf[0] = heap_caps_malloc(BAND_PIXELS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_buf[1] = heap_caps_malloc(BAND_PIXELS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_free || !s_buf[0] || !s_buf[1]) return ESP_ERR_NO_MEM;
    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = cfg->cs,
        .dc_gpio_num = -1, // QSPI: opcode + address instead of a D/C line
        .spi_mode = 0,
        .pclk_hz = (unsigned)cfg->spi_hz,
        .trans_queue_depth = 4,
        .on_color_trans_done = on_trans_done,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags.quad_mode = 1,
    };
    if ((err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &s_io)) !=
        ESP_OK)
        return err;
    s_io_ready = true;
    for (int attempt = 1; attempt <= 3; ++attempt) {
        if ((err = panel_init()) == ESP_OK) break;
        ESP_LOGW(TAG, "panel init attempt %d failed: %s", attempt, esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (err != ESP_OK) return err;
    s_ok = true;
    ESP_LOGI(TAG, "CO5300 %dx%d ready: CLK=%d D0-3=%d,%d,%d,%d CS=%d RST=%d %d Hz offset=(%d,%d) "
             "brightness=%u",
             HA_LCD_W, HA_LCD_H, cfg->clk, cfg->d0, cfg->d1, cfg->d2, cfg->d3, cfg->cs, cfg->rst,
             cfg->spi_hz, cfg->x_offset, cfg->y_offset, cfg->brightness);
    return ESP_OK;
}

esp_err_t ha_display_reinit(void) {
    if (!s_io_ready) return ESP_ERR_INVALID_STATE;
    esp_err_t err = panel_init();
    s_ok = (err == ESP_OK);
    ESP_LOGW(TAG, "panel re-init (%s reset): %s", s_cfg.rst >= 0 ? "hardware" : "software",
             esp_err_to_name(err));
    return err;
}

esp_err_t ha_display_refresh(void) {
    if (!s_ok) return ESP_ERR_INVALID_STATE;
    if (!s_awake) return ESP_OK; // ha_display_show() wakes it properly
    // Idempotent on a healthy panel; brings back one that reset itself.
    esp_err_t err = tx(CMD_SLPOUT, NULL, 0);
    if (err == ESP_OK) vTaskDelay(pdMS_TO_TICKS(5));
    if (err == ESP_OK) err = tx8(CMD_COLMOD, 0x55);
    if (err == ESP_OK) err = tx8(CMD_MADCTL, 0x00);
    if (err == ESP_OK) err = tx8(CMD_CTRL_DISPLAY1, 0x20);
    if (err == ESP_OK) err = tx8(CMD_BRIGHTNESS, s_cfg.brightness);
    if (err == ESP_OK && s_on) err = tx(CMD_DISPON, NULL, 0);
    return err;
}

esp_err_t ha_display_check(void) { return ESP_ERR_NOT_SUPPORTED; }

esp_err_t ha_display_set_brightness(uint8_t level) {
    s_cfg.brightness = level;
    return s_ok && s_awake ? tx8(CMD_BRIGHTNESS, level) : ESP_OK;
}

static esp_err_t draw_frame(const ha_scene_t *scene) {
    const int x0 = s_cfg.x_offset, x1 = s_cfg.x_offset + HA_LCD_W - 1;
    const uint8_t caset[4] = {x0 >> 8, x0 & 0xff, x1 >> 8, x1 & 0xff};
    esp_err_t err = ESP_OK;
    int which = 0;
    for (int y = 0; y < HA_LCD_H && err == ESP_OK; y += BAND_ROWS) {
        int h = (y + BAND_ROWS > HA_LCD_H) ? HA_LCD_H - y : BAND_ROWS;
        if (xSemaphoreTake(s_free, pdMS_TO_TICKS(1000)) != pdTRUE) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        // Render this band while the previous one is still being sent.
        ha_canvas_t c = {s_buf[which], 0, y, HA_LCD_W, h, true};
        ha_scene_draw(scene, &c);
        const int ya = y + s_cfg.y_offset, yb = ya + h - 1;
        const uint8_t raset[4] = {ya >> 8, ya & 0xff, yb >> 8, yb & 0xff};
        err = tx(CMD_CASET, caset, 4); // waits for queued pixel data first
        if (err == ESP_OK) err = tx(CMD_RASET, raset, 4);
        if (err == ESP_OK)
            err = esp_lcd_panel_io_tx_color(
                s_io, ((uint32_t)OP_WRITE_PIXELS << 24) | ((uint32_t)CMD_RAMWR << 8), s_buf[which],
                (size_t)HA_LCD_W * h * 2);
        if (err != ESP_OK) xSemaphoreGive(s_free); // not queued: buffer is ours again
        which ^= 1;
    }
    // Wait until both buffers are back: every pixel has reached the panel.
    for (int i = 0; i < 2; ++i)
        if (xSemaphoreTake(s_free, pdMS_TO_TICKS(1000)) != pdTRUE) err = ESP_ERR_TIMEOUT;
    for (int i = 0; i < 2; ++i) xSemaphoreGive(s_free);
    return err;
}

esp_err_t ha_display_show(const ha_scene_t *scene) {
    if (!s_ok) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!s_awake) {
        err = tx(CMD_SLPOUT, NULL, 0);
        if (err == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(SLEEP_DELAY_MS));
            s_awake = true;
            err = tx8(CMD_BRIGHTNESS, s_cfg.brightness);
        }
    }
    if (err == ESP_OK) err = draw_frame(scene);
    if (err == ESP_OK && !s_on) {
        err = tx(CMD_DISPON, NULL, 0);
        if (err == ESP_OK) s_on = true;
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "show failed: %s", esp_err_to_name(err));
    return err;
}

esp_err_t ha_display_off(void) {
    if (!s_ok) return ESP_ERR_INVALID_STATE;
    if (!s_awake && !s_on) return ESP_OK;
    esp_err_t err = tx(CMD_DISPOFF, NULL, 0);
    if (err == ESP_OK) {
        s_on = false;
        err = tx(CMD_SLPIN, NULL, 0);
    }
    if (err == ESP_OK) {
        s_awake = false;
        vTaskDelay(pdMS_TO_TICKS(SLEEP_DELAY_MS)); // no SLPOUT within 120 ms of SLPIN
    }
    return err;
}
