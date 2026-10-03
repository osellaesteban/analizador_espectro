#include "spectral_sensor_if.h"
#include "esp_log.h"

static const char *TAG = "SPECTRAL_IF";

esp_err_t spectral_sensor_init(spectral_sensor_dev_t *dev)
{
    if (!dev || !dev->ops || !dev->ops->init) return ESP_ERR_INVALID_ARG;
    return dev->ops->init(dev);
}

esp_err_t spectral_sensor_configure(spectral_sensor_dev_t *dev, const spectral_config_t *cfg)
{
    if (!dev || !dev->ops || !dev->ops->configure) return ESP_ERR_INVALID_ARG;
    return dev->ops->configure(dev, cfg);
}

esp_err_t spectral_sensor_read(spectral_sensor_dev_t *dev, uint16_t *out_data, uint8_t max_channels, uint8_t *channels_read)
{
    if (!dev || !dev->ops || !dev->ops->read_channels) return ESP_ERR_INVALID_ARG;
    return dev->ops->read_channels(dev, out_data, max_channels, channels_read);
}