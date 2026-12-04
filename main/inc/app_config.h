#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/*
 * Parametros fijos de hardware del prototipo.
 * Todo lo demas (LED, sensores, canales del mux, redes Wi-Fi) se configura desde la app
 * y queda en NVS (ver docs/ARQUITECTURA.md).
 */

// Bus I2C maestro (SDA/SCL del TCA9548A y los sensores)
#define I2C_MASTER_SDA_IO      6
#define I2C_MASTER_SCL_IO      7
#define I2C_MASTER_FREQ_HZ     400000
#define I2C_MASTER_NUM         0

/* Periodo del informe de estado por el puerto serie (segundos). 0 = desactivado. */
#define STATUS_LOG_PERIOD_S   10

/* Boton BOOT (GPIO9 en la DevKitC-1): mantenerlo apretado corta la red y abre el AP propio. */
#define BOOT_BTN_GPIO         9
#define BOOT_BTN_HOLD_MS      3000

#endif // APP_CONFIG_H
