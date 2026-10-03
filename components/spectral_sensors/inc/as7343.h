#ifndef AS7343_H
#define AS7343_H

#include "spectral_sensor_if.h"

esp_err_t as7343_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel);

#endif // AS7343_H