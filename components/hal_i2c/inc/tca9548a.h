#ifndef TCA9548A_H
#define TCA9548A_H

#include "driver/i2c_master.h"
#include "esp_err.h"

#define TCA9548A_DEFAULT_ADDR 0x70

typedef struct {
    i2c_master_dev_handle_t i2c_dev;
    int8_t current_channel;
} tca9548a_dev_t;

// Inicializa el dispositivo multiplexor TCA9548A
esp_err_t tca9548a_init(tca9548a_dev_t *dev, uint16_t addr, uint32_t clk_speed_hz);

// Habilita un canal específico del Mux (0 a 7)
esp_err_t tca9548a_select_channel(tca9548a_dev_t *dev, uint8_t channel);

// Deshabilita todos los canales del Mux
esp_err_t tca9548a_disable_all(tca9548a_dev_t *dev);

#endif // TCA9548A_H