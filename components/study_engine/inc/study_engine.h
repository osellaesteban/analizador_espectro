#ifndef STUDY_ENGINE_H
#define STUDY_ENGINE_H

/*
 * study_engine: maquina de estados de calibracion de fondo y medicion
 * (docs/ARQUITECTURA.md §2). Una tarea propia recorre la secuencia de pasos de
 * iluminacion, promedia lecturas de ambos sensores y guarda el resultado.
 * El LED se apaga siempre al terminar, cancelar o fallar.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_settings.h"

typedef enum { STUDY_ST_IDLE = 0, STUDY_ST_BLANK, STUDY_ST_MEASURING, STUDY_ST_ERROR } study_state_t;

typedef struct {
    study_state_t state;
    char          phase[56];
    uint8_t       step, of, pct;
    char          error[64];
} study_status_t;

typedef enum {
    SE_OK = 0,
    SE_BUSY,
    SE_NO_BLANK,
    SE_STALE_BLANK,
    SE_NO_SENSORS,     /* los dos sensores con rol "none" */
    SE_NO_MEM
} study_start_t;

esp_err_t     study_engine_init(void);                  /* crea la tarea y carga el fondo guardado */
study_start_t study_engine_start_blank(int64_t ts_ms);
study_start_t study_engine_start_measure(const char *name, const char *note, int64_t ts_ms);
void          study_engine_cancel(void);

bool study_engine_busy(void);
void study_engine_get_status(study_status_t *out);
void study_engine_blank_status(bool *valid, bool *stale, int64_t *ts_ms);

esp_err_t study_engine_get_blank(study_t *out);         /* ESP_ERR_NOT_FOUND si no hay */
esp_err_t study_engine_get_last(study_t *out);          /* ultimo estudio guardado */

/*
 * Lectura instantanea de ambos sensores con el LED como este.
 * ok[i] = false si ese sensor no respondio. SE_BUSY (ESP_ERR_INVALID_STATE) durante una tarea.
 */
esp_err_t study_engine_live(uint16_t raw[SENS_COUNT][STUDY_MAX_CH], bool ok[SENS_COUNT]);

#endif /* STUDY_ENGINE_H */
