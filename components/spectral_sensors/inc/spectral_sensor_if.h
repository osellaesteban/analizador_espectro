#ifndef SPECTRAL_SENSOR_IF_H
#define SPECTRAL_SENSOR_IF_H

#include "esp_err.h"
#include "spectral_types.h"

typedef struct spectral_sensor_dev_t spectral_sensor_dev_t;

typedef struct {
    esp_err_t (*init)(spectral_sensor_dev_t *dev);
    esp_err_t (*configure)(spectral_sensor_dev_t *dev, const spectral_config_t *cfg);
    esp_err_t (*read_channels)(spectral_sensor_dev_t *dev, uint16_t *out_data, uint8_t max_channels, uint8_t *channels_read);
} spectral_sensor_ops_t;

struct spectral_sensor_dev_t {
    uint8_t mux_channel;              // Canal del TCA9548A
    void *i2c_dev_handle;             // i2c_master_dev_handle_t
    const spectral_sensor_ops_t *ops; // Métodos VTable
    void *priv_data;                  // Datos privados del driver
};

esp_err_t spectral_sensor_init(spectral_sensor_dev_t *dev);
esp_err_t spectral_sensor_configure(spectral_sensor_dev_t *dev, const spectral_config_t *cfg);
esp_err_t spectral_sensor_read(spectral_sensor_dev_t *dev, uint16_t *out_data, uint8_t max_channels, uint8_t *channels_read);

#endif // SPECTRAL_SENSOR_IF_H