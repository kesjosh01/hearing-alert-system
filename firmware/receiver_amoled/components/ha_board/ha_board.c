#include "ha_board.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ha_board";

#define I2C_TIMEOUT_MS 50

static i2c_master_bus_handle_t s_bus;

void ha_board_early_init(int pa_ctrl_gpio) {
    if (pa_ctrl_gpio < 0) return;
    gpio_set_level(pa_ctrl_gpio, 0);
    const gpio_config_t io = {.pin_bit_mask = 1ULL << pa_ctrl_gpio, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&io);
    gpio_set_level(pa_ctrl_gpio, 0);
}

esp_err_t ha_board_i2c_init(int sda, int scl, uint32_t hz) {
    (void)hz; // per-device speed (i2c_device_config_t)
    if (s_bus) return ESP_OK;
    const i2c_master_bus_config_t cfg = {
        .i2c_port = -1, // any free controller
        .sda_io_num = sda,
        .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true, // board has external pull-ups too
    };
    esp_err_t err = i2c_new_master_bus(&cfg, &s_bus);
    if (err != ESP_OK) ESP_LOGE(TAG, "I2C bus (SDA=%d SCL=%d): %s", sda, scl, esp_err_to_name(err));
    return err;
}

i2c_master_bus_handle_t ha_board_i2c(void) { return s_bus; }

static esp_err_t add_dev(uint16_t addr, i2c_master_dev_handle_t *dev) {
    if (!s_bus) return ESP_ERR_INVALID_STATE;
    if (*dev) return ESP_OK;
    esp_err_t err = i2c_master_probe(s_bus, addr, I2C_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    const i2c_device_config_t dc = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = 400000};
    return i2c_master_bus_add_device(s_bus, &dc, dev);
}

static esp_err_t rd(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *buf, size_t n) {
    return i2c_master_transmit_receive(dev, &reg, 1, buf, n, I2C_TIMEOUT_MS);
}

static esp_err_t wr(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t v) {
    const uint8_t b[2] = {reg, v};
    return i2c_master_transmit(dev, b, 2, I2C_TIMEOUT_MS);
}

/* ------------------------------------------------------------- AXP2101 */
/* Registers as used by XPowersLib (AXP2101Constants.h), the library of the
 * Waveshare examples and of watch_test.ino. */
#define AXP_ADDR 0x34
#define AXP_STATUS1 0x00     /* b5 VBUS good, b3 battery present */
#define AXP_STATUS2 0x01     /* b6:5 01 = charging, b3 0 = VBUS in (with VBUS good) */
#define AXP_ADC_CTRL 0x30    /* b0 battery voltage measure */
#define AXP_VBAT_H 0x34      /* 14-bit, 1 mV/LSB: (H & 0x3F) << 8 | L */
#define AXP_BAT_DET 0x68     /* b0 battery detection */
#define AXP_DC_EN 0x80       /* DC-DC enable bits (logged only) */
#define AXP_LDO_EN0 0x90     /* LDO enable bits (logged only) */
#define AXP_BAT_PERCENT 0xA4 /* fuel gauge, % */

static i2c_master_dev_handle_t s_pmu;

static esp_err_t set_bit(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t bit) {
    uint8_t v;
    esp_err_t err = rd(dev, reg, &v, 1);
    if (err == ESP_OK && !(v & (1u << bit))) err = wr(dev, reg, (uint8_t)(v | (1u << bit)));
    return err;
}

esp_err_t ha_pmu_init(void) {
    esp_err_t err = add_dev(AXP_ADDR, &s_pmu);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AXP2101 not found at 0x%02x: %s", AXP_ADDR, esp_err_to_name(err));
        s_pmu = NULL;
        return err;
    }
    if ((err = set_bit(s_pmu, AXP_BAT_DET, 0)) != ESP_OK) return err;
    if ((err = set_bit(s_pmu, AXP_ADC_CTRL, 0)) != ESP_OK) return err;
    uint8_t dc = 0, ldo = 0;
    rd(s_pmu, AXP_DC_EN, &dc, 1);
    rd(s_pmu, AXP_LDO_EN0, &ldo, 1);
    ESP_LOGI(TAG, "AXP2101 ok: rails unchanged (DC enable 0x%02x, LDO enable 0x%02x)", dc, ldo);
    return ESP_OK;
}

bool ha_pmu_ok(void) { return s_pmu != NULL; }

esp_err_t ha_pmu_read(ha_pmu_status_t *o) {
    *o = (ha_pmu_status_t){false, -1, -1, false, false};
    if (!s_pmu) return ESP_ERR_INVALID_STATE;
    uint8_t st[2], v[2], pct;
    esp_err_t err = rd(s_pmu, AXP_STATUS1, st, 2);
    if (err != ESP_OK) return err;
    o->battery = st[0] & (1u << 3);
    o->vbus = (st[0] & (1u << 5)) && !(st[1] & (1u << 3));
    o->charging = ((st[1] >> 5) & 0x03) == 0x01;
    if (!o->battery) return ESP_OK;
    if ((err = rd(s_pmu, AXP_VBAT_H, v, 2)) != ESP_OK) return err;
    o->mv = ((v[0] & 0x3F) << 8) | v[1];
    if (rd(s_pmu, AXP_BAT_PERCENT, &pct, 1) == ESP_OK && pct <= 100) o->pct = pct;
    return ESP_OK;
}

/* -------------------------------------------------------------- FT3168 */
#define FT_ADDR 0x38
#define FT_FINGERS 0x02 /* number of touch points */
#define FT_POWER 0xA5   /* 0 active, 1 monitor, 2 standby, 3 hibernate */
#define FT_ID 0xA0      /* 0x03 = FT3168 */

static i2c_master_dev_handle_t s_tp;

esp_err_t ha_touch_init(int rst_gpio) {
    if (rst_gpio >= 0) { // same timing as Arduino_FT3x68
        const gpio_config_t io = {.pin_bit_mask = 1ULL << rst_gpio, .mode = GPIO_MODE_OUTPUT};
        gpio_config(&io);
        gpio_set_level(rst_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(1));
        gpio_set_level(rst_gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(rst_gpio, 1);
        vTaskDelay(pdMS_TO_TICKS(60));
    }
    esp_err_t err = add_dev(FT_ADDR, &s_tp);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FT3168 not found at 0x%02x: %s", FT_ADDR, esp_err_to_name(err));
        s_tp = NULL;
        return err;
    }
    uint8_t id = 0xFF;
    rd(s_tp, FT_ID, &id, 1);
    // Monitor mode: low power, the controller wakes itself on a touch (Waveshare example).
    err = wr(s_tp, FT_POWER, 0x01);
    ESP_LOGI(TAG, "touch ok: id 0x%02x (0x03 = FT3168), monitor mode %s", id, esp_err_to_name(err));
    return err;
}

bool ha_touch_ok(void) { return s_tp != NULL; }

int ha_touch_fingers(void) {
    if (!s_tp) return -1;
    uint8_t n;
    if (rd(s_tp, FT_FINGERS, &n, 1) != ESP_OK) return -1;
    n &= 0x0F;
    return n > 2 ? 0 : n; // 0x0F etc. = no valid point
}
