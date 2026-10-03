#ifndef APP_CONFIG_H
#define APP_CONFIG_H

// Asignacion de pines del Bus I2C
#define I2C_MASTER_SDA_IO      6
#define I2C_MASTER_SCL_IO      7
#define I2C_MASTER_FREQ_HZ     400000
#define I2C_MASTER_NUM         0

// Direcciones I2C
#define TCA9548A_I2C_ADDR      0x70
#define AS7341_I2C_ADDR        0x39
#define AS7343_I2C_ADDR        0x39

// Canales del multiplexor TCA9548A
#define MUX_CHAN_AS7341        0
#define MUX_CHAN_AS7343        1

// Credenciales Wi-Fi
#define WIFI_SSID       "Deco"
#define WIFI_PASS       

#endif // APP_CONFIG_H