#include "sensor_hub.h"
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "i2c_master_mgr.h"
#include "tca9548a.h"
#include "spectral_sensor_if.h"
#include "as7341.h"
#include "as7343.h"

static const char *TAG = "SENSOR_HUB";

#define SENSOR_I2C_ADDR   0x39
#define MUX_I2C_ADDR      TCA9548A_DEFAULT_ADDR
#define I2C_SPEED_HZ      400000

static SemaphoreHandle_t       s_lock;
static tca9548a_dev_t          s_mux;
static i2c_master_dev_handle_t s_handle;
static spectral_sensor_dev_t   s_dev[SENS_COUNT];
static sensor_cfg_t            s_cfg[SENS_COUNT];
static bool                    s_ok[SENS_COUNT];      /* ultima operacion correcta */
static bool                    s_ready[SENS_COUNT];   /* init+configure exitosos */
static bool                    s_mux_ok;
static bool                    s_inited;

static const char *IDS[SENS_COUNT]   = { "as7343", "as7341" };
static const char *TYPES[SENS_COUNT] = { "AS7343", "AS7341" };

static void scan_log(void)
{
    for (uint8_t ch = 0; ch < 8; ch++) {
        if (tca9548a_select_channel(&s_mux, ch) != ESP_OK) continue;
        esp_err_t p = i2c_master_probe(hal_i2c_get_bus_handle(), SENSOR_I2C_ADDR, 50);
        ESP_LOGI(TAG, "MUX ch%u: %s", ch, p == ESP_OK ? "responde en 0x39" : "sin respuesta");
    }
    tca9548a_disable_all(&s_mux);
}

/* Inicializa y configura un sensor. Con s_lock tomado. */
static esp_err_t setup_sensor(int i)
{
    spectral_sensor_dev_t *d = &s_dev[i];
    d->mux_channel = s_cfg[i].mux;

    esp_err_t ret = tca9548a_select_channel(&s_mux, d->mux_channel);
    if (ret == ESP_OK) ret = spectral_sensor_init(d);
    if (ret == ESP_OK) {
        spectral_config_t sc = {
            .gain = (spectral_gain_t)s_cfg[i].gain,
            .atime = s_cfg[i].atime,
            .astep = s_cfg[i].astep,
        };
        ret = spectral_sensor_configure(d, &sc);
    }
    s_ok[i] = s_ready[i] = (ret == ESP_OK);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "%s (mux ch%u) no disponible: %s", TYPES[i], (unsigned)d->mux_channel, esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t sensor_hub_init(const app_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (s_inited) return sensor_hub_apply(cfg);

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    xSemaphoreTake(s_lock, portMAX_DELAY);

    s_mux_ok = (tca9548a_init(&s_mux, MUX_I2C_ADDR, I2C_SPEED_HZ) == ESP_OK);
    if (!s_mux_ok) ESP_LOGE(TAG, "TCA9548A no responde en 0x%02X", MUX_I2C_ADDR);

    esp_err_t ret = hal_i2c_add_device(SENSOR_I2C_ADDR, I2C_SPEED_HZ, &s_handle);
    if (ret != ESP_OK) {
        xSemaphoreGive(s_lock);
        return ret;
    }

    as7343_create(&s_dev[SENS_AS7343], s_handle, cfg->sensor[SENS_AS7343].mux);
    as7341_create(&s_dev[SENS_AS7341], s_handle, cfg->sensor[SENS_AS7341].mux);
    s_inited = true;

    if (s_mux_ok) scan_log();
    xSemaphoreGive(s_lock);

    return sensor_hub_apply(cfg);
}

esp_err_t sensor_hub_apply(const app_cfg_t *cfg)
{
    if (!cfg || !s_inited) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < SENS_COUNT; i++) s_cfg[i] = cfg->sensor[i];

    if (s_cfg[SENS_AS7343].mux == s_cfg[SENS_AS7341].mux) {
        ESP_LOGW(TAG, "Ambos sensores en el canal de mux %u: la direccion 0x39 colisiona", (unsigned)s_cfg[0].mux);
    }

    esp_err_t first = ESP_OK;
    if (!s_mux_ok) {
        s_mux_ok = (tca9548a_init(&s_mux, MUX_I2C_ADDR, I2C_SPEED_HZ) == ESP_OK);
    }
    if (!s_mux_ok) {
        for (int i = 0; i < SENS_COUNT; i++) s_ok[i] = s_ready[i] = false;
        xSemaphoreGive(s_lock);
        return ESP_ERR_NOT_FOUND;
    }
    for (int i = 0; i < SENS_COUNT; i++) {
        esp_err_t r = setup_sensor(i);
        if (r != ESP_OK && first == ESP_OK) first = r;
    }
    xSemaphoreGive(s_lock);
    return first;
}

void sensor_hub_info(int sensor, sensor_info_t *out)
{
    if (!out || sensor < 0 || sensor >= SENS_COUNT) return;
    out->id = IDS[sensor];
    out->type = TYPES[sensor];
    out->role = s_cfg[sensor].role;
    out->ok = s_ok[sensor];
    out->channels = study_channels(sensor);
}

esp_err_t sensor_hub_prepare(int sensor)
{
    if (sensor < 0 || sensor >= SENS_COUNT || !s_inited) return ESP_ERR_INVALID_ARG;
    if (!s_ready[sensor]) return ESP_ERR_INVALID_STATE;
    if (sensor != SENS_AS7343) return ESP_OK;     /* el AS7341 reinicia la integracion en cada lectura */

    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t ret = tca9548a_select_channel(&s_mux, s_dev[sensor].mux_channel);
    if (ret == ESP_OK) ret = as7343_restart(&s_dev[sensor]);
    s_ok[sensor] = (ret == ESP_OK);
    xSemaphoreGive(s_lock);
    return ret;
}

esp_err_t sensor_hub_read(int sensor, uint16_t out[STUDY_MAX_CH], uint8_t *n)
{
    if (sensor < 0 || sensor >= SENS_COUNT || !out || !s_inited) return ESP_ERR_INVALID_ARG;
    if (!s_ready[sensor]) return ESP_ERR_INVALID_STATE;

    uint16_t raw[18] = { 0 };
    uint8_t count = 0;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t ret = tca9548a_select_channel(&s_mux, s_dev[sensor].mux_channel);
    if (ret == ESP_OK) {
        ret = spectral_sensor_read(&s_dev[sensor], raw,
                                   sensor == SENS_AS7343 ? AS7343_RAW_CHANNELS : 10, &count);
    }
    s_ok[sensor] = (ret == ESP_OK);
    xSemaphoreGive(s_lock);
    if (ret != ESP_OK) return ret;

    memset(out, 0, STUDY_MAX_CH * sizeof(uint16_t));
    if (sensor == SENS_AS7343) {
        if (count != AS7343_RAW_CHANNELS) return ESP_ERR_INVALID_SIZE;
        as7343_sort_channels(raw, out);
        if (n) *n = AS7343_SORTED_CHANNELS;
    } else {
        memcpy(out, raw, 10 * sizeof(uint16_t));
        if (n) *n = 10;
    }
    return ESP_OK;
}
