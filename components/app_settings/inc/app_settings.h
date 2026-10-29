#ifndef APP_SETTINGS_H
#define APP_SETTINGS_H

/*
 * app_settings: configuracion persistente (NVS), redes Wi-Fi guardadas y
 * almacenamiento de estudios. Contrato de claves: docs/ARQUITECTURA.md §7.
 * Requiere que nvs_flash_init() se haya llamado antes.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "json_lite.h"
#include "study_types.h"

#define SEQ_MAX        6
#define NET_MAX        5
#define SSID_LEN       33
#define PASS_LEN       65
#define HOSTNAME_LEN   32

typedef struct { char name[STEP_NAME_LEN]; uint8_t r, g, b; } seq_step_t;

typedef struct {
    int8_t   pin_r, pin_g, pin_b;       /* -1 = canal deshabilitado */
    uint8_t  common_anode;
    uint8_t  max_pct;                   /* tope de intensidad 1..100 */
    uint32_t freq_hz;                   /* 1000..39000 */
} led_cfg_t;

typedef struct {
    uint8_t  role;                      /* sensor_role_t */
    uint8_t  mux;                       /* canal del TCA9548A 0..7 */
    uint8_t  gain;
    uint8_t  atime;
    uint16_t astep;
} sensor_cfg_t;

typedef struct {
    led_cfg_t    led;
    sensor_cfg_t sensor[SENS_COUNT];    /* [SENS_AS7343], [SENS_AS7341] */
    uint16_t     settle_ms;
    uint8_t      avg, discard, seq_n;
    seq_step_t   seq[SEQ_MAX];
    char         ap_ssid[SSID_LEN];
    char         ap_pass[PASS_LEN];
    char         hostname[HOSTNAME_LEN];
} app_cfg_t;

/* Que cambio en un POST /api/config (mascara). */
#define CFG_CHG_LED     (1u << 0)   /* pines, frecuencia, anodo comun, tope */
#define CFG_CHG_SENSOR  (1u << 1)   /* sensor.* */
#define CFG_CHG_MEAS    (1u << 2)   /* meas.*, seq.* */
#define CFG_CHG_AP      (1u << 3)   /* ap.* */
#define CFG_CHG_HOST    (1u << 4)   /* net.hostname */

typedef struct {
    uint32_t changes;
    uint8_t  n_rej;
    char     rej[6][JSON_LITE_MAX_KEY];   /* claves rechazadas (pines reservados) */
} cfg_result_t;

esp_err_t app_settings_init(void);

void app_settings_defaults(app_cfg_t *c);
void app_settings_get(app_cfg_t *out);

/* Aplica un subconjunto de claves (recortando a rango), guarda en NVS. */
esp_err_t app_settings_apply_json(const jl_obj_t *j, cfg_result_t *res);
esp_err_t app_settings_reset(cfg_result_t *res);

/* Escribe el objeto de configuracion plano + "warnings":[...] (mas `extra` avisos opcionales). */
void app_settings_write_json(const app_cfg_t *c, jw_t *w, const char *const *extra, int n_extra);

/* Hash de sensor.* + meas.* + seq.*: si cambia, el fondo queda obsoleto. */
uint32_t app_settings_blank_hash(const app_cfg_t *c);

/* Tiempo de integracion de un ciclo en ms: (ATIME+1)(ASTEP+1)*2.78us. */
double app_settings_tint_ms(const sensor_cfg_t *s);

/* ---------------- redes Wi-Fi guardadas ---------------- */
typedef struct { char ssid[SSID_LEN]; char pass[PASS_LEN]; bool last; } saved_net_t;

int       app_settings_nets_get(saved_net_t out[NET_MAX]);               /* cantidad */
esp_err_t app_settings_net_add(const char *ssid, const char *pass);      /* ESP_ERR_NO_MEM si esta llena */
esp_err_t app_settings_net_delete(const char *ssid);
esp_err_t app_settings_net_set_last(const char *ssid);                   /* ESP_ERR_NOT_FOUND */

/* ---------------- estudios y fondo (study_store.c) ---------------- */
#define STUDY_RING 10

typedef struct {
    uint32_t id;
    int64_t  ts;
    char     name[STUDY_NAME_LEN];
    char     note[STUDY_NOTE_LEN];
    uint8_t  steps;
} study_info_t;

esp_err_t study_store_init(void);
esp_err_t study_store_save(study_t *s);                 /* asigna s->id; reemplaza el mas antiguo */
int       study_store_list(study_info_t *out, int max); /* mas nuevo primero */
esp_err_t study_store_load(uint32_t id, study_t *out);  /* ESP_ERR_NOT_FOUND */
esp_err_t study_store_delete(uint32_t id);
int       study_store_count(void);
esp_err_t study_store_save_blank(const study_t *s);
esp_err_t study_store_load_blank(study_t *out);         /* ESP_ERR_NOT_FOUND si no hay */

#endif /* APP_SETTINGS_H */
