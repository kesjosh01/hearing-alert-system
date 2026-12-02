#include "alert_led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "sdkconfig.h"

#ifndef CONFIG_HA_LED_GPIO
#define CONFIG_HA_LED_GPIO 10
#endif
#ifndef CONFIG_HA_LED_BRIGHTNESS
#define CONFIG_HA_LED_BRIGHTNESS 32
#endif

#define LINK_FLASHES 3
#define LINK_FLASH_MS 200

static const char *TAG = "ha_led";
static led_strip_handle_t strip;
static SemaphoreHandle_t s_mx;
static TaskHandle_t s_task;
static ha_led_state_t s_alert = HA_LED_IDLE;
static bool s_linked;
static int s_flash_steps; /* even = white, odd = off; counts down to 0 */
static uint32_t s_shown = UINT32_MAX;

static uint32_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

/* Called with s_mx held. Writes the strip only when the colour changes. */
static esp_err_t render(void) {
    const uint8_t v = CONFIG_HA_LED_BRIGHTNESS;
    uint32_t c;
    if (s_alert == HA_LED_FIRE) c = rgb(v, 0, 0);
    else if (s_alert == HA_LED_DOORBELL) c = rgb(0, 0, v);
    else if (s_flash_steps > 0) c = (s_flash_steps % 2 == 0) ? rgb(v, v, v) : 0;
    else if (s_linked) c = rgb(0, v, 0);
    else c = rgb(v, (uint8_t)(v * 45 / 100), 0); // amber
    if (c == s_shown) return ESP_OK;
    esp_err_t err = led_strip_set_pixel(strip, 0, (c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff);
    if (err == ESP_OK) err = led_strip_refresh(strip);
    if (err == ESP_OK) s_shown = c;
    return err;
}

static void flash_task(void *arg) {
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(LINK_FLASH_MS));
            xSemaphoreTake(s_mx, portMAX_DELAY);
            bool more = s_flash_steps > 0 && --s_flash_steps > 0;
            render();
            xSemaphoreGive(s_mx);
            if (!more) break;
        }
    }
}

esp_err_t ha_led_init(void) {
    const led_strip_config_t strip_config = {
        .strip_gpio_num = CONFIG_HA_LED_GPIO,
        .max_leds = 1,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .led_model = LED_MODEL_WS2812,
        .flags.invert_out = false,
    };
    const led_strip_rmt_config_t rmt_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,
        .flags.with_dma = false,
    };
    s_mx = xSemaphoreCreateMutex();
    if (!s_mx) return ESP_ERR_NO_MEM;
    esp_err_t err = led_strip_new_rmt_device(&strip_config, &rmt_config, &strip);
    if (err != ESP_OK) return err;
    if (xTaskCreate(flash_task, "ha_led", 2048, NULL, 3, &s_task) != pdPASS) return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    err = render(); // amber until the wearable answers
    xSemaphoreGive(s_mx);
    return err;
}

esp_err_t ha_led_set_state(ha_led_state_t state) {
    if (!strip) return ESP_ERR_INVALID_STATE;
    if (state != HA_LED_IDLE && state != HA_LED_FIRE && state != HA_LED_DOORBELL)
        return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_alert = state;
    esp_err_t err = render();
    xSemaphoreGive(s_mx);
    return err;
}

void ha_led_set_link(bool linked) {
    if (!strip) return;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool rising = linked && !s_linked;
    s_linked = linked;
    s_flash_steps = rising ? LINK_FLASHES * 2 : 0;
    esp_err_t err = render();
    xSemaphoreGive(s_mx);
    if (err != ESP_OK) ESP_LOGW(TAG, "LED write failed: %s", esp_err_to_name(err));
    if (rising) xTaskNotifyGive(s_task);
}
