#include "calib_led.h"
#include <string.h>
#include "esp_log.h"
#include "calib_store.h"

static const char *TAG = "CAL_LED";

#define LUT_VER 1

typedef struct {
    uint8_t ver;
    uint8_t enabled;
    uint8_t inv[3][LED_LUT_POINTS];
} lut_blob_t;

bool calib_led_get(uint8_t inv[3][LED_LUT_POINTS], bool *enabled)
{
    lut_blob_t b;
    size_t n = 0;
    if (calib_store_read(CAL_REG_LED_LUT, &b, sizeof(b), &n) != ESP_OK || n != sizeof(b) || b.ver != LUT_VER) return false;
    if (inv) memcpy(inv, b.inv, sizeof(b.inv));
    if (enabled) *enabled = b.enabled != 0;
    return true;
}

esp_err_t calib_led_load(void)
{
    uint8_t inv[3][LED_LUT_POINTS];
    bool en;
    if (!calib_led_get(inv, &en)) return ESP_ERR_NOT_FOUND;
    led_ctrl_set_lut(inv, en);
    ESP_LOGI(TAG, "Linealizacion de LEDs %s", en ? "activa" : "guardada (desactivada)");
    return ESP_OK;
}

esp_err_t calib_led_set_lut(const uint8_t inv[3][LED_LUT_POINTS], bool enabled)
{
    if (!inv) return ESP_ERR_INVALID_ARG;
    lut_blob_t b = { .ver = LUT_VER, .enabled = enabled };
    memcpy(b.inv, inv, sizeof(b.inv));
    esp_err_t r = calib_store_write(CAL_REG_LED_LUT, &b, sizeof(b));
    if (r != ESP_OK) return r;
    led_ctrl_set_lut(inv, enabled);
    return ESP_OK;
}

esp_err_t calib_led_enable(bool enabled)
{
    uint8_t inv[3][LED_LUT_POINTS];
    if (!calib_led_get(inv, NULL)) return ESP_ERR_NOT_FOUND;
    return calib_led_set_lut(inv, enabled);
}
