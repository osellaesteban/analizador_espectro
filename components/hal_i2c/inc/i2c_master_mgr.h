#ifndef I2C_MASTER_MGR_H
#define I2C_MASTER_MGR_H

#include "driver/i2c_master.h"
#include "esp_err.h"

// Inicializa el controlador del bus I2C maestro
esp_err_t hal_i2c_master_init(gpio_num_t sda_io, gpio_num_t scl_io, i2c_port_num_t port_num, uint32_t clk_speed_hz);

// Obtiene el handle del bus maestro inicializado
i2c_master_bus_handle_t hal_i2c_get_bus_handle(void);

// Registra un dispositivo esclavo en el bus I2C
esp_err_t hal_i2c_add_device(uint16_t dev_addr, uint32_t scl_speed_hz, i2c_master_dev_handle_t *out_handle);

esp_err_t hal_i2c_read_reg(void *i2c_dev_handle, uint8_t reg, uint8_t *data, size_t len);
// Igual que hal_i2c_read_reg pero con STOP entre la escritura del registro y la lectura
// (sin inicio repetido). Necesario para el AS7343.
esp_err_t hal_i2c_read_reg_stop(void *i2c_dev_handle, uint8_t reg, uint8_t *data, size_t len);
esp_err_t hal_i2c_write_reg(void *i2c_dev_handle, uint8_t reg, uint8_t data);
esp_err_t hal_i2c_write_reg_bytes(void *i2c_dev_handle, uint8_t reg, const uint8_t *data, size_t len);
#endif // I2C_MASTER_MGR_H