#include "meas_run.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_settings.h"
#include "led_ctrl.h"
#include "meas_log.h"
#include "sensor_hub.h"
#include "study_engine.h"

static const char *TAG = "MEAS_RUN";

#define NOTE_NEXT    0x1u
#define NOTE_BACK    0x2u
#define NOTE_CANCEL  0x4u

typedef struct { uint8_t mode, step, avg; int8_t which; uint16_t settle; } job_t;

static portMUX_TYPE       s_spin = portMUX_INITIALIZER_UNLOCKED;
static meas_run_status_t  s_st;
static TaskHandle_t       s_task;
static volatile bool      s_cancel;

static const char *sname(int s) { return s == SENS_AS7343 ? "AS7343" : "AS7341"; }

static void set_status(mr_state_t st, int sensor, int i, int total, int color, const uint8_t pwm[3], const char *msg)
{
    portENTER_CRITICAL(&s_spin);
    s_st.state = st;
    s_st.sensor = (int8_t)sensor;
    s_st.i = (uint16_t)i;
    s_st.total = (uint16_t)total;
    s_st.color = (uint8_t)color;
    if (pwm) memcpy(s_st.pwm, pwm, 3);
    if (msg) { strncpy(s_st.msg, msg, sizeof(s_st.msg) - 1); s_st.msg[sizeof(s_st.msg) - 1] = '\0'; }
    portEXIT_CRITICAL(&s_spin);
}

static void set_rows(uint32_t n) { portENTER_CRITICAL(&s_spin); s_st.rows = n; portEXIT_CRITICAL(&s_spin); }

/* Promedia 'avg' lecturas (descarta una). */
static esp_err_t read_avg(int sensor, int avg, uint16_t out[STUDY_MAX_CH], bool *sat)
{
    uint32_t acc[STUDY_MAX_CH] = { 0 };
    uint16_t raw[STUDY_MAX_CH];
    uint8_t n = 0;
    bool s = false;
    esp_err_t r = sensor_hub_prepare(sensor);
    if (r != ESP_OK) return r;
    r = sensor_hub_read(sensor, raw, &n);
    if (r != ESP_OK) return r;
    for (int k = 0; k < avg; k++) {
        r = sensor_hub_read(sensor, raw, &n);
        if (r != ESP_OK) return r;
        for (int i = 0; i < n; i++) { acc[i] += raw[i]; if (raw[i] >= 65000) s = true; }
    }
    memset(out, 0, STUDY_MAX_CH * sizeof(uint16_t));
    for (int i = 0; i < study_channels(sensor); i++) out[i] = (uint16_t)(acc[i] / (uint32_t)avg);
    if (sat) *sat = s;
    return ESP_OK;
}

static uint32_t wait_note(void)
{
    uint32_t v = 0;
    xTaskNotifyWait(0, UINT32_MAX, &v, portMAX_DELAY);
    return v;
}

static void finish(mr_state_t st, const char *msg)
{
    led_ctrl_off();
    set_status(st, -1, 0, 0, 0, NULL, msg);
    s_task = NULL;
    vTaskDelete(NULL);
}

static void run_task(void *arg)
{
    job_t j = *(job_t *)arg;
    free(arg);
    static uint8_t col[MEAS_PLAN_MAX], pwm[MEAS_PLAN_MAX];
    int total = meas_plan_build(j.step, col, pwm);
    char msg[80];

    if (j.mode == MR_MODE_PROBE) {
        int i = 0;
        while (i < total) {
            uint8_t v[3] = { 0, 0, 0 };
            v[col[i]] = pwm[i];
            led_ctrl_set_raw(v[0], v[1], v[2]);
            snprintf(msg, sizeof(msg), "Paso %d/%d: capturar con la sonda", i + 1, total);
            set_status(MR_WAIT_STEP, -1, i + 1, total, col[i], v, msg);
            uint32_t n = wait_note();
            if (n & NOTE_CANCEL) finish(MR_CANCELLED, "Cancelado");
            if (n & NOTE_BACK) { if (i > 0) i--; }
            else i++;
        }
        finish(MR_DONE, "Secuencia completa");
    }

    /* ---- MODE_LED ---- */
    app_cfg_t cfg;
    app_settings_get(&cfg);
    meas_meta_t m;
    memset(&m, 0, sizeof(m));
    m.step_pct = j.step; m.avg = j.avg; m.settle_ms = j.settle;
    m.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    int order[SENS_COUNT], ns = 0;
    for (int s = 0; s < SENS_COUNT; s++) {
        if (j.which >= 0 && s != j.which) continue;
        sensor_info_t si;
        sensor_hub_info(s, &si);
        if (!si.ok) continue;
        order[ns++] = s;
        m.used[s] = true;
        m.cfg[s] = cfg.sensor[s];
    }
    if (!ns) finish(MR_ERROR, "Ningun sensor responde");
    if ((long)total * ns > MEAS_MAX_ROWS) finish(MR_ERROR, "Demasiadas filas: usar un paso mayor");
    if (meas_log_begin(&m) != ESP_OK) finish(MR_ERROR, "Sin memoria para el registro");
    set_rows(0);

    for (int q = 0; q < ns; q++) {
        int s = order[q];
        static const uint8_t zero[3] = { 0, 0, 0 };
        snprintf(msg, sizeof(msg), "Poner el slider en %s y continuar", sname(s));
        set_status(MR_WAIT_SLIDER, s, 0, total, 0, zero, msg);
        uint32_t n = wait_note();
        if (n & NOTE_CANCEL) finish(MR_CANCELLED, "Cancelado");
        s_cancel = false;

        for (int i = 0; i < total; i++) {
            if (s_cancel) finish(MR_CANCELLED, "Cancelado");
            uint8_t v[3] = { 0, 0, 0 };
            v[col[i]] = pwm[i];
            snprintf(msg, sizeof(msg), "Midiendo %s", sname(s));
            set_status(MR_RUNNING, s, i + 1, total, col[i], v, msg);
            led_ctrl_set_raw(v[0], v[1], v[2]);
            vTaskDelay(pdMS_TO_TICKS(j.settle));

            meas_row_t row;
            memset(&row, 0, sizeof(row));
            row.sensor = (uint8_t)s; row.color = col[i];
            memcpy(row.pwm, v, 3);
            bool sat = false;
            esp_err_t r = read_avg(s, j.avg, row.v, &sat);
            if (r != ESP_OK) {
                snprintf(msg, sizeof(msg), "Error de lectura en %s: %s", sname(s), esp_err_to_name(r));
                finish(MR_ERROR, msg);
            }
            row.flags = sat ? 1u : 0u;
            meas_log_add(&row);
            meas_meta_t cur;
            if (meas_log_meta(&cur)) set_rows(cur.count);
        }
        led_ctrl_off();
    }
    finish(MR_DONE, "Barrido completo");
}

esp_err_t meas_run_start(mr_mode_t mode, int step_pct, int which, int avg, int settle_ms)
{
    if (step_pct < 1 || step_pct > 50 || avg < 1 || avg > 32 || settle_ms < 0 || settle_ms > 5000 || which < -1 || which >= SENS_COUNT)
        return ESP_ERR_INVALID_ARG;
    if (s_task || study_engine_busy()) return ESP_ERR_INVALID_STATE;

    job_t *j = malloc(sizeof(*j));
    if (!j) return ESP_ERR_NO_MEM;
    j->mode = (uint8_t)mode; j->step = (uint8_t)step_pct; j->avg = (uint8_t)avg; j->which = (int8_t)which; j->settle = (uint16_t)settle_ms;

    portENTER_CRITICAL(&s_spin);
    memset(&s_st, 0, sizeof(s_st));
    s_st.mode = (uint8_t)mode;
    s_st.step_pct = (uint8_t)step_pct;
    s_st.sensor = -1;
    s_st.state = MR_RUNNING;
    strncpy(s_st.msg, "Iniciando", sizeof(s_st.msg) - 1);
    portEXIT_CRITICAL(&s_spin);
    s_cancel = false;

    if (xTaskCreate(run_task, "meas_run", 6144, j, 3, &s_task) != pdPASS) {
        free(j);
        s_task = NULL;
        set_status(MR_ERROR, -1, 0, 0, 0, NULL, "No se pudo crear la tarea");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Corrida iniciada (modo %d, paso %d %%)", mode, step_pct);
    return ESP_OK;
}

static esp_err_t notify(uint32_t bits)
{
    if (!s_task) return ESP_ERR_INVALID_STATE;
    xTaskNotify(s_task, bits, eSetBits);
    return ESP_OK;
}

esp_err_t meas_run_next(void)   { return notify(NOTE_NEXT); }
esp_err_t meas_run_back(void)   { return notify(NOTE_BACK); }
esp_err_t meas_run_cancel(void) { s_cancel = true; return notify(NOTE_CANCEL); }

void meas_run_status(meas_run_status_t *out)
{
    portENTER_CRITICAL(&s_spin);
    *out = s_st;
    portEXIT_CRITICAL(&s_spin);
}

bool meas_run_busy(void) { return s_task != NULL; }
