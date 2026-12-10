#ifndef MEAS_RUN_H
#define MEAS_RUN_H

/*
 * meas_run: barridos de LEDs guiados, controlables desde la web (y la consola):
 *   - MODE_LED:   R, G y B de 0 a 100 % en pasos programables, un sensor por vez. Entre un sensor y otro
 *                 el equipo espera ("slider": cambiar el slider a mano y confirmar). Cada fila va a meas_log.
 *   - MODE_PROBE: la misma secuencia de iluminacion, pero el equipo solo enciende y espera en cada paso
 *                 (se mide a mano con la sonda comercial).
 * Una sola corrida a la vez; corre en su propia tarea.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum { MR_IDLE = 0, MR_WAIT_SLIDER, MR_RUNNING, MR_WAIT_STEP, MR_DONE, MR_ERROR, MR_CANCELLED } mr_state_t;
typedef enum { MR_MODE_LED = 0, MR_MODE_PROBE = 1 } mr_mode_t;

typedef struct {
    mr_state_t state;
    uint8_t    mode;
    int8_t     sensor;          /* sensor actual (SENS_*), -1 si no aplica */
    uint16_t   i, total;        /* paso actual (1..total) y pasos por sensor */
    uint8_t    color;           /* 0 R, 1 G, 2 B */
    uint8_t    pwm[3];
    uint8_t    step_pct;
    uint32_t   rows;            /* filas guardadas en meas_log */
    char       msg[80];
} meas_run_status_t;

/* which: -1 = ambos sensores, SENS_AS7343 o SENS_AS7341. ESP_ERR_INVALID_STATE si ya hay una corrida o un estudio. */
esp_err_t meas_run_start(mr_mode_t mode, int step_pct, int which, int avg, int settle_ms);
esp_err_t meas_run_next(void);      /* confirmar el slider / pasar al paso siguiente */
esp_err_t meas_run_back(void);      /* volver un paso (solo sonda) */
esp_err_t meas_run_cancel(void);
void      meas_run_status(meas_run_status_t *out);
bool      meas_run_busy(void);

#endif
