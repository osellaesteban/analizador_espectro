#include "calib_sensor.h"
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_settings.h"
#include "calib_store.h"
#include "led_ctrl.h"
#include "sensor_hub.h"
#include "study_engine.h"

static const char *TAG = "CAL_SENSOR";

_Static_assert(sizeof(cal_point_t) == 32, "cal_point_t debe medir 32 bytes");
_Static_assert(sizeof(cal_hdr_t) == 32, "cal_hdr_t debe medir 32 bytes");

#define MAGIC      0x43534E31u      /* "CSN1" */
#define SAT_LEVEL  65000u

/* La sesion es un unico bloque: cabecera + puntos, listo para volcar a flash. */
typedef struct {
    cal_hdr_t   h;
    cal_point_t pt[];
} sess_t;

static SemaphoreHandle_t s_mu;
static sess_t           *s_s;
static uint32_t          s_cap;

static void lock(void)
{
    if (!s_mu) s_mu = xSemaphoreCreateMutex();
    xSemaphoreTake(s_mu, portMAX_DELAY);
}
static void unlock(void) { xSemaphoreGive(s_mu); }

static uint32_t expected_points(const cal_hdr_t *h)
{
    uint32_t n = (h->step_nm ? (uint32_t)(h->end_nm - h->start_nm) / h->step_nm + 1u : 1u);
    uint32_t ns = (h->sensor_mask & 1u) + ((h->sensor_mask >> 1) & 1u);
    return (n + 1u) * ns;                    /* +1: punto oscuro de cada sensor */
}

static void snapshot_cfg(cal_hdr_t *h)
{
    app_cfg_t c;
    app_settings_get(&c);
    for (int i = 0; i < SENS_COUNT; i++) {
        h->cfg[i].gain = c.sensor[i].gain;
        h->cfg[i].atime = c.sensor[i].atime;
        h->cfg[i].astep = c.sensor[i].astep;
    }
}

static bool cfg_same(const cal_hdr_t *h)
{
    app_cfg_t c;
    app_settings_get(&c);
    for (int i = 0; i < SENS_COUNT; i++) {
        if (!((h->sensor_mask >> i) & 1u)) continue;
        if (h->cfg[i].gain != c.sensor[i].gain || h->cfg[i].atime != c.sensor[i].atime ||
            h->cfg[i].astep != c.sensor[i].astep) return false;
    }
    return true;
}

bool calsens_active(void) { return s_s != NULL; }

void calsens_end(void)
{
    lock();
    free(s_s);
    s_s = NULL;
    s_cap = 0;
    unlock();
}

bool calsens_saved_info(cal_hdr_t *out)
{
    cal_hdr_t h;
    size_t len = 0;
    if (calib_store_size(CAL_REG_SENSOR_RAW, &len) != ESP_OK || len < sizeof(h)) return false;
    if (calib_store_read_at(CAL_REG_SENSOR_RAW, 0, &h, sizeof(h)) != ESP_OK || h.magic != MAGIC) return false;
    if (sizeof(h) + (size_t)h.count * sizeof(cal_point_t) > len) return false;
    if (out) *out = h;
    return true;
}

esp_err_t calsens_start(const calsens_params_t *p, bool resume)
{
    if (study_engine_busy()) return ESP_ERR_INVALID_STATE;

    cal_hdr_t h;
    memset(&h, 0, sizeof(h));
    uint32_t cap;
    sess_t *ns = NULL;

    if (resume) {
        if (!calsens_saved_info(&h)) return ESP_ERR_NOT_FOUND;
        if (!cfg_same(&h)) return CAL_ERR_CFG_CHANGED;
        cap = expected_points(&h) + 16;
        if (cap < h.count + 16) cap = h.count + 16;
        if (cap > CAL_MAX_POINTS) cap = CAL_MAX_POINTS;
        if (h.count > cap) return ESP_ERR_INVALID_SIZE;
        ns = malloc(sizeof(sess_t) + (size_t)cap * sizeof(cal_point_t));
        if (!ns) return ESP_ERR_NO_MEM;
        ns->h = h;
        esp_err_t r = calib_store_read_at(CAL_REG_SENSOR_RAW, sizeof(cal_hdr_t), ns->pt,
                                          (size_t)h.count * sizeof(cal_point_t));
        if (r != ESP_OK) { free(ns); return r; }
    } else {
        if (!p) return ESP_ERR_INVALID_ARG;
        if (p->start_nm < CAL_NM_MIN || p->end_nm > CAL_NM_MAX || p->end_nm < p->start_nm ||
            p->step_nm < 1 || p->step_nm > 200 || (p->sensor_mask & 3u) == 0 ||
            p->avg < 1 || p->avg > 16) return ESP_ERR_INVALID_ARG;
        h.magic = MAGIC;
        h.start_nm = p->start_nm; h.end_nm = p->end_nm; h.step_nm = p->step_nm;
        h.sensor_mask = p->sensor_mask & 3u; h.avg = p->avg; h.ts = p->ts; h.count = 0;
        snapshot_cfg(&h);
        cap = expected_points(&h) + 16;
        if (cap > CAL_MAX_POINTS) return ESP_ERR_INVALID_SIZE;     /* demasiados puntos */
        ns = malloc(sizeof(sess_t) + (size_t)cap * sizeof(cal_point_t));
        if (!ns) return ESP_ERR_NO_MEM;
        ns->h = h;
    }

    led_ctrl_off();                           /* la unica luz es la del monocromador */

    lock();
    free(s_s);
    s_s = ns;
    s_cap = cap;
    unlock();
    ESP_LOGI(TAG, "Sesion: %u-%u nm paso %u, mascara %u, %u punto(s) previos",
             h.start_nm, h.end_nm, h.step_nm, h.sensor_mask, (unsigned)h.count);
    return ESP_OK;
}

/* Descarta `discard` lecturas y promedia `avg`. */
static esp_err_t acquire(int sensor, uint8_t discard, uint8_t avg, uint16_t out[STUDY_MAX_CH], bool *sat)
{
    uint16_t v[STUDY_MAX_CH];
    uint8_t n = 0;
    uint32_t acc[STUDY_MAX_CH] = { 0 };

    esp_err_t ret = sensor_hub_prepare(sensor);
    if (ret != ESP_OK) return ret;
    *sat = false;
    for (int i = 0; i < discard + avg; i++) {
        ret = sensor_hub_read(sensor, v, &n);
        if (ret != ESP_OK) {                          /* un reintento */
            sensor_hub_prepare(sensor);
            ret = sensor_hub_read(sensor, v, &n);
            if (ret != ESP_OK) return ret;
        }
        if (i >= discard) {
            for (int c = 0; c < STUDY_MAX_CH; c++) {
                acc[c] += v[c];
                if (v[c] >= SAT_LEVEL) *sat = true;
            }
        }
    }
    for (int c = 0; c < STUDY_MAX_CH; c++) out[c] = (uint16_t)((acc[c] + avg / 2u) / avg);
    return ESP_OK;
}

static int find_point(int sensor, bool dark, uint16_t nm)
{
    for (uint32_t i = 0; i < s_s->h.count; i++) {
        const cal_point_t *p = &s_s->pt[i];
        if (p->sensor == sensor && ((p->flags & CALP_DARK) != 0) == dark && (dark || p->nm == nm)) return (int)i;
    }
    return -1;
}

esp_err_t calsens_capture(int sensor, bool dark, uint16_t nm, cal_point_t *out)
{
    if (sensor < 0 || sensor >= SENS_COUNT) return ESP_ERR_INVALID_ARG;
    if (!dark && (nm < CAL_NM_MIN || nm > CAL_NM_MAX)) return ESP_ERR_INVALID_ARG;
    if (study_engine_busy()) return ESP_ERR_INVALID_STATE;

    lock();
    if (!s_s) { unlock(); return ESP_ERR_NOT_FOUND; }
    if (!((s_s->h.sensor_mask >> sensor) & 1u)) { unlock(); return ESP_ERR_INVALID_ARG; }
    if (!cfg_same(&s_s->h)) { unlock(); return CAL_ERR_CFG_CHANGED; }
    uint8_t avg = s_s->h.avg;
    unlock();

    app_cfg_t c;
    app_settings_get(&c);
    cal_point_t pt;
    memset(&pt, 0, sizeof(pt));
    pt.nm = dark ? 0 : nm;
    pt.sensor = (uint8_t)sensor;
    bool sat = false;
    esp_err_t r = acquire(sensor, c.discard ? c.discard : 1, avg, pt.v, &sat);   /* sin lock: tarda */
    if (r != ESP_OK) return r;
    pt.flags = (dark ? CALP_DARK : 0) | (sat ? CALP_SAT : 0);
    if (sensor == SENS_AS7341) memset(&pt.v[10], 0, 4 * sizeof(uint16_t));

    lock();
    if (!s_s) { unlock(); return ESP_ERR_NOT_FOUND; }              /* se cerro mientras media */
    int i = find_point(sensor, dark, nm);
    if (i < 0) {
        if (s_s->h.count >= s_cap) { unlock(); return ESP_ERR_NO_MEM; }
        i = (int)s_s->h.count++;
    }
    s_s->pt[i] = pt;
    unlock();
    if (out) *out = pt;
    return ESP_OK;
}

esp_err_t calsens_remove(int sensor, bool dark, uint16_t nm)
{
    lock();
    esp_err_t r = ESP_ERR_NOT_FOUND;
    if (s_s) {
        int i = find_point(sensor, dark, nm);
        if (i >= 0) {
            s_s->pt[i] = s_s->pt[--s_s->h.count];
            r = ESP_OK;
        }
    }
    unlock();
    return r;
}

esp_err_t calsens_save(void)
{
    lock();
    if (!s_s) { unlock(); return ESP_ERR_NOT_FOUND; }
    uint32_t count = s_s->h.count;
    size_t len = sizeof(cal_hdr_t) + (size_t)count * sizeof(cal_point_t);
    esp_err_t r = calib_store_write(CAL_REG_SENSOR_RAW, s_s, len);
    unlock();
    if (r == ESP_OK) ESP_LOGI(TAG, "Tabla guardada: %u puntos (%u B)", (unsigned)count, (unsigned)len);
    else ESP_LOGE(TAG, "No se pudo guardar la tabla: %s", esp_err_to_name(r));
    return r;
}

cal_src_t calsens_source(void)
{
    if (s_s) return CAL_SRC_RAM;
    return calsens_saved_info(NULL) ? CAL_SRC_FLASH : CAL_SRC_NONE;
}

esp_err_t calsens_get_header(cal_hdr_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    lock();
    if (s_s) { *out = s_s->h; unlock(); return ESP_OK; }
    unlock();
    return calsens_saved_info(out) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t calsens_get_point(uint32_t i, cal_point_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    lock();
    if (s_s) {
        esp_err_t r = ESP_ERR_INVALID_ARG;
        if (i < s_s->h.count) { *out = s_s->pt[i]; r = ESP_OK; }
        unlock();
        return r;
    }
    unlock();
    /* Sin verificar el CRC en cada punto (seria O(n^2)): quien itera ya lo verifico con calsens_source(). */
    cal_hdr_t h;
    if (calib_store_read_at(CAL_REG_SENSOR_RAW, 0, &h, sizeof(h)) != ESP_OK || h.magic != MAGIC ||
        i >= h.count || h.count > CAL_MAX_POINTS) return ESP_ERR_INVALID_ARG;
    return calib_store_read_at(CAL_REG_SENSOR_RAW, sizeof(cal_hdr_t) + (size_t)i * sizeof(cal_point_t),
                               out, sizeof(*out));
}
