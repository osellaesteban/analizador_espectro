#ifndef CALIB_STORE_H
#define CALIB_STORE_H

/*
 * calib_store: regiones con CRC dentro de la particion de datos "calib" (subtipo 0x40,
 * ver partitions.csv). Guarda lo que no entra en NVS: la tabla cruda del monocromador
 * (decenas de KB con paso de 1 nm), los documentos de calibracion y la LUT de los LEDs.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    CAL_REG_SENSOR_RAW = 0,   /* tabla cruda (binario, lo escribe calib_sensor) */
    CAL_REG_SENSOR_DOC,       /* resultados de la calibracion de sensores (JSON del navegador) */
    CAL_REG_LED_DOC,          /* resultados de la calibracion de LEDs (JSON del navegador) */
    CAL_REG_LED_LUT,          /* linealizacion de los LEDs (binario, lo escribe calib_led) */
    CAL_REG_COUNT
} cal_region_t;

bool   calib_store_available(void);                       /* existe la particion "calib" */
size_t calib_store_capacity(cal_region_t r);              /* bytes de datos utiles */

/* ESP_ERR_NOT_FOUND si no hay particion; ESP_ERR_INVALID_SIZE si no entra. */
esp_err_t calib_store_write(cal_region_t r, const void *data, size_t len);

/* ESP_ERR_NOT_FOUND si esta vacia o el CRC no coincide. len = bytes guardados. */
esp_err_t calib_store_size(cal_region_t r, size_t *len);
esp_err_t calib_store_read(cal_region_t r, void *buf, size_t cap, size_t *len);
esp_err_t calib_store_read_at(cal_region_t r, size_t off, void *buf, size_t n);   /* sin verificar CRC */
esp_err_t calib_store_erase(cal_region_t r);

#endif
