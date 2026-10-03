#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "i2c_master_mgr.h"
#include "spectral_sensor_if.h"
#include "as7343.h"

static const char *TAG = "AS7343_DRIVER";

#define AS7343_REG_ENABLE       0x80
#define AS7343_REG_ATIME        0x81
#define AS7343_REG_ASTEP_L      0x82
#define AS7343_REG_ASTEP_H      0x83
#define AS7343_REG_GAIN         0xAA
#define AS7343_REG_CFG20        0xAF
#define AS7343_REG_STATUS       0xA3
#define AS7343_REG_DATA_START   0x95

#define AS7343_BIT_PON          (1 << 0)
#define AS7343_BIT_SP_EN        (1 << 1)
#define AS7343_BIT_AVAL         (1 << 3)

// 0x30 = Auto-SMUX 18 canales (cubre los 14 canales físicos del AS7343)
#define AS7343_AUTO_SMUX_18CH   0x30

static esp_err_t as7343_init_impl(spectral_sensor_dev_t *dev) {
    if (!dev || !dev->i2c_dev_handle) return ESP_ERR_INVALID_ARG;
    
    uint8_t id = 0;
    esp_err_t ret = hal_i2c_read_reg(dev->i2c_dev_handle, 0x92, &id, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error leyendo ID de AS7343");
        return ret;
    }
    ESP_LOGI(TAG, "AS7343 detectado con ID: 0x%02X", id);

    // 1. Encender el sensor (PON)
    ret = hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_ENABLE, AS7343_BIT_PON);
    if (ret != ESP_OK) return ret;

    // 2. Activar modo Auto-SMUX de 18 canales por Hardware
    ret = hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_CFG20, AS7343_AUTO_SMUX_18CH);
    if (ret != ESP_OK) return ret;

    // 3. Activar medición espectral (PON + SP_EN)
    return hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_ENABLE, AS7343_BIT_PON | AS7343_BIT_SP_EN);
}

static esp_err_t as7343_config_impl(spectral_sensor_dev_t *dev, const spectral_config_t *cfg) {
    if (!dev || !dev->i2c_dev_handle || !cfg) return ESP_ERR_INVALID_ARG;

    hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_ATIME, cfg->atime);
    hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_ASTEP_L, cfg->astep & 0xFF);
    hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_ASTEP_H, (cfg->astep >> 8) & 0xFF);
    hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_GAIN, cfg->gain);

    // Asegurar que Auto-SMUX y medición sigan activos tras reconfigurar
    hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_CFG20, AS7343_AUTO_SMUX_18CH);
    hal_i2c_write_reg(dev->i2c_dev_handle, AS7343_REG_ENABLE, AS7343_BIT_PON | AS7343_BIT_SP_EN);

    return ESP_OK;
}

static esp_err_t as7343_read_impl(spectral_sensor_dev_t *dev, uint16_t *buf, uint8_t max_len, uint8_t *out_count) {
    if (!dev || !dev->i2c_dev_handle || !buf || max_len < 14) return ESP_ERR_INVALID_ARG;

    // Buffer temporal para leer los registros de datos directamente
    uint8_t raw[28]; // 14 canales * 2 bytes/canal
    
    // Lectura continua de los 28 bytes de datos en una sola operación I2C
    esp_err_t ret = hal_i2c_read_reg(dev->i2c_dev_handle, AS7343_REG_DATA_START, raw, sizeof(raw));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error al leer datos del AS7343: %d", ret);
        return ret;
    }

    // Reconstruir los valores de 16-bits (Little-Endian)
    for (int i = 0; i < 14; i++) {
        buf[i] = (uint16_t)((raw[2 * i + 1] << 8) | raw[2 * i]);
    }

    if (out_count) *out_count = 14;
    return ESP_OK;
}

static const spectral_sensor_ops_t as7343_ops = {
    .init = as7343_init_impl,
    .configure = as7343_config_impl,
    .read_channels = as7343_read_impl,
};

esp_err_t as7343_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel) {
    if (!dev) return ESP_ERR_INVALID_ARG;
    dev->ops = &as7343_ops;
    dev->i2c_dev_handle = i2c_dev_handle;
    dev->mux_channel = mux_channel;
    return ESP_OK;
}