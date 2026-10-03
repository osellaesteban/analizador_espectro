#include "tca9548a.h"
#include "i2c_master_mgr.h"
#include "esp_log.h"

static const char *TAG = "TCA9548A";

esp_err_t tca9548a_init(tca9548a_dev_t *dev, uint16_t addr, uint32_t clk_speed_hz)
{
    if (!dev) return ESP_ERR_INVALID_ARG;

    dev->current_channel = -1;
    esp_err_t ret = hal_i2c_add_device(addr, clk_speed_hz, &dev->i2c_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error registrando TCA9548A en la direccion 0x%02X", addr);
        return ret;
    }

    // Desactivar todos los canales al iniciar
    return tca9548a_disable_all(dev);
}

esp_err_t tca9548a_select_channel(tca9548a_dev_t *dev, uint8_t channel)
{
    if (!dev || !dev->i2c_dev || channel > 7) {
        return ESP_ERR_INVALID_ARG;
    }

    // Si el canal deseado ya esta activo, se evita la transaccion en el bus
    if (dev->current_channel == channel) {
        return ESP_OK;
    }

    uint8_t control_byte = (1 << channel);
    esp_err_t ret = i2c_master_transmit(dev->i2c_dev, &control_byte, 1, 100);
    if (ret == ESP_OK) {
        dev->current_channel = channel;
    } else {
        ESP_LOGE(TAG, "Error seleccionando canal %d", channel);
    }

    return ret;
}

esp_err_t tca9548a_disable_all(tca9548a_dev_t *dev)
{
    if (!dev || !dev->i2c_dev) return ESP_ERR_INVALID_ARG;

    uint8_t control_byte = 0x00;
    esp_err_t ret = i2c_master_transmit(dev->i2c_dev, &control_byte, 1, 100);
    if (ret == ESP_OK) {
        dev->current_channel = -1;
    }

    return ret;
}