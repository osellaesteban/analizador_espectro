#ifndef STUDY_TYPES_H
#define STUDY_TYPES_H

#include <stdint.h>

/* Indices de sensor usados en toda la aplicacion (orden de la API: AS7343 primero). */
enum { SENS_AS7343 = 0, SENS_AS7341 = 1, SENS_COUNT = 2 };

typedef enum { ROLE_NONE = 0, ROLE_T180 = 1, ROLE_F90 = 2 } sensor_role_t;

#define STUDY_MAX_STEPS   6
#define STUDY_MAX_CH      14        /* AS7343 = 14, AS7341 = 10 */
#define STUDY_NAME_LEN    32
#define STUDY_NOTE_LEN    64
#define STEP_NAME_LEN     12        /* 11 caracteres + NUL */

/* Canales utiles por sensor (orden de la API, ver docs/ARQUITECTURA.md §7). */
static inline uint8_t study_channels(int sensor) { return sensor == SENS_AS7343 ? 14 : 10; }

typedef struct {
    uint8_t  role;       /* sensor_role_t */
    uint8_t  gain;
    uint8_t  atime;
    uint8_t  ch_count;
    uint16_t astep;
    uint16_t _pad;
} study_sensor_t;

typedef struct {
    char     name[STEP_NAME_LEN];
    uint8_t  r, g, b, _pad;
    uint16_t blank[SENS_COUNT][STUDY_MAX_CH];
    uint16_t sample[SENS_COUNT][STUDY_MAX_CH];
} study_step_t;

/* Estudio autocontenido: datos, fondo vigente y configuracion usada. */
typedef struct {
    uint32_t id;
    int64_t  ts;                         /* ms epoch del celular */
    char     name[STUDY_NAME_LEN];
    char     note[STUDY_NOTE_LEN];
    uint8_t  n_steps, avg, discard, _pad0;
    uint16_t settle_ms, _pad1;
    uint32_t led_freq_hz;
    uint32_t cfg_hash;                   /* hash de sensor.*, meas.*, seq.* */
    study_sensor_t sensor[SENS_COUNT];
    study_step_t   steps[STUDY_MAX_STEPS];
} study_t;

#endif /* STUDY_TYPES_H */
