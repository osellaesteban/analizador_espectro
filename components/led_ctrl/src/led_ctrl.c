#include "led_ctrl.h"
#include <string.h>
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "LED";

#define LEDC_XTAL_HZ   40000000u     /* reloj elegido: LEDC_USE_XTAL_CLK */
#define LEDC_MODE      LEDC_LOW_SPEED_MODE
#define LEDC_TIMER     LEDC_TIMER_0

static const ledc_channel_t CH[3] = { LEDC_CHANNEL_0, LEDC_CHANNEL_1, LEDC_CHANNEL_2 };

static SemaphoreHandle_t s_lock;
static led_cfg_t  s_cfg;
static bool       s_ready;
static uint8_t    s_bits;
static uint8_t    s_pct[3];          /* PWM efectivo (con LUT y tope) */
static uint8_t    s_req[3];          /* lo pedido (escala del usuario) */
static uint8_t    s_lut[3][LED_LUT_POINTS];
static bool       s_lut_on;

static int pin_of(int i)
{
    return i == 0 ? s_cfg.pin_r : (i == 1 ? s_cfg.pin_g : s_cfg.pin_b);
}

/* Nivel de salida con el LED apagado / encendido a pleno. */
static int off_level(void) { return s_cfg.common_anode ? 1 : 0; }
static int on_level(void)  { return s_cfg.common_anode ? 0 : 1; }

uint8_t led_ctrl_resolution_bits(uint32_t freq_hz)
{
    if (freq_hz == 0) freq_hz = 1;
    uint32_t ratio = LEDC_XTAL_HZ / freq_hz;     /* periodos de reloj por ciclo de PWM */
    uint8_t bits = 0;
    while ((2u << bits) <= ratio && bits < 14) bits++;   /* bits = floor(log2(ratio)) */
    if (bits < 2) bits = 2;
    if (bits > 14) bits = 14;
    return bits;
}

static void apply_channel(int i, uint8_t pct)
{
    int pin = pin_of(i);
    if (pin < 0) return;

    if (pct == 0) {
        ledc_stop(LEDC_MODE, CH[i], off_level());
    } else if (pct >= 100) {
        ledc_stop(LEDC_MODE, CH[i], on_level());
    } else {
        uint32_t full = 1u << s_bits;
        uint32_t on = (uint32_t)pct * full / 100u;
        uint32_t duty = s_cfg.common_anode ? (full - on) : on;
        ledc_set_duty(LEDC_MODE, CH[i], duty);
        ledc_update_duty(LEDC_MODE, CH[i]);
    }
}

void led_ctrl_deinit(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_ready) {
        for (int i = 0; i < 3; i++) {
            int pin = pin_of(i);
            if (pin < 0) continue;
            ledc_stop(LEDC_MODE, CH[i], off_level());
            gpio_reset_pin((gpio_num_t)pin);
            gpio_set_direction((gpio_num_t)pin, GPIO_MODE_OUTPUT);
            gpio_set_level((gpio_num_t)pin, off_level());
        }
        s_ready = false;
    }
    memset(s_pct, 0, sizeof(s_pct));
    memset(s_req, 0, sizeof(s_req));
    xSemaphoreGive(s_lock);
}

esp_err_t led_ctrl_init(const led_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    led_ctrl_deinit();          /* suelta la configuracion anterior (si habia) */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg = *cfg;
    s_bits = led_ctrl_resolution_bits(s_cfg.freq_hz);

    ledc_timer_config_t t = {
        .speed_mode = LEDC_MODE,
        .duty_resolution = (ledc_timer_bit_t)s_bits,
        .timer_num = LEDC_TIMER,
        .freq_hz = s_cfg.freq_hz,
        .clk_cfg = LEDC_USE_XTAL_CLK,
    };
    esp_err_t ret = ledc_timer_config(&t);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "ledc_timer_config fallo: %s", esp_err_to_name(ret));
        xSemaphoreGive(s_lock);
        return ret;
    }

    for (int i = 0; i < 3; i++) {
        int pin = pin_of(i);
        if (pin < 0) continue;
        ledc_channel_config_t c = {
            .gpio_num = pin,
            .speed_mode = LEDC_MODE,
            .channel = CH[i],
            .intr_type = LEDC_INTR_DISABLE,
            .timer_sel = LEDC_TIMER,
            .duty = s_cfg.common_anode ? ((1u << s_bits) - 1u) : 0u,   /* apagado */
            .hpoint = 0,
        };
        ret = ledc_channel_config(&c);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "ledc_channel_config(GPIO%d) fallo: %s", pin, esp_err_to_name(ret));
            xSemaphoreGive(s_lock);
            return ret;
        }
        ledc_stop(LEDC_MODE, CH[i], off_level());
    }
    s_ready = true;
    memset(s_pct, 0, sizeof(s_pct));
    memset(s_req, 0, sizeof(s_req));
    ESP_LOGI(TAG, "LED RGB listo: GPIO %d/%d/%d, %s, %u Hz, %u bits",
             s_cfg.pin_r, s_cfg.pin_g, s_cfg.pin_b,
             s_cfg.common_anode ? "anodo comun" : "catodo comun",
             (unsigned)s_cfg.freq_hz, (unsigned)s_bits);
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

/* Linealizacion: x = % de la potencia optica a PWM 100 %  ->  PWM % necesario. */
static uint8_t lut_map(int ch, uint8_t x)
{
    if (x == 0) return 0;
    unsigned k = x / 10u, rem = x % 10u;
    if (k >= 10) return s_lut[ch][10];
    int a = s_lut[ch][k], b = s_lut[ch][k + 1];
    return (uint8_t)(a + ((b - a) * (int)rem + 5) / 10);
}

static esp_err_t set_internal(uint8_t r, uint8_t g, uint8_t b, bool use_lut)
{
    if (!s_lock) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_ready) { xSemaphoreGive(s_lock); return ESP_ERR_INVALID_STATE; }

    uint8_t v[3] = { r, g, b };
    for (int i = 0; i < 3; i++) {
        if (v[i] > 100) v[i] = 100;
        s_req[i] = v[i];
        if (use_lut && s_lut_on) v[i] = lut_map(i, v[i]);
        if (v[i] > s_cfg.max_pct) v[i] = s_cfg.max_pct;
        s_pct[i] = v[i];
        apply_channel(i, v[i]);
    }
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

esp_err_t led_ctrl_set(uint8_t r, uint8_t g, uint8_t b)     { return set_internal(r, g, b, true); }
esp_err_t led_ctrl_set_raw(uint8_t r, uint8_t g, uint8_t b) { return set_internal(r, g, b, false); }

void led_ctrl_set_lut(const uint8_t inv[3][LED_LUT_POINTS], bool enabled)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (inv) {
        for (int c = 0; c < 3; c++) {
            uint8_t prev = 0;
            for (int k = 0; k < LED_LUT_POINTS; k++) {
                uint8_t v = inv[c][k] > 100 ? 100 : inv[c][k];
                if (k == 0) v = 0;
                if (v < prev) v = prev;                 /* monotona */
                s_lut[c][k] = prev = v;
            }
        }
    }
    s_lut_on = enabled && inv != NULL;
    xSemaphoreGive(s_lock);
}

bool led_ctrl_lut_enabled(void) { return s_lut_on; }

void led_ctrl_off(void) { led_ctrl_set(0, 0, 0); }

void led_ctrl_get(uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!s_lock) { if (r) *r = 0; if (g) *g = 0; if (b) *b = 0; return; }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (r) *r = s_req[0];
    if (g) *g = s_req[1];
    if (b) *b = s_req[2];
    xSemaphoreGive(s_lock);
}
