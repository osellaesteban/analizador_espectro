#ifndef SENSOR_HUB_H
#define SENSOR_HUB_H

/*
 * sensor_hub: dueno del TCA9548A y de los dos sensores espectrales.
 * Un mutex serializa todo acceso al bus (seleccion de canal + transaccion),
 * de modo que cualquier tarea puede pedir lecturas sin pisarse.
 *
 * Orden de los canales devueltos (docs/ARQUITECTURA.md §7):
 *   AS7341: F1 F2 F3 F4 F5 F6 F7 F8 CLR NIR                 (10)
 *   AS7343: F1 F2 FZ F3 F4 F5 FY FXL F6 F7 F8 NIR CLR1 CLR2 (14)
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_settings.h"

typedef struct {
    const char *id;        /* "as7343" / "as7341" */
    const char *type;      /* "AS7343" / "AS7341" */
    uint8_t     role;      /* sensor_role_t */
    bool        ok;        /* ultima inicializacion/lectura correcta */
    uint8_t     channels;
} sensor_info_t;

/* Requiere el bus I2C ya inicializado (hal_i2c_master_init). */
esp_err_t sensor_hub_init(const app_cfg_t *cfg);

/* Re-aplica canal de mux, ganancia, tiempos y rol (tambien reintenta sensores caidos). */
esp_err_t sensor_hub_apply(const app_cfg_t *cfg);

void sensor_hub_info(int sensor, sensor_info_t *out);

/* Descarta datos viejos: reinicia la integracion del sensor. Llamar tras cambiar el LED. */
esp_err_t sensor_hub_prepare(int sensor);

/* Lectura bloqueante (0.1-0.5 s). out recibe study_channels(sensor) valores. */
esp_err_t sensor_hub_read(int sensor, uint16_t out[STUDY_MAX_CH], uint8_t *n);

#endif /* SENSOR_HUB_H */
