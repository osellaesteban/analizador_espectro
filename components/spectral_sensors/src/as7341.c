#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "i2c_master_mgr.h"
#include "spectral_sensor_if.h"
#include "as7341.h"

static const char *TAG = "AS7341_DRIVER";

/* Registros AS7341 (distintos a los del AS7343) */
#define AS7341_REG_SMUX_RAM     0x00   /* 20 bytes de configuracion SMUX */
#define AS7341_REG_ENABLE       0x80
#define AS7341_REG_ATIME        0x81
#define AS7341_REG_ID           0x92
#define AS7341_REG_CH0_DATA_L   0x95
#define AS7341_REG_STATUS2      0xA3   /* AVALID (bit 6) */
#define AS7341_REG_CFG1         0xAA   /* AGAIN */
#define AS7341_REG_CFG6         0xAF   /* SMUX_CMD (bits 4:3) */
#define AS7341_REG_ASTEP_L      0xCA
#define AS7341_REG_ASTEP_H      0xCB

#define AS7341_ENABLE_PON       (1 << 0)
#define AS7341_ENABLE_SP_EN     (1 << 1)
#define AS7341_ENABLE_SMUXEN    (1 << 4)
#define AS7341_STATUS2_AVALID   (1 << 6)
#define AS7341_CFG6_SMUX_WRITE  0x10   /* SMUX_CMD = 10b: escribir RAM -> SMUX */
#define AS7341_GAIN_MAX         10     /* 512x */

typedef struct {
    uint8_t  atime;
    uint16_t astep;
} as7341_priv_t;

/* F1,F2,F3,F4 + Clear + NIR  ->  ADC0..ADC5 */
static const uint8_t smux_low_channels[20] = {
    0x30, 0x01, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00,
    0x50, 0x00, 0x00, 0x00, 0x20, 0x04, 0x00, 0x30,
    0x01, 0x50, 0x00, 0x06
};

/* F5,F6,F7,F8 + Clear + NIR  ->  ADC0..ADC5 */
static const uint8_t smux_high_channels[20] = {
    0x00, 0x00, 0x00, 0x40, 0x02, 0x00, 0x10, 0x03,
    0x50, 0x10, 0x03, 0x00, 0x00, 0x00, 0x24, 0x00,
    0x00, 0x50, 0x00, 0x06
};

static inline as7341_priv_t *priv(spectral_sensor_dev_t *dev)
{
    return (as7341_priv_t *)dev->priv_data;
}

/* Carga una configuracion SMUX. Debe hacerse con SP_EN = 0. */
static esp_err_t as7341_load_smux(void *h, const uint8_t *smux_config)
{
    esp_err_t ret = hal_i2c_write_reg(h, AS7341_REG_ENABLE, AS7341_ENABLE_PON);   /* SP_EN = 0 */
    if (ret != ESP_OK) return ret;

    ret = hal_i2c_write_reg(h, AS7341_REG_CFG6, AS7341_CFG6_SMUX_WRITE);
    if (ret != ESP_OK) return ret;

    ret = hal_i2c_write_reg_bytes(h, AS7341_REG_SMUX_RAM, smux_config, 20);
    if (ret != ESP_OK) return ret;

    /* SMUXEN dispara la copia RAM -> SMUX; el hardware lo limpia al terminar. */
    ret = hal_i2c_write_reg(h, AS7341_REG_ENABLE, AS7341_ENABLE_PON | AS7341_ENABLE_SMUXEN);
    if (ret != ESP_OK) return ret;

    for (int i = 0; i < 20; i++) {
        uint8_t en = 0;
        vTaskDelay(pdMS_TO_TICKS(10));
        if (hal_i2c_read_reg(h, AS7341_REG_ENABLE, &en, 1) == ESP_OK &&
            !(en & AS7341_ENABLE_SMUXEN)) {
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "Timeout cargando el SMUX");
    return ESP_ERR_TIMEOUT;
}

/* Mide con el SMUX ya cargado y devuelve 6 canales (ADC0..ADC5). */
static esp_err_t as7341_measure(spectral_sensor_dev_t *dev, uint16_t out[6])
{
    void *h = dev->i2c_dev_handle;

    esp_err_t ret = hal_i2c_write_reg(h, AS7341_REG_ENABLE,
                                      AS7341_ENABLE_PON | AS7341_ENABLE_SP_EN);
    if (ret != ESP_OK) return ret;

    /* Integracion = (ATIME+1)*(ASTEP+1)*2.78 us; timeout con margen x2 + 100 ms. */
    as7341_priv_t *p = priv(dev);
    uint64_t us = ((uint64_t)p->atime + 1) * ((uint64_t)p->astep + 1) * 278 / 100;
    uint32_t timeout_ms = (uint32_t)(us / 1000) * 2 + 100;

    uint32_t waited = 0;
    for (;;) {
        uint8_t st2 = 0;
        ret = hal_i2c_read_reg(h, AS7341_REG_STATUS2, &st2, 1);
        if (ret != ESP_OK) return ret;
        if (st2 & AS7341_STATUS2_AVALID) break;
        if (waited >= timeout_ms) {
            ESP_LOGW(TAG, "Timeout esperando AVALID (%u ms)", (unsigned)timeout_ms);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        waited += 10;
    }

    uint8_t raw[12];
    ret = hal_i2c_read_reg(h, AS7341_REG_CH0_DATA_L, raw, sizeof(raw));
    if (ret != ESP_OK) return ret;

    /* Detener la medicion antes del proximo cambio de SMUX. */
    (void)hal_i2c_write_reg(h, AS7341_REG_ENABLE, AS7341_ENABLE_PON);

    for (int i = 0; i < 6; i++) {
        out[i] = (uint16_t)(raw[2 * i] | (raw[2 * i + 1] << 8));
    }
    return ESP_OK;
}

static esp_err_t as7341_init_impl(spectral_sensor_dev_t *dev)
{
    if (!dev || !dev->i2c_dev_handle || !dev->priv_data) return ESP_ERR_INVALID_ARG;

    uint8_t id = 0;
    esp_err_t ret = hal_i2c_read_reg(dev->i2c_dev_handle, AS7341_REG_ID, &id, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error leyendo ID de AS7341");
        return ret;
    }
    if ((id >> 2) != 0x09) {   /* ID del AS7341 en bits 7:2 (lee 0x24) */
        ESP_LOGE(TAG, "ID 0x%02X no corresponde a un AS7341 (canal MUX %u): revisar MUX_CHAN_*",
                 id, (unsigned)dev->mux_channel);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "AS7341 detectado con ID: 0x%02X", id);

    return hal_i2c_write_reg(dev->i2c_dev_handle, AS7341_REG_ENABLE, AS7341_ENABLE_PON);
}

static esp_err_t as7341_config_impl(spectral_sensor_dev_t *dev, const spectral_config_t *cfg)
{
    if (!dev || !dev->i2c_dev_handle || !dev->priv_data || !cfg) return ESP_ERR_INVALID_ARG;
    if (cfg->gain > AS7341_GAIN_MAX) return ESP_ERR_INVALID_ARG;

    void *h = dev->i2c_dev_handle;
    esp_err_t ret = hal_i2c_write_reg(h, AS7341_REG_ENABLE, AS7341_ENABLE_PON);   /* SP_EN = 0 */
    if (ret != ESP_OK) return ret;
    ret = hal_i2c_write_reg(h, AS7341_REG_ATIME, cfg->atime);
    if (ret != ESP_OK) return ret;
    ret = hal_i2c_write_reg(h, AS7341_REG_ASTEP_L, (uint8_t)(cfg->astep & 0xFF));
    if (ret != ESP_OK) return ret;
    ret = hal_i2c_write_reg(h, AS7341_REG_ASTEP_H, (uint8_t)(cfg->astep >> 8));
    if (ret != ESP_OK) return ret;
    ret = hal_i2c_write_reg(h, AS7341_REG_CFG1, (uint8_t)cfg->gain);
    if (ret != ESP_OK) return ret;

    priv(dev)->atime = cfg->atime;
    priv(dev)->astep = cfg->astep;
    return ESP_OK;
}

/* Salida (10 valores): F1 F2 F3 F4 F5 F6 F7 F8 CLEAR NIR */
static esp_err_t as7341_read_impl(spectral_sensor_dev_t *dev, uint16_t *buf,
                                  uint8_t max_len, uint8_t *out_count)
{
    if (!dev || !dev->i2c_dev_handle || !dev->priv_data || !buf || max_len < 10) {
        return ESP_ERR_INVALID_ARG;
    }

    uint16_t adc[6];

    esp_err_t ret = as7341_load_smux(dev->i2c_dev_handle, smux_low_channels);
    if (ret != ESP_OK) return ret;
    ret = as7341_measure(dev, adc);
    if (ret != ESP_OK) return ret;
    buf[0] = adc[0];  /* F1 */
    buf[1] = adc[1];  /* F2 */
    buf[2] = adc[2];  /* F3 */
    buf[3] = adc[3];  /* F4 */

    ret = as7341_load_smux(dev->i2c_dev_handle, smux_high_channels);
    if (ret != ESP_OK) return ret;
    ret = as7341_measure(dev, adc);
    if (ret != ESP_OK) return ret;
    buf[4] = adc[0];  /* F5 */
    buf[5] = adc[1];  /* F6 */
    buf[6] = adc[2];  /* F7 */
    buf[7] = adc[3];  /* F8 */
    buf[8] = adc[4];  /* CLEAR */
    buf[9] = adc[5];  /* NIR */

    if (out_count) *out_count = 10;
    return ESP_OK;
}

static const spectral_sensor_ops_t as7341_ops = {
    .init = as7341_init_impl,
    .configure = as7341_config_impl,
    .read_channels = as7341_read_impl,
};

esp_err_t as7341_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel)
{
    if (!dev) return ESP_ERR_INVALID_ARG;

    as7341_priv_t *p = calloc(1, sizeof(*p));
    if (!p) return ESP_ERR_NO_MEM;
    p->atime = 29;
    p->astep = 599;

    dev->ops = &as7341_ops;
    dev->i2c_dev_handle = i2c_dev_handle;
    dev->mux_channel = mux_channel;
    dev->priv_data = p;
    return ESP_OK;
}
