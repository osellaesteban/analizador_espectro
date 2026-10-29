#include <string.h>
#include "i2c_master_mgr.h"
#include "esp_log.h"

static const char *TAG = "HAL_I2C";
static i2c_master_bus_handle_t s_bus_handle = NULL;

esp_err_t hal_i2c_master_init(gpio_num_t sda_io, gpio_num_t scl_io, i2c_port_num_t port_num, uint32_t clk_speed_hz)
{
    if (s_bus_handle != NULL) {
        ESP_LOGW(TAG, "El bus I2C ya se encuentra inicializado");
        return ESP_OK;
    }

    i2c_master_bus_config_t bus_config = {
        .i2c_port = port_num,
        .sda_io_num = sda_io,
        .scl_io_num = scl_io,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t ret = i2c_new_master_bus(&bus_config, &s_bus_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Error al crear el bus I2C maestro: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "Bus I2C maestro inicializado (SDA: %d, SCL: %d)", sda_io, scl_io);
    return ESP_OK;
}

i2c_master_bus_handle_t hal_i2c_get_bus_handle(void)
{
    return s_bus_handle;
}

esp_err_t hal_i2c_add_device(uint16_t dev_addr, uint32_t scl_speed_hz, i2c_master_dev_handle_t *out_handle)
{
    if (s_bus_handle == NULL || out_handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = dev_addr,
        .scl_speed_hz = scl_speed_hz,
    };

    return i2c_master_bus_add_device(s_bus_handle, &dev_config, out_handle);
}

esp_err_t hal_i2c_read_reg(void *i2c_dev_handle, uint8_t reg, uint8_t *data, size_t len) {
    if (!i2c_dev_handle || !data || len == 0) return ESP_ERR_INVALID_ARG;
    
    i2c_master_dev_handle_t dev = (i2c_master_dev_handle_t)i2c_dev_handle;
    return i2c_master_transmit_receive(dev, &reg, 1, data, len, -1);
}

esp_err_t hal_i2c_read_reg_stop(void *i2c_dev_handle, uint8_t reg, uint8_t *data, size_t len) {
    if (!i2c_dev_handle || !data || len == 0) return ESP_ERR_INVALID_ARG;

    i2c_master_dev_handle_t dev = (i2c_master_dev_handle_t)i2c_dev_handle;
    esp_err_t ret = i2c_master_transmit(dev, &reg, 1, -1);
    if (ret != ESP_OK) return ret;
    return i2c_master_receive(dev, data, len, -1);
}

esp_err_t hal_i2c_write_reg(void *i2c_dev_handle, uint8_t reg, uint8_t data) {
    if (!i2c_dev_handle) return ESP_ERR_INVALID_ARG;
    
    i2c_master_dev_handle_t dev = (i2c_master_dev_handle_t)i2c_dev_handle;
    uint8_t buffer[2] = {reg, data};
    return i2c_master_transmit(dev, buffer, 2, -1);
}

esp_err_t hal_i2c_write_reg_bytes(void *i2c_dev_handle, uint8_t reg, const uint8_t *data, size_t len) {
    if (!i2c_dev_handle || !data || len == 0) return ESP_ERR_INVALID_ARG;
    
    i2c_master_dev_handle_t dev = (i2c_master_dev_handle_t)i2c_dev_handle;
    uint8_t buffer[len + 1];
    buffer[0] = reg;
    memcpy(&buffer[1], data, len);
    
    return i2c_master_transmit(dev, buffer, len + 1, -1);
}
