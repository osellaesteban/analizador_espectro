#ifndef AS7341_H
#define AS7341_H

#include "spectral_sensor_if.h"





// Crea e inicializa la instancia VTable para AS7341
esp_err_t as7341_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel);

#endif // AS7341_H