#include "study_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "led_ctrl.h"
#include "sensor_hub.h"

static const char *TAG = "STUDY";

typedef enum { JOB_BLANK, JOB_MEASURE } job_kind_t;

typedef struct {
    job_kind_t kind;
    int64_t    ts;
    char       name[STUDY_NAME_LEN];
    char       note[STUDY_NOTE_LEN];
} job_t;

static SemaphoreHandle_t s_mu;
static TaskHandle_t      s_task;
static study_status_t    s_status;
static job_t             s_job;
static volatile bool     s_cancel;
static study_t          *s_blank;          /* fondo vigente (cache de NVS) */

/* ------------------------------------------------------------------ */
/* Estado                                                             */
/* ------------------------------------------------------------------ */

static void set_phase(const char *fmt, const char *arg, uint8_t step, uint8_t of, uint8_t pct)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    snprintf(s_status.phase, sizeof(s_status.phase), fmt, arg ? arg : "");
    s_status.step = step;
    s_status.of = of;
    s_status.pct = pct;
    xSemaphoreGive(s_mu);
}

static void finish(study_state_t st, const char *err)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_status.state = st;
    s_status.phase[0] = '\0';
    s_status.step = 0;
    s_status.of = 0;
    s_status.pct = 0;
    snprintf(s_status.error, sizeof(s_status.error), "%s", err ? err : "");
    xSemaphoreGive(s_mu);
}

bool study_engine_busy(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool b = s_status.state == STUDY_ST_BLANK || s_status.state == STUDY_ST_MEASURING;
    xSemaphoreGive(s_mu);
    return b;
}

void study_engine_get_status(study_status_t *out)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_mu);
}

void study_engine_blank_status(bool *valid, bool *stale, int64_t *ts_ms)
{
    app_cfg_t cfg;
    app_settings_get(&cfg);
    uint32_t h = app_settings_blank_hash(&cfg);

    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool v = s_blank != NULL;
    if (valid) *valid = v;
    if (stale) *stale = v && s_blank->cfg_hash != h;
    if (ts_ms) *ts_ms = v ? s_blank->ts : 0;
    xSemaphoreGive(s_mu);
}

esp_err_t study_engine_get_blank(study_t *out)
{
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    if (s_blank) { *out = *s_blank; ret = ESP_OK; }
    xSemaphoreGive(s_mu);
    return ret;
}

esp_err_t study_engine_get_last(study_t *out)
{
    study_info_t info;
    if (study_store_list(&info, 1) < 1) return ESP_ERR_NOT_FOUND;
    return study_store_load(info.id, out);
}

/* ------------------------------------------------------------------ */
/* Tarea                                                              */
/* ------------------------------------------------------------------ */

/* Espera interrumpible por cancelacion. true si se cancelo. */
static bool sleep_cancellable(uint32_t ms)
{
    while (ms > 0) {
        if (s_cancel) return true;
        uint32_t d = ms > 50 ? 50 : ms;
        vTaskDelay(pdMS_TO_TICKS(d));
        ms -= d;
    }
    return s_cancel;
}

/* Descarta `discard` lecturas y promedia `avg`. */
static esp_err_t acquire(int sensor, uint8_t discard, uint8_t avg, uint16_t out[STUDY_MAX_CH])
{
    uint16_t v[STUDY_MAX_CH];
    uint8_t n = 0;
    uint32_t acc[STUDY_MAX_CH] = { 0 };

    esp_err_t ret = sensor_hub_prepare(sensor);
    if (ret != ESP_OK) return ret;

    for (int i = 0; i < discard + avg; i++) {
        if (s_cancel) return ESP_ERR_INVALID_STATE;
        ret = sensor_hub_read(sensor, v, &n);
        if (ret != ESP_OK) {                         /* un reintento */
            sensor_hub_prepare(sensor);
            ret = sensor_hub_read(sensor, v, &n);
            if (ret != ESP_OK) return ret;
        }
        if (i >= discard) for (int c = 0; c < STUDY_MAX_CH; c++) acc[c] += v[c];
    }
    for (int c = 0; c < STUDY_MAX_CH; c++) out[c] = (uint16_t)((acc[c] + avg / 2u) / avg);
    return ESP_OK;
}

static void run_job(const job_t *job)
{
    char err[64] = "";
    bool cancelled = false;

    app_cfg_t cfg;
    app_settings_get(&cfg);

    study_t *st = calloc(1, sizeof(*st));
    if (!st) { finish(STUDY_ST_ERROR, "Sin memoria"); return; }

    st->ts = job->ts;
    strlcpy(st->name, job->kind == JOB_BLANK ? "Fondo" : job->name, sizeof(st->name));
    strlcpy(st->note, job->note, sizeof(st->note));
    st->n_steps = cfg.seq_n;
    st->avg = cfg.avg;
    st->discard = cfg.discard;
    st->settle_ms = cfg.settle_ms;
    st->led_freq_hz = cfg.led.freq_hz;
    st->cfg_hash = app_settings_blank_hash(&cfg);
    for (int i = 0; i < SENS_COUNT; i++) {
        st->sensor[i] = (study_sensor_t){ .role = cfg.sensor[i].role, .gain = cfg.sensor[i].gain,
                                          .atime = cfg.sensor[i].atime, .ch_count = study_channels(i),
                                          .astep = cfg.sensor[i].astep };
    }

    const uint8_t n = cfg.seq_n;
    for (uint8_t s = 0; s < n && !cancelled && err[0] == '\0'; s++) {
        study_step_t *ss = &st->steps[s];
        strlcpy(ss->name, cfg.seq[s].name, sizeof(ss->name));
        ss->r = cfg.seq[s].r; ss->g = cfg.seq[s].g; ss->b = cfg.seq[s].b;
        if (job->kind == JOB_MEASURE && s_blank) {
            memcpy(ss->blank, s_blank->steps[s].sample, sizeof(ss->blank));
        }

        set_phase("Estabilizando LED «%s»", ss->name, s + 1, n, (uint8_t)(100u * s / n));
        led_ctrl_set(ss->r, ss->g, ss->b);
        if (sleep_cancellable(cfg.settle_ms)) { cancelled = true; break; }

        set_phase("Midiendo «%s»", ss->name, s + 1, n, (uint8_t)(100u * (2u * s + 1u) / (2u * n)));
        for (int i = 0; i < SENS_COUNT && !cancelled && err[0] == '\0'; i++) {
            if (cfg.sensor[i].role == ROLE_NONE) continue;
            esp_err_t r = acquire(i, cfg.discard, cfg.avg, ss->sample[i]);
            if (s_cancel) cancelled = true;
            else if (r != ESP_OK) {
                snprintf(err, sizeof(err), "Error leyendo %s (%s)", i == SENS_AS7343 ? "AS7343" : "AS7341", esp_err_to_name(r));
            }
        }
    }

    led_ctrl_off();         /* siempre */

    if (cancelled) {
        ESP_LOGI(TAG, "Tarea cancelada");
        finish(STUDY_ST_IDLE, "");
    } else if (err[0]) {
        ESP_LOGE(TAG, "%s", err);
        finish(STUDY_ST_ERROR, err);
    } else if (job->kind == JOB_BLANK) {
        esp_err_t r = study_store_save_blank(st);
        if (r != ESP_OK) ESP_LOGW(TAG, "Fondo no guardado en NVS: %s", esp_err_to_name(r));
        xSemaphoreTake(s_mu, portMAX_DELAY);
        if (!s_blank) s_blank = malloc(sizeof(*s_blank));
        if (s_blank) *s_blank = *st;
        xSemaphoreGive(s_mu);
        ESP_LOGI(TAG, "Fondo calibrado");
        finish(STUDY_ST_IDLE, "");
    } else {
        esp_err_t r = study_store_save(st);
        if (r != ESP_OK) {
            finish(STUDY_ST_ERROR, "No se pudo guardar el estudio");
        } else {
            ESP_LOGI(TAG, "Estudio %u guardado", (unsigned)st->id);
            finish(STUDY_ST_IDLE, "");
        }
    }
    free(st);
}

static void study_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        job_t job = s_job;
        run_job(&job);
    }
}

esp_err_t study_engine_init(void)
{
    s_mu = xSemaphoreCreateMutex();
    if (!s_mu) return ESP_ERR_NO_MEM;

    study_t *b = malloc(sizeof(*b));
    if (b && study_store_load_blank(b) == ESP_OK) {
        s_blank = b;
        ESP_LOGI(TAG, "Fondo cargado de NVS");
    } else {
        free(b);
    }
    if (xTaskCreate(study_task, "study", 5120, NULL, 4, &s_task) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Inicio / cancelacion                                               */
/* ------------------------------------------------------------------ */

static study_start_t start_job(job_kind_t kind, const char *name, const char *note, int64_t ts)
{
    app_cfg_t cfg;
    app_settings_get(&cfg);
    if (cfg.sensor[SENS_AS7343].role == ROLE_NONE && cfg.sensor[SENS_AS7341].role == ROLE_NONE) return SE_NO_SENSORS;
    uint32_t h = app_settings_blank_hash(&cfg);

    xSemaphoreTake(s_mu, portMAX_DELAY);
    study_start_t ret = SE_OK;
    if (s_status.state == STUDY_ST_BLANK || s_status.state == STUDY_ST_MEASURING) ret = SE_BUSY;
    else if (kind == JOB_MEASURE && !s_blank) ret = SE_NO_BLANK;
    else if (kind == JOB_MEASURE && s_blank->cfg_hash != h) ret = SE_STALE_BLANK;

    if (ret == SE_OK) {
        s_job.kind = kind;
        s_job.ts = ts;
        strlcpy(s_job.name, name ? name : "", sizeof(s_job.name));
        strlcpy(s_job.note, note ? note : "", sizeof(s_job.note));
        s_cancel = false;
        memset(&s_status, 0, sizeof(s_status));
        s_status.state = kind == JOB_BLANK ? STUDY_ST_BLANK : STUDY_ST_MEASURING;
        s_status.of = cfg.seq_n;
        snprintf(s_status.phase, sizeof(s_status.phase), "Iniciando");
    }
    xSemaphoreGive(s_mu);

    if (ret == SE_OK) xTaskNotifyGive(s_task);
    return ret;
}

study_start_t study_engine_start_blank(int64_t ts_ms)
{
    return start_job(JOB_BLANK, "Fondo", "", ts_ms);
}

study_start_t study_engine_start_measure(const char *name, const char *note, int64_t ts_ms)
{
    return start_job(JOB_MEASURE, name, note, ts_ms);
}

void study_engine_cancel(void)
{
    s_cancel = true;
}

/* ------------------------------------------------------------------ */
/* Lectura en vivo                                                    */
/* ------------------------------------------------------------------ */

esp_err_t study_engine_live(uint16_t raw[SENS_COUNT][STUDY_MAX_CH], bool ok[SENS_COUNT])
{
    if (study_engine_busy()) return ESP_ERR_INVALID_STATE;

    app_cfg_t cfg;
    app_settings_get(&cfg);
    for (int i = 0; i < SENS_COUNT; i++) {
        uint8_t n = 0;
        memset(raw[i], 0, STUDY_MAX_CH * sizeof(uint16_t));
        ok[i] = false;
        if (cfg.sensor[i].role == ROLE_NONE) continue;
        sensor_hub_prepare(i);                       /* trama nueva con el LED actual */
        ok[i] = (sensor_hub_read(i, raw[i], &n) == ESP_OK);
    }
    return ESP_OK;
}
