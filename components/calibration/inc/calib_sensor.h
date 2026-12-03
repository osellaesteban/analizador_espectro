#ifndef CALIB_SENSOR_H
#define CALIB_SENSOR_H

/*
 * calib_sensor: sesion de calibracion espectral de los sensores con un monocromador.
 *
 * El monocromador se opera a mano (o con su propio software): la app le indica la longitud
 * de onda y, con la luz ya puesta en el sensor, pide una captura. El equipo promedia lecturas,
 * las guarda en una tabla en RAM (la sesion sobrevive a que el celular pierda la conexion) y
 * recien al "guardar" la vuelca a flash (region CAL_REG_SENSOR_RAW). La tabla cruda es la
 * fuente de verdad; las curvas derivadas (centroide, FWHM, respuesta) las calcula el navegador.
 *
 * Cada punto: {nm, sensor, flags, valores[14]} = 32 bytes. Un punto "oscuro" (flag CALP_DARK,
 * nm = 0) es la lectura con el haz tapado.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "study_types.h"

#define CALP_DARK   0x01
#define CALP_SAT    0x02       /* algun canal >= 65000 cuentas */

#define CAL_MAX_POINTS   2500
#define CAL_NM_MIN       300
#define CAL_NM_MAX       1100

/* Sin "packed": con estos tipos mide 32 B sin relleno, y asi se puede pasar &pt.v a funciones. */
typedef struct {
    uint16_t nm;
    uint8_t  sensor;                 /* SENS_AS7343 / SENS_AS7341 */
    uint8_t  flags;
    uint16_t v[STUDY_MAX_CH];        /* AS7341: 10 validos; AS7343: 14 */
} cal_point_t;

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t start_nm, end_nm, step_nm;
    uint8_t  sensor_mask;            /* bit0 = AS7343, bit1 = AS7341 */
    uint8_t  avg;
    int64_t  ts;                     /* ms epoch del celular al iniciar */
    struct __attribute__((packed)) { uint8_t gain, atime; uint16_t astep; } cfg[SENS_COUNT];
    uint32_t count;
} cal_hdr_t;

typedef enum { CAL_SRC_NONE = 0, CAL_SRC_RAM, CAL_SRC_FLASH } cal_src_t;

typedef struct {
    uint16_t start_nm, end_nm, step_nm;
    uint8_t  sensor_mask, avg;
    int64_t  ts;
    uint32_t count;
} calsens_params_t;

/* Errores especificos (ademas de los estandar de esp_err). */
#define CAL_ERR_CFG_CHANGED   ESP_ERR_INVALID_VERSION   /* cambio la config de sensores durante la sesion */

/*
 * Inicia la sesion en RAM (descarta la anterior) y apaga el LED. Con resume = true recupera
 * la tabla guardada en flash y sigue con sus mismos parametros (los argumentos se ignoran).
 * ESP_ERR_INVALID_STATE: hay un estudio en curso; ESP_ERR_NOT_FOUND: no hay nada que retomar;
 * CAL_ERR_CFG_CHANGED: la config de sensores actual difiere de la guardada.
 */
esp_err_t calsens_start(const calsens_params_t *p, bool resume);
void      calsens_end(void);                 /* libera la sesion en RAM (la flash no se toca) */
bool      calsens_active(void);

/* Captura un punto (bloqueante, ~0.3-3 s) y lo guarda/reemplaza en la tabla. */
esp_err_t calsens_capture(int sensor, bool dark, uint16_t nm, cal_point_t *out);
esp_err_t calsens_remove(int sensor, bool dark, uint16_t nm);

/* Guarda la tabla en flash (ESP_ERR_NOT_FOUND si no hay particion "calib"). */
esp_err_t calsens_save(void);

/* Acceso de solo lectura: la sesion en RAM si hay, si no la tabla guardada. */
cal_src_t calsens_source(void);
esp_err_t calsens_get_header(cal_hdr_t *out);
esp_err_t calsens_get_point(uint32_t i, cal_point_t *out);

/* Resumen de lo guardado en flash. false si no hay tabla valida. */
bool calsens_saved_info(cal_hdr_t *out);

#endif