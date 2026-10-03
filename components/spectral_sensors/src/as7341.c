#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Cabeceras del proyecto (i2c_master_mgr.h debe ir antes del uso de hal_i2c_*)
#include "i2c_master_mgr.h"     
#include "spectral_sensor_if.h" 
#include "as7341.h"

static const char *TAG = "AS7341_DRIVER";

static const uint8_t smux_low_channels[20] = {
    0x30, 0x01, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00,
    0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x67, 0x00
};

static const uint8_t smux_high_channels[20] = {
    0x00, 0x00, 0x01, 0x20, 0x30, 0x00, 0x00, 0x04,
    0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x67, 0x00
};

static esp_err_t as7341_write_smux(void *i2c_handle, const uint8_t *smux_config) {
    uint8_t enable_reg = 0;
    esp_err_t ret = hal_i2c_read_reg(i2c_handle, 0x80, &enable_reg, 1);
    if (ret != ESP_OK) return ret;

    enable_reg &= ~(1 << 1);
    hal_i2c_write_reg(i2c_handle, 0x80, enable_reg);

    hal_i2c_write_reg_bytes(i2c_handle, 0x00, smux_config, 20);
    hal_i2c_write_reg(i2c_handle, 0xAF, 0x10);
    
    enable_reg |= (1 << 0) | (1 << 1);
    return hal_i2c_write_reg(i2c_handle, 0x80, enable_reg);
}

static esp_err_t as7341_init_impl(spectral_sensor_dev_t *dev) {
    if (!dev || !dev->i2c_dev_handle) return ESP_ERR_INVALID_ARG;
    
    uint8_t id = 0;
    esp_err_t ret = hal_i2c_read_reg(dev->i2c_dev_handle, 0x92, &id, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error leyendo ID de AS7341");
        return ret;
    }
    ESP_LOGI(TAG, "AS7341 detectado con ID: 0x%02X", id);
    return ESP_OK;
}

static esp_err_t as7341_config_impl(spectral_sensor_dev_t *dev, const spectral_config_t *cfg) {
    if (!dev || !dev->i2c_dev_handle || !cfg) return ESP_ERR_INVALID_ARG;

    hal_i2c_write_reg(dev->i2c_dev_handle, 0x81, cfg->atime);
    hal_i2c_write_reg(dev->i2c_dev_handle, 0x82, cfg->astep & 0xFF);
    hal_i2c_write_reg(dev->i2c_dev_handle, 0x83, (cfg->astep >> 8) & 0xFF);
    hal_i2c_write_reg(dev->i2c_dev_handle, 0xaa, cfg->gain);

    return ESP_OK;
}

static esp_err_t as7341_read_impl(spectral_sensor_dev_t *dev, uint16_t *buf, uint8_t max_len, uint8_t *out_count) {
    if (!dev || !dev->i2c_dev_handle || !buf || max_len < 10) return ESP_ERR_INVALID_ARG;

    uint8_t raw[12];

    esp_err_t ret = as7341_write_smux(dev->i2c_dev_handle, smux_low_channels);
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(60));

    ret = hal_i2c_read_reg(dev->i2c_dev_handle, 0x95, raw, 12);
    if (ret != ESP_OK) return ret;

    buf[0] = (raw[1] << 8) | raw[0];
    buf[1] = (raw[3] << 8) | raw[2];
    buf[2] = (raw[5] << 8) | raw[4];
    buf[3] = (raw[7] << 8) | raw[6];

    ret = as7341_write_smux(dev->i2c_dev_handle, smux_high_channels);
    if (ret != ESP_OK) return ret;
    vTaskDelay(pdMS_TO_TICKS(60));

    ret = hal_i2c_read_reg(dev->i2c_dev_handle, 0x95, raw, 12);
    if (ret != ESP_OK) return ret;

    buf[4] = (raw[1] << 8) | raw[0];
    buf[5] = (raw[3] << 8) | raw[2];
    buf[6] = (raw[5] << 8) | raw[4];
    buf[7] = (raw[7] << 8) | raw[6];
    buf[8] = (raw[9] << 8) | raw[8];
    buf[9] = (raw[11] << 8) | raw[10];

    if (out_count) *out_count = 10;
    return ESP_OK;
}

static const spectral_sensor_ops_t as7341_ops = {
    .init = as7341_init_impl,
    .configure = as7341_config_impl,
    .read_channels = as7341_read_impl,
};

esp_err_t as7341_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel) {
    if (!dev) return ESP_ERR_INVALID_ARG;
    dev->ops = &as7341_ops;
    dev->i2c_dev_handle = i2c_dev_handle;
    dev->mux_channel = mux_channel;
    return ESP_OK;
}