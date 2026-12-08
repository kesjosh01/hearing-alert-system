#include "alert_led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "sdkconfig.h"

#ifndef CONFIG_HA_LED_RGB_ORDER
// The installed WS2811 modules show red as green with GRB ordering.
#define CONFIG_HA_LED_RGB_ORDER 1
#endif
#ifndef CONFIG_HA_LED_WS2811_800KHZ
// Keep pre-existing sdkconfig files on the NeoPixel-compatible fast mode.
#define CONFIG_HA_LED_WS2811_800KHZ 1
#endif

#define HA_LED_TICK_MS 20 /* 50 Hz render: smooth breathing, exact blink edges */

static const char *TAG = "ha_led";

/*
 * State table: state -> (colour, brightness, time function), all from Kconfig
 * (menu "S3 hardware control" -> "Alert LED pattern"). To add a state, add an
 * enum value in led_pattern.h and a row here.
 *
 * The beige and cyan RGB values are starting points only: calibrate them on
 * the real LED behind the real diffuser. Mixed-RGB beige easily looks pink or
 * greenish; on an RGBW LED prefer the W channel for beige.
 */
#define IDLE_STYLE(dip_ms)                                       \
    {                                                            \
        .rgb = CONFIG_HA_LED_COLOR_IDLE_RGB,                     \
        .brightness_pct = CONFIG_HA_LED_IDLE_BRIGHTNESS_PCT,     \
        .wave = HA_LED_WAVE_DIP,                                 \
        .period_ms = CONFIG_HA_LED_UNLINKED_DIP_PERIOD_MS,       \
        .off_ms = (dip_ms),                                      \
    }

static const ha_led_cfg_t k_cfg = {
    .max_level = CONFIG_HA_LED_BRIGHTNESS,
    .style = {
        [HA_LED_IDLE] = IDLE_STYLE(0), // no dip: steady
        [HA_LED_IDLE_UNLINKED] = IDLE_STYLE(CONFIG_HA_LED_UNLINKED_DIP_MS),
        [HA_LED_LINK] = {
            .rgb = 0xFFFFFF,
            .brightness_pct = 100,
            .wave = HA_LED_WAVE_TEMPORAL3,
            .on_ms = 200, .off_ms = 200, .gap_ms = 1000,
            .hold_ms = 3 * 200 + 2 * 200, // one burst of 3 flashes
        },
        [HA_LED_DOORBELL] = {
            .rgb = CONFIG_HA_LED_COLOR_DOORBELL_RGB,
            .brightness_pct = CONFIG_HA_LED_DOORBELL_BRIGHTNESS_PCT,
            .wave = HA_LED_WAVE_BREATHE,
            .period_ms = CONFIG_HA_LED_DOORBELL_PERIOD_MS,
            .min_pct = CONFIG_HA_LED_DOORBELL_MIN_PCT,
            .hold_ms = CONFIG_HA_LED_DOORBELL_HOLD_MS,
        },
        [HA_LED_FIRE] = {
            .rgb = CONFIG_HA_LED_COLOR_FIRE_RGB,
            .brightness_pct = CONFIG_HA_LED_FIRE_BRIGHTNESS_PCT,
            .wave = HA_LED_WAVE_TEMPORAL3,
            .on_ms = CONFIG_HA_LED_FIRE_ON_MS,
            .off_ms = CONFIG_HA_LED_FIRE_OFF_MS,
            .gap_ms = CONFIG_HA_LED_FIRE_GAP_MS,
            .hold_ms = CONFIG_HA_LED_FIRE_HOLD_MS,
        },
    },
};

static led_strip_handle_t strip;
static SemaphoreHandle_t s_mx;
static ha_led_engine_t s_engine;

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static const char *state_name(ha_led_state_t s) {
    switch (s) {
    case HA_LED_FIRE: return "fire (red, temporal-3)";
    case HA_LED_DOORBELL: return "doorbell (cyan, breathing)";
    case HA_LED_LINK: return "receiver connected (white x3)";
    case HA_LED_IDLE_UNLINKED: return "idle, not linked (beige, dip)";
    default: return "idle, linked (beige)";
    }
}

static esp_err_t write_led(const uint8_t rgb[3]) {
    esp_err_t err = ESP_OK;
    for (uint32_t i = 0; i < 3 && err == ESP_OK; ++i)
        err = led_strip_set_pixel(strip, i, rgb[0], rgb[1], rgb[2]);
    if (err == ESP_OK) err = led_strip_refresh(strip);
    return err;
}

static void led_task(void *arg) {
    (void)arg;
    uint8_t last[3] = {0, 0, 0};
    bool first = true, warned = false;
    ha_led_state_t last_state = HA_LED_STATE_COUNT;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        uint8_t rgb[3];
        xSemaphoreTake(s_mx, portMAX_DELAY);
        ha_led_state_t st = ha_led_engine_render(&s_engine, now_ms(), rgb);
        xSemaphoreGive(s_mx);
        if (first || rgb[0] != last[0] || rgb[1] != last[1] || rgb[2] != last[2]) {
            esp_err_t err = write_led(rgb);
            if (err == ESP_OK) {
                last[0] = rgb[0]; last[1] = rgb[1]; last[2] = rgb[2];
                first = false;
                warned = false;
            } else if (!warned) {
                ESP_LOGW(TAG, "LED write failed: %s", esp_err_to_name(err));
                warned = true;
            }
        }
        if (st != last_state) {
            ESP_LOGI(TAG, "LED: %s", state_name(st));
            last_state = st;
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(HA_LED_TICK_MS));
    }
}

esp_err_t ha_led_init(void) {
#if CONFIG_HA_LED_RGB_ORDER
    const led_pixel_format_t pixel_format = LED_PIXEL_FORMAT_RGB;
#else
    const led_pixel_format_t pixel_format = LED_PIXEL_FORMAT_GRB;
#endif
    const led_strip_config_t strip_config = {
        .strip_gpio_num = CONFIG_HA_LED_GPIO,
        .max_leds = 3,
        .led_pixel_format = pixel_format,
#if CONFIG_HA_LED_WS2811_800KHZ
        .led_model = LED_MODEL_WS2811_800KHZ,
#else
        .led_model = LED_MODEL_WS2811,
#endif
        .flags.invert_out = false,
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 20000000,
        .flags.with_dma = false,
    };
    s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    ha_led_engine_init(&s_engine, &k_cfg, now_ms()); // idle, not linked until the wearable answers
    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &strip);
    if (err != ESP_OK) return err;
#if CONFIG_HA_LED_WS2811_800KHZ
    ESP_LOGI(TAG, "WS2811: GPIO%d, 3 pixels, 800 kHz, %s byte order",
             CONFIG_HA_LED_GPIO, CONFIG_HA_LED_RGB_ORDER ? "RGB" : "GRB");
#else
    ESP_LOGI(TAG, "WS2811: GPIO%d, 3 pixels, 400 kHz, %s byte order",
             CONFIG_HA_LED_GPIO, CONFIG_HA_LED_RGB_ORDER ? "RGB" : "GRB");
#endif
    // Above the detector task (5) so blink timing holds while the model runs.
    if (xTaskCreate(led_task, "ha_led", 3072, NULL, 6, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

void ha_led_report(ha_led_state_t state) {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    ha_led_engine_detect(&s_engine, state, now_ms());
    xSemaphoreGive(s_mx);
}

void ha_led_set_link(bool linked) {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    ha_led_engine_set_linked(&s_engine, linked, now_ms());
    xSemaphoreGive(s_mx);
}

void ha_led_dismiss(ha_led_state_t state) {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    ha_led_engine_dismiss(&s_engine, state, now_ms());
    xSemaphoreGive(s_mx);
}

void ha_led_rearm(ha_led_state_t state) {
    if (!s_mx) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    ha_led_engine_rearm(&s_engine, state);
    xSemaphoreGive(s_mx);
}
