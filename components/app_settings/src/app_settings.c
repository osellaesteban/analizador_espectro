#include "app_settings.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "settings_priv.h"

static const char *TAG = "SETTINGS";

#define NVS_NS        "espectro"
#define CFG_VERSION   1u

nvs_handle_t      g_nvs = 0;
SemaphoreHandle_t g_nvs_lock = NULL;

static app_cfg_t s_cfg;

/* ------------------------------------------------------------------ */
/* Utilidades                                                         */
/* ------------------------------------------------------------------ */

static int clampi(double v, int lo, int hi)
{
    if (isnan(v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return (int)lround(v);
}

static bool pin_reserved(int p)
{
    /* 6/7 = I2C, 12/13 = USB, 16/17 = UART de consola */
    return p == 6 || p == 7 || p == 12 || p == 13 || p == 16 || p == 17;
}

static const int GAIN_MAX[SENS_COUNT] = { 12, 10 };   /* AS7343, AS7341 */

double app_settings_tint_ms(const sensor_cfg_t *s)
{
    return ((double)s->atime + 1.0) * ((double)s->astep + 1.0) * 2.78e-3;
}

/* ------------------------------------------------------------------ */
/* Valores por defecto y saneo                                        */
/* ------------------------------------------------------------------ */

void app_settings_defaults(app_cfg_t *c)
{
    memset(c, 0, sizeof(*c));

    c->led = (led_cfg_t){ .pin_r = 1, .pin_g = 2, .pin_b = 3, .common_anode = 1,
                          .max_pct = 100, .freq_hz = 20000 };

    c->sensor[SENS_AS7343] = (sensor_cfg_t){ .role = ROLE_T180, .mux = 0, .gain = 5, .atime = 29, .astep = 599 };
    c->sensor[SENS_AS7341] = (sensor_cfg_t){ .role = ROLE_F90,  .mux = 1, .gain = 5, .atime = 29, .astep = 599 };

    c->settle_ms = 300;
    c->avg = 3;
    c->discard = 1;
    c->seq_n = 5;

    static const struct { const char *n; uint8_t r, g, b; } S[5] = {
        { "Oscuro", 0, 0, 0 }, { "R", 100, 0, 0 }, { "G", 0, 100, 0 }, { "B", 0, 0, 100 }, { "Blanco", 100, 100, 100 },
    };
    for (int i = 0; i < SEQ_MAX; i++) {
        if (i < 5) {
            strlcpy(c->seq[i].name, S[i].n, sizeof(c->seq[i].name));
            c->seq[i].r = S[i].r; c->seq[i].g = S[i].g; c->seq[i].b = S[i].b;
        } else {
            snprintf(c->seq[i].name, sizeof(c->seq[i].name), "Paso %d", i + 1);
        }
    }

    uint8_t mac[6] = { 0 };
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(c->ap_ssid, sizeof(c->ap_ssid), "ESPECTRO-%02X%02X", mac[4], mac[5]);
    strlcpy(c->ap_pass, "espectro123", sizeof(c->ap_pass));
    strlcpy(c->hostname, "espectro", sizeof(c->hostname));
}

/* Recorta todo a rango (datos de NVS potencialmente viejos o corruptos). */
static void sanitize(app_cfg_t *c)
{
    app_cfg_t d;
    app_settings_defaults(&d);

    int8_t *pins[3] = { &c->led.pin_r, &c->led.pin_g, &c->led.pin_b };
    const int8_t dp[3] = { d.led.pin_r, d.led.pin_g, d.led.pin_b };
    for (int i = 0; i < 3; i++) {
        int v = clampi(*pins[i], -1, 23);
        *pins[i] = (int8_t)((v >= 0 && pin_reserved(v)) ? dp[i] : v);
    }
    c->led.common_anode = c->led.common_anode ? 1 : 0;
    c->led.max_pct = (uint8_t)clampi(c->led.max_pct, 1, 100);
    c->led.freq_hz = (uint32_t)clampi((double)c->led.freq_hz, 1000, 39000);

    for (int i = 0; i < SENS_COUNT; i++) {
        sensor_cfg_t *s = &c->sensor[i];
        if (s->role > ROLE_F90) s->role = d.sensor[i].role;
        s->mux = (uint8_t)clampi(s->mux, 0, 7);
        s->gain = (uint8_t)clampi(s->gain, 0, GAIN_MAX[i]);
        s->astep = (uint16_t)clampi(s->astep, 0, 65534);
    }
    c->settle_ms = (uint16_t)clampi(c->settle_ms, 0, 5000);
    c->avg = (uint8_t)clampi(c->avg, 1, 16);
    c->discard = (uint8_t)clampi(c->discard, 0, 3);
    c->seq_n = (uint8_t)clampi(c->seq_n, 1, SEQ_MAX);
    for (int i = 0; i < SEQ_MAX; i++) {
        c->seq[i].name[STEP_NAME_LEN - 1] = '\0';
        c->seq[i].r = (uint8_t)clampi(c->seq[i].r, 0, 100);
        c->seq[i].g = (uint8_t)clampi(c->seq[i].g, 0, 100);
        c->seq[i].b = (uint8_t)clampi(c->seq[i].b, 0, 100);
    }
    c->ap_ssid[SSID_LEN - 1] = '\0';
    c->ap_pass[PASS_LEN - 1] = '\0';
    c->hostname[HOSTNAME_LEN - 1] = '\0';
    if (c->ap_ssid[0] == '\0') strlcpy(c->ap_ssid, d.ap_ssid, sizeof(c->ap_ssid));
    if (strlen(c->ap_pass) < 8) strlcpy(c->ap_pass, d.ap_pass, sizeof(c->ap_pass));
    if (c->hostname[0] == '\0') strlcpy(c->hostname, d.hostname, sizeof(c->hostname));
}

/* ------------------------------------------------------------------ */
/* Persistencia                                                       */
/* ------------------------------------------------------------------ */

typedef struct { uint32_t ver; app_cfg_t cfg; } cfg_blob_t;

static esp_err_t save_cfg_locked(const app_cfg_t *c)
{
    cfg_blob_t b = { .ver = CFG_VERSION, .cfg = *c };
    esp_err_t ret = nvs_set_blob(g_nvs, "cfg", &b, sizeof(b));
    if (ret == ESP_OK) ret = nvs_commit(g_nvs);
    if (ret != ESP_OK) ESP_LOGE(TAG, "No se pudo guardar la configuracion: %s", esp_err_to_name(ret));
    return ret;
}

esp_err_t app_settings_init(void)
{
    if (!g_nvs_lock) g_nvs_lock = xSemaphoreCreateMutex();
    if (!g_nvs_lock) return ESP_ERR_NO_MEM;

    esp_err_t ret = nvs_open(NVS_NS, NVS_READWRITE, &g_nvs);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open fallo: %s", esp_err_to_name(ret));
        return ret;
    }

    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    cfg_blob_t b;
    size_t len = sizeof(b);
    ret = nvs_get_blob(g_nvs, "cfg", &b, &len);
    if (ret == ESP_OK && len == sizeof(b) && b.ver == CFG_VERSION) {
        s_cfg = b.cfg;
        sanitize(&s_cfg);
        ESP_LOGI(TAG, "Configuracion cargada de NVS");
    } else {
        app_settings_defaults(&s_cfg);
        ESP_LOGI(TAG, "Configuracion por defecto (%s)", ret == ESP_OK ? "version distinta" : "sin datos");
        save_cfg_locked(&s_cfg);
    }
    xSemaphoreGive(g_nvs_lock);
    return ESP_OK;
}

void app_settings_get(app_cfg_t *out)
{
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(g_nvs_lock);
}

/* ------------------------------------------------------------------ */
/* Aplicar claves JSON                                                */
/* ------------------------------------------------------------------ */

static void reject(cfg_result_t *res, const char *key)
{
    if (res->n_rej < 6) strlcpy(res->rej[res->n_rej++], key, JSON_LITE_MAX_KEY);
}

#define IS_NUM(it) ((it)->type == JL_NUM || (it)->type == JL_BOOL)

static void set_u8(uint8_t *dst, const jl_item_t *it, int lo, int hi, uint32_t flag, cfg_result_t *res)
{
    if (!IS_NUM(it)) return;
    uint8_t v = (uint8_t)clampi(it->num, lo, hi);
    if (*dst != v) { *dst = v; res->changes |= flag; }
}

static void set_u16(uint16_t *dst, const jl_item_t *it, int lo, int hi, uint32_t flag, cfg_result_t *res)
{
    if (!IS_NUM(it)) return;
    uint16_t v = (uint16_t)clampi(it->num, lo, hi);
    if (*dst != v) { *dst = v; res->changes |= flag; }
}

static void set_str(char *dst, size_t cap, const char *v, uint32_t flag, cfg_result_t *res)
{
    if (strncmp(dst, v, cap) != 0) { strlcpy(dst, v, cap); res->changes |= flag; }
}

static int sensor_index(const char *id)
{
    if (strcmp(id, "as7343") == 0) return SENS_AS7343;
    if (strcmp(id, "as7341") == 0) return SENS_AS7341;
    return -1;
}

static void apply_item(app_cfg_t *c, const jl_item_t *it, cfg_result_t *res)
{
    const char *k = it->key;

    /* ---- led.* ---- */
    if (strncmp(k, "led.", 4) == 0) {
        const char *f = k + 4;
        int8_t *pin = NULL;
        if (strcmp(f, "pin_r") == 0) pin = &c->led.pin_r;
        else if (strcmp(f, "pin_g") == 0) pin = &c->led.pin_g;
        else if (strcmp(f, "pin_b") == 0) pin = &c->led.pin_b;
        if (pin) {
            if (!IS_NUM(it)) return;
            int v = clampi(it->num, -1, 23);
            if (v >= 0 && pin_reserved(v)) { reject(res, k); return; }
            if (*pin != v) { *pin = (int8_t)v; res->changes |= CFG_CHG_LED; }
        } else if (strcmp(f, "common_anode") == 0) {
            if (!IS_NUM(it)) return;
            uint8_t v = it->num != 0;
            if (c->led.common_anode != v) { c->led.common_anode = v; res->changes |= CFG_CHG_LED; }
        } else if (strcmp(f, "freq_hz") == 0) {
            if (!IS_NUM(it)) return;
            uint32_t v = (uint32_t)clampi(it->num, 1000, 39000);
            if (c->led.freq_hz != v) { c->led.freq_hz = v; res->changes |= CFG_CHG_LED; }
        } else if (strcmp(f, "max_pct") == 0) {
            set_u8(&c->led.max_pct, it, 1, 100, CFG_CHG_LED, res);
        }
        return;
    }

    /* ---- sensor.<id>.<campo> ---- */
    if (strncmp(k, "sensor.", 7) == 0) {
        const char *dot = strchr(k + 7, '.');
        if (!dot) return;
        char id[8];
        size_t n = (size_t)(dot - (k + 7));
        if (n == 0 || n >= sizeof(id)) return;
        memcpy(id, k + 7, n);
        id[n] = '\0';
        int si = sensor_index(id);
        if (si < 0) return;
        sensor_cfg_t *s = &c->sensor[si];
        const char *f = dot + 1;
        if (strcmp(f, "role") == 0) {
            if (it->type != JL_STR) return;
            uint8_t r;
            if (strcmp(it->str, "none") == 0) r = ROLE_NONE;
            else if (strcmp(it->str, "t180") == 0) r = ROLE_T180;
            else if (strcmp(it->str, "f90") == 0) r = ROLE_F90;
            else return;
            if (s->role != r) { s->role = r; res->changes |= CFG_CHG_SENSOR; }
        } else if (strcmp(f, "mux") == 0)   set_u8(&s->mux, it, 0, 7, CFG_CHG_SENSOR, res);
        else if (strcmp(f, "gain") == 0)    set_u8(&s->gain, it, 0, GAIN_MAX[si], CFG_CHG_SENSOR, res);
        else if (strcmp(f, "atime") == 0)   set_u8(&s->atime, it, 0, 255, CFG_CHG_SENSOR, res);
        else if (strcmp(f, "astep") == 0)   set_u16(&s->astep, it, 0, 65534, CFG_CHG_SENSOR, res);
        return;
    }

    /* ---- meas.* ---- */
    if (strncmp(k, "meas.", 5) == 0) {
        const char *f = k + 5;
        if (strcmp(f, "settle_ms") == 0)    set_u16(&c->settle_ms, it, 0, 5000, CFG_CHG_MEAS, res);
        else if (strcmp(f, "avg") == 0)     set_u8(&c->avg, it, 1, 16, CFG_CHG_MEAS, res);
        else if (strcmp(f, "discard") == 0) set_u8(&c->discard, it, 0, 3, CFG_CHG_MEAS, res);
        return;
    }

    /* ---- seq.n y seq.<i>.<campo> ---- */
    if (strcmp(k, "seq.n") == 0) { set_u8(&c->seq_n, it, 1, SEQ_MAX, CFG_CHG_MEAS, res); return; }
    if (strncmp(k, "seq.", 4) == 0 && k[4] >= '0' && k[4] < '0' + SEQ_MAX && k[5] == '.') {
        seq_step_t *st = &c->seq[k[4] - '0'];
        const char *f = k + 6;
        if (strcmp(f, "name") == 0) {
            if (it->type != JL_STR) return;
            char tmp[STEP_NAME_LEN];
            strlcpy(tmp, it->str, sizeof(tmp));
            set_str(st->name, sizeof(st->name), tmp, CFG_CHG_MEAS, res);
        } else if (strcmp(f, "r") == 0) set_u8(&st->r, it, 0, 100, CFG_CHG_MEAS, res);
        else if (strcmp(f, "g") == 0)   set_u8(&st->g, it, 0, 100, CFG_CHG_MEAS, res);
        else if (strcmp(f, "b") == 0)   set_u8(&st->b, it, 0, 100, CFG_CHG_MEAS, res);
        return;
    }

    /* ---- ap.* / net.* ---- */
    if (strcmp(k, "ap.ssid") == 0) {
        if (it->type != JL_STR || it->str[0] == '\0' || strlen(it->str) > 32) return;
        set_str(c->ap_ssid, sizeof(c->ap_ssid), it->str, CFG_CHG_AP, res);
    } else if (strcmp(k, "ap.pass") == 0) {
        if (it->type != JL_STR || strlen(it->str) < 8) return;     /* WPA2: minimo 8 */
        set_str(c->ap_pass, sizeof(c->ap_pass), it->str, CFG_CHG_AP, res);
    } else if (strcmp(k, "net.hostname") == 0) {
        if (it->type != JL_STR) return;
        char h[HOSTNAME_LEN];
        size_t n = 0;
        for (const char *p = it->str; *p && n < sizeof(h) - 1; p++) {
            char ch = (char)tolower((unsigned char)*p);
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-') h[n++] = ch;
        }
        h[n] = '\0';
        if (n == 0) return;
        set_str(c->hostname, sizeof(c->hostname), h, CFG_CHG_HOST, res);
    }
}

esp_err_t app_settings_apply_json(const jl_obj_t *j, cfg_result_t *res)
{
    if (!j || !res) return ESP_ERR_INVALID_ARG;
    memset(res, 0, sizeof(*res));

    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    app_cfg_t n = s_cfg;
    for (size_t i = 0; i < j->count; i++) apply_item(&n, &j->items[i], res);

    esp_err_t ret = ESP_OK;
    if (res->changes) {
        sanitize(&n);
        ret = save_cfg_locked(&n);
        s_cfg = n;
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

esp_err_t app_settings_reset(cfg_result_t *res)
{
    if (res) memset(res, 0, sizeof(*res));
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    app_settings_defaults(&s_cfg);
    esp_err_t ret = save_cfg_locked(&s_cfg);
    xSemaphoreGive(g_nvs_lock);
    if (res) res->changes = CFG_CHG_LED | CFG_CHG_SENSOR | CFG_CHG_MEAS | CFG_CHG_AP | CFG_CHG_HOST;
    return ret;
}

/* ------------------------------------------------------------------ */
/* Hash del fondo                                                     */
/* ------------------------------------------------------------------ */

static uint32_t fnv(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n--) { h ^= *b++; h *= 16777619u; }
    return h;
}

uint32_t app_settings_blank_hash(const app_cfg_t *c)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < SENS_COUNT; i++) {
        const sensor_cfg_t *s = &c->sensor[i];
        uint8_t b[6] = { s->role, s->mux, s->gain, s->atime, (uint8_t)(s->astep & 0xFF), (uint8_t)(s->astep >> 8) };
        h = fnv(h, b, sizeof(b));
    }
    uint8_t m[5] = { (uint8_t)(c->settle_ms & 0xFF), (uint8_t)(c->settle_ms >> 8), c->avg, c->discard, c->seq_n };
    h = fnv(h, m, sizeof(m));
    for (int i = 0; i < c->seq_n && i < SEQ_MAX; i++) {
        h = fnv(h, c->seq[i].name, strnlen(c->seq[i].name, STEP_NAME_LEN));
        uint8_t rgb[3] = { c->seq[i].r, c->seq[i].g, c->seq[i].b };
        h = fnv(h, rgb, sizeof(rgb));
    }
    return h;
}

/* ------------------------------------------------------------------ */
/* JSON de salida                                                     */
/* ------------------------------------------------------------------ */

void app_settings_write_json(const app_cfg_t *c, jw_t *w, const char *const *extra, int n_extra)
{
    static const char *ROLE[3] = { "none", "t180", "f90" };
    static const char *SID[SENS_COUNT] = { "as7343", "as7341" };
    static const char *STY[SENS_COUNT] = { "AS7343", "AS7341" };
    char key[48];

    jw_obj_begin(w);
    jw_kv_num(w, "led.pin_r", c->led.pin_r);
    jw_kv_num(w, "led.pin_g", c->led.pin_g);
    jw_kv_num(w, "led.pin_b", c->led.pin_b);
    jw_kv_num(w, "led.common_anode", c->led.common_anode);
    jw_kv_num(w, "led.freq_hz", c->led.freq_hz);
    jw_kv_num(w, "led.max_pct", c->led.max_pct);

    for (int pass = 0; pass < 5; pass++) {          /* orden: as7341 primero, como en la API */
        for (int k = 0; k < SENS_COUNT; k++) {
            int si = (k == 0) ? SENS_AS7341 : SENS_AS7343;
            const sensor_cfg_t *s = &c->sensor[si];
            const char *fld[5] = { "role", "mux", "gain", "atime", "astep" };
            snprintf(key, sizeof(key), "sensor.%s.%s", SID[si], fld[pass]);
            if (pass == 0) jw_kv_str(w, key, ROLE[s->role > ROLE_F90 ? 0 : s->role]);
            else if (pass == 1) jw_kv_num(w, key, s->mux);
            else if (pass == 2) jw_kv_num(w, key, s->gain);
            else if (pass == 3) jw_kv_num(w, key, s->atime);
            else jw_kv_num(w, key, s->astep);
        }
    }

    jw_kv_num(w, "meas.settle_ms", c->settle_ms);
    jw_kv_num(w, "meas.avg", c->avg);
    jw_kv_num(w, "meas.discard", c->discard);
    jw_kv_num(w, "seq.n", c->seq_n);
    for (int i = 0; i < SEQ_MAX; i++) {
        snprintf(key, sizeof(key), "seq.%d.name", i); jw_kv_str(w, key, c->seq[i].name);
        snprintf(key, sizeof(key), "seq.%d.r", i);    jw_kv_num(w, key, c->seq[i].r);
        snprintf(key, sizeof(key), "seq.%d.g", i);    jw_kv_num(w, key, c->seq[i].g);
        snprintf(key, sizeof(key), "seq.%d.b", i);    jw_kv_num(w, key, c->seq[i].b);
    }
    jw_kv_str(w, "ap.ssid", c->ap_ssid);
    jw_kv_str(w, "ap.pass", c->ap_pass);
    jw_kv_str(w, "net.hostname", c->hostname);

    jw_key(w, "warnings");
    jw_arr_begin(w);
    for (int i = 0; i < SENS_COUNT; i++) {
        double t = app_settings_tint_ms(&c->sensor[i]);
        if ((double)c->led.freq_hz * t / 1000.0 < 100.0) {
            char m[96];
            snprintf(m, sizeof(m), "PWM: f·tint < 100 en %s (rizado > 1 %%)", STY[i]);
            jw_str(w, m);
        }
    }
    const int8_t pins[3] = { c->led.pin_r, c->led.pin_g, c->led.pin_b };
    bool dup = false;
    for (int a = 0; a < 3; a++)
        for (int b = a + 1; b < 3; b++)
            if (pins[a] >= 0 && pins[a] == pins[b]) dup = true;
    if (dup) jw_str(w, "Hay pines de LED repetidos");
    for (int i = 0; i < n_extra; i++) jw_str(w, extra[i]);
    jw_arr_end(w);
    jw_obj_end(w);
}

/* ------------------------------------------------------------------ */
/* Redes Wi-Fi guardadas                                              */
/* ------------------------------------------------------------------ */

typedef struct { uint8_t n; saved_net_t nets[NET_MAX]; } nets_blob_t;

static void nets_load_locked(nets_blob_t *b)
{
    size_t len = sizeof(*b);
    memset(b, 0, sizeof(*b));
    if (nvs_get_blob(g_nvs, "nets", b, &len) != ESP_OK || len != sizeof(*b) || b->n > NET_MAX) {
        memset(b, 0, sizeof(*b));
    }
}

static esp_err_t nets_save_locked(const nets_blob_t *b)
{
    esp_err_t ret = nvs_set_blob(g_nvs, "nets", b, sizeof(*b));
    if (ret == ESP_OK) ret = nvs_commit(g_nvs);
    return ret;
}

int app_settings_nets_get(saved_net_t out[NET_MAX])
{
    nets_blob_t b;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    nets_load_locked(&b);
    xSemaphoreGive(g_nvs_lock);
    memcpy(out, b.nets, sizeof(b.nets));
    return b.n;
}

esp_err_t app_settings_net_add(const char *ssid, const char *pass)
{
    if (!ssid || !ssid[0] || strlen(ssid) >= SSID_LEN) return ESP_ERR_INVALID_ARG;
    if (!pass) pass = "";
    if (strlen(pass) >= PASS_LEN) return ESP_ERR_INVALID_ARG;

    nets_blob_t b;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    nets_load_locked(&b);
    int idx = -1;
    for (int i = 0; i < b.n; i++) if (strcmp(b.nets[i].ssid, ssid) == 0) { idx = i; break; }
    esp_err_t ret = ESP_OK;
    if (idx < 0) {
        if (b.n >= NET_MAX) ret = ESP_ERR_NO_MEM;
        else {
            idx = b.n++;
            memset(&b.nets[idx], 0, sizeof(b.nets[idx]));
            strlcpy(b.nets[idx].ssid, ssid, sizeof(b.nets[idx].ssid));
        }
    }
    if (ret == ESP_OK) {
        strlcpy(b.nets[idx].pass, pass, sizeof(b.nets[idx].pass));
        ret = nets_save_locked(&b);
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

esp_err_t app_settings_net_delete(const char *ssid)
{
    if (!ssid) return ESP_ERR_INVALID_ARG;
    nets_blob_t b;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    nets_load_locked(&b);
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    for (int i = 0; i < b.n; i++) {
        if (strcmp(b.nets[i].ssid, ssid) == 0) {
            memmove(&b.nets[i], &b.nets[i + 1], (size_t)(b.n - i - 1) * sizeof(b.nets[0]));
            memset(&b.nets[b.n - 1], 0, sizeof(b.nets[0]));
            b.n--;
            ret = nets_save_locked(&b);
            break;
        }
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}

esp_err_t app_settings_net_set_last(const char *ssid)
{
    if (!ssid) return ESP_ERR_INVALID_ARG;
    nets_blob_t b;
    xSemaphoreTake(g_nvs_lock, portMAX_DELAY);
    nets_load_locked(&b);
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    bool found = false;
    for (int i = 0; i < b.n; i++) if (strcmp(b.nets[i].ssid, ssid) == 0) found = true;
    if (found) {
        bool changed = false;
        for (int i = 0; i < b.n; i++) {
            bool v = strcmp(b.nets[i].ssid, ssid) == 0;
            if (b.nets[i].last != v) { b.nets[i].last = v; changed = true; }
        }
        ret = changed ? nets_save_locked(&b) : ESP_OK;
    }
    xSemaphoreGive(g_nvs_lock);
    return ret;
}
