#ifndef MEAS_LOG_H
#define MEAS_LOG_H

/*
 * meas_log: registro en RAM del ultimo barrido de LEDs ("meas led") y su exportacion a CSV.
 * Cada fila: sensor, color y PWM de iluminacion, conteos crudos por canal. Las condiciones de
 * registro (ganancia, tiempo de integracion, promedios) se guardan una vez por barrido y se
 * repiten en cada fila del CSV.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_settings.h"
#include "study_types.h"

#define MEAS_MAX_ROWS   700            /* 2 sensores x 3 colores x 101 pasos (1 %) = 606 */

typedef struct {
    uint8_t  sensor;                   /* SENS_AS7343 / SENS_AS7341 */
    uint8_t  color;                    /* 0 = R, 1 = G, 2 = B */
    uint8_t  pwm[3];                   /* PWM % de cada LED en esta fila */
    uint8_t  flags;                    /* bit0: algun canal >= 65000 */
    uint16_t v[STUDY_MAX_CH];
} meas_row_t;

typedef struct {
    uint8_t      step_pct, avg;
    uint16_t     settle_ms;
    uint32_t     uptime_s;
    bool         used[SENS_COUNT];
    sensor_cfg_t cfg[SENS_COUNT];      /* configuracion de cada sensor al empezar */
    uint32_t     count;
} meas_meta_t;

/* Secuencia de iluminacion: R, G y B de 0 a 100 % en pasos de 'step' (siempre termina en 100). Devuelve la cantidad. */
#define MEAS_PLAN_MAX (3 * 101)
int meas_plan_build(int step, uint8_t *col, uint8_t *pwm);

/* Reserva y vacia el registro (descarta el anterior). */
esp_err_t meas_log_begin(const meas_meta_t *m);
esp_err_t meas_log_add(const meas_row_t *r);      /* ESP_ERR_NO_MEM si esta lleno */
bool      meas_log_meta(meas_meta_t *out);        /* false si no hay barrido */
bool      meas_log_row(uint32_t i, meas_row_t *out);

/* Texto CSV: comentarios (#) + encabezado, y una fila. Devuelven la longitud escrita. */
int meas_log_format_header(const meas_meta_t *m, char *buf, size_t cap);
int meas_log_format_row(const meas_meta_t *m, const meas_row_t *r, char *buf, size_t cap);

typedef int (*meas_out_fn)(void *ctx, const char *s, size_t n);   /* != 0: cortar */
esp_err_t meas_log_csv(meas_out_fn out, void *ctx);               /* ESP_ERR_NOT_FOUND si esta vacio */

#endif
