#include "meas_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static portMUX_TYPE s_spin = portMUX_INITIALIZER_UNLOCKED;
static meas_meta_t  s_meta;
static meas_row_t  *s_rows;
static bool         s_valid;

static const char *const CH7343[14] = { "F1","F2","FZ","F3","F4","F5","FY","FXL","F6","F7","F8","NIR","CLR1","CLR2" };
static const char *const CH7341[10] = { "F1","F2","F3","F4","F5","F6","F7","F8","CLR","NIR" };
static const char CNAME[3] = { 'R', 'G', 'B' };

int meas_plan_build(int step, uint8_t *col, uint8_t *pwm)
{
    int n = 0;
    for (int c = 0; c < 3; c++) {
        int p = 0;
        for (;;) {
            col[n] = (uint8_t)c; pwm[n] = (uint8_t)p; n++;
            if (p >= 100) break;
            p += step;
            if (p > 100) p = 100;
        }
    }
    return n;
}

bool meas_log_row(uint32_t i, meas_row_t *out)
{
    bool ok = false;
    portENTER_CRITICAL(&s_spin);
    if (s_valid && s_rows && i < s_meta.count) { *out = s_rows[i]; ok = true; }
    portEXIT_CRITICAL(&s_spin);
    return ok;
}

esp_err_t meas_log_begin(const meas_meta_t *m)
{
    if (!m) return ESP_ERR_INVALID_ARG;
    meas_row_t *rows = calloc(MEAS_MAX_ROWS, sizeof(*rows));
    if (!rows) return ESP_ERR_NO_MEM;

    portENTER_CRITICAL(&s_spin);
    meas_row_t *old = s_rows;
    s_rows = rows;
    s_meta = *m;
    s_meta.count = 0;
    s_valid = true;
    portEXIT_CRITICAL(&s_spin);
    free(old);
    return ESP_OK;
}

esp_err_t meas_log_add(const meas_row_t *r)
{
    esp_err_t ret = ESP_OK;
    portENTER_CRITICAL(&s_spin);
    if (!s_valid || !s_rows) ret = ESP_ERR_INVALID_STATE;
    else if (s_meta.count >= MEAS_MAX_ROWS) ret = ESP_ERR_NO_MEM;
    else s_rows[s_meta.count++] = *r;
    portEXIT_CRITICAL(&s_spin);
    return ret;
}

bool meas_log_meta(meas_meta_t *out)
{
    bool v;
    portENTER_CRITICAL(&s_spin);
    v = s_valid;
    if (v && out) *out = s_meta;
    portEXIT_CRITICAL(&s_spin);
    return v;
}

static double gain_x(uint8_t g) { return g == 0 ? 0.5 : (double)(1u << (g - 1)); }

int meas_log_format_header(const meas_meta_t *m, char *buf, size_t cap)
{
    int n = snprintf(buf, cap, "# analizador_espectro: barrido de LEDs | paso=%u%% promedios=%u asentamiento=%ums\n",
                     m->step_pct, m->avg, m->settle_ms);
    for (int s = 0; s < SENS_COUNT && (size_t)n < cap; s++) {
        if (!m->used[s]) continue;
        n += snprintf(buf + n, cap - (size_t)n, "# %s: ganancia=%u (x%g) ATIME=%u ASTEP=%u tint=%.2f ms | canales: ",
                      s == SENS_AS7343 ? "AS7343" : "AS7341", m->cfg[s].gain, gain_x(m->cfg[s].gain),
                      m->cfg[s].atime, m->cfg[s].astep, app_settings_tint_ms(&m->cfg[s]));
        int nc = study_channels(s);
        for (int c = 0; c < nc && (size_t)n < cap; c++)
            n += snprintf(buf + n, cap - (size_t)n, "%s%s", c ? "," : "", s == SENS_AS7343 ? CH7343[c] : CH7341[c]);
        if ((size_t)n < cap) n += snprintf(buf + n, cap - (size_t)n, " (en las columnas ch01..)\n");
    }
    if ((size_t)n < cap)
        n += snprintf(buf + n, cap - (size_t)n,
                      "sensor,color,pwm_r,pwm_g,pwm_b,ganancia,ganancia_x,atime,astep,tint_ms,promedios,saturado,"
                      "ch01,ch02,ch03,ch04,ch05,ch06,ch07,ch08,ch09,ch10,ch11,ch12,ch13,ch14\n");
    return n;
}

int meas_log_format_row(const meas_meta_t *m, const meas_row_t *r, char *buf, size_t cap)
{
    const sensor_cfg_t *c = &m->cfg[r->sensor < SENS_COUNT ? r->sensor : 0];
    int n = snprintf(buf, cap, "%s,%c,%u,%u,%u,%u,%g,%u,%u,%.2f,%u,%u",
                     r->sensor == SENS_AS7343 ? "AS7343" : "AS7341", CNAME[r->color % 3],
                     r->pwm[0], r->pwm[1], r->pwm[2], c->gain, gain_x(c->gain), c->atime, c->astep,
                     app_settings_tint_ms(c), m->avg, r->flags & 1u);
    int nc = study_channels(r->sensor);
    for (int i = 0; i < STUDY_MAX_CH && (size_t)n < cap; i++) {
        if (i < nc) n += snprintf(buf + n, cap - (size_t)n, ",%u", r->v[i]);
        else        n += snprintf(buf + n, cap - (size_t)n, ",");
    }
    if ((size_t)n < cap) n += snprintf(buf + n, cap - (size_t)n, "\n");
    return n;
}

esp_err_t meas_log_csv(meas_out_fn out, void *ctx)
{
    meas_meta_t m;
    if (!meas_log_meta(&m)) return ESP_ERR_NOT_FOUND;

    char buf[1100];
    int n = meas_log_format_header(&m, buf, sizeof(buf));
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    if (out(ctx, buf, (size_t)n)) return ESP_OK;

    for (uint32_t i = 0; i < m.count; i++) {
        meas_row_t row;
        bool ok = false;
        portENTER_CRITICAL(&s_spin);
        if (s_valid && s_rows && i < s_meta.count) { row = s_rows[i]; ok = true; }
        portEXIT_CRITICAL(&s_spin);
        if (!ok) break;
        n = meas_log_format_row(&m, &row, buf, sizeof(buf));
        if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
        if (out(ctx, buf, (size_t)n)) break;
    }
    return ESP_OK;
}
