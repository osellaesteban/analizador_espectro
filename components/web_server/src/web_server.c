#include "web_server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_settings.h"
#include "calib_led.h"
#include "calib_sensor.h"
#include "calib_store.h"
#include "json_lite.h"
#include "led_ctrl.h"
#include "meas_log.h"
#include "meas_run.h"
#include "sensor_hub.h"
#include "study_engine.h"
#include "wifi_manager.h"

/*
 * API REST del analizador (contrato: docs/ARQUITECTURA.md §7).
 * Respuestas JSON generadas con json_lite; los estaticos (www/) estan embebidos.
 */

static const char *TAG = "WEB";
#define FW_VERSION  "1.0.0"
#define BODY_MAX    1536
#define STUDY_JSON_MAX 6144

static httpd_handle_t s_server;

/* Estado de la calibracion en flash (cacheado: verificar CRC en cada sondeo seria caro). */
static struct { bool raw, sensor_doc, led_doc, lut; } s_cal;

static void cal_refresh(void)
{
    s_cal.raw        = calsens_saved_info(NULL);
    s_cal.sensor_doc = calib_store_size(CAL_REG_SENSOR_DOC, NULL) == ESP_OK;
    s_cal.led_doc    = calib_store_size(CAL_REG_LED_DOC, NULL) == ESP_OK;
    s_cal.lut        = calib_led_get(NULL, NULL);
}

/* Archivos embebidos (EMBED_TXTFILES en CMakeLists.txt, terminados en NUL). */
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char app_js_start[]     asm("_binary_app_js_start");
extern const char calib_js_start[]   asm("_binary_calib_js_start");
extern const char barridos_js_start[] asm("_binary_barridos_js_start");
extern const char app_css_start[]    asm("_binary_app_css_start");

static const char *const ROLE_STR[3] = { "none", "t180", "f90" };
static const char *const SENS_ID[SENS_COUNT]   = { "as7343", "as7341" };
static const char *const SENS_TYPE[SENS_COUNT] = { "AS7343", "AS7341" };

/* ------------------------------------------------------------------ */
/* Utilidades de respuesta                                            */
/* ------------------------------------------------------------------ */

static esp_err_t send_json(httpd_req_t *req, const char *status, const char *buf, size_t len)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, buf, (ssize_t)len);
}

static esp_err_t send_err(httpd_req_t *req, const char *status, const char *code, const char *msg)
{
    char b[192];
    jw_t w;
    jw_init(&w, b, sizeof(b));
    jw_obj_begin(&w);
    jw_kv_bool(&w, "ok", false);
    jw_kv_str(&w, "error", code);
    jw_kv_str(&w, "msg", msg);
    jw_obj_end(&w);
    return send_json(req, status, b, w.len);
}

static esp_err_t send_ok(httpd_req_t *req, const char *status)
{
    static const char ok[] = "{\"ok\":true}";
    return send_json(req, status, ok, sizeof(ok) - 1);
}

#define S200 "200 OK"
#define S202 "202 Accepted"
#define S400 "400 Bad Request"
#define S404 "404 Not Found"
#define S409 "409 Conflict"
#define S500 "500 Internal Server Error"

/* Respuesta dinamica: reserva `cap`, el llamador escribe en `w`, json_done() la envia. */
static char *json_begin(jw_t *w, size_t cap)
{
    char *b = malloc(cap);
    if (b) jw_init(w, b, cap);
    return b;
}

static esp_err_t json_done(httpd_req_t *req, const char *status, char *b, const jw_t *w)
{
    esp_err_t r;
    if (!jw_ok(w)) r = send_err(req, S500, "overflow", "Respuesta demasiado grande");
    else r = send_json(req, status, b, w->len);
    free(b);
    return r;
}

static esp_err_t err_nomem(httpd_req_t *req) { return send_err(req, S500, "no_mem", "Sin memoria"); }

/* Lee el cuerpo (objeto JSON plano). Cuerpo vacio = objeto vacio. */
static bool read_body(httpd_req_t *req, jl_obj_t *out)
{
    memset(out, 0, sizeof(*out));
    size_t total = req->content_len;
    if (total == 0) return true;
    if (total > BODY_MAX) return false;

    char buf[BODY_MAX];
    size_t got = 0;
    int idle = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++idle < 5) continue;
        if (r <= 0) return false;
        got += (size_t)r;
    }
    if (!jl_parse(buf, got, out)) { jl_free(out); return false; }
    return true;
}

#define BODY_OR_FAIL(req, j)                                                             \
    jl_obj_t j;                                                                          \
    if (!read_body(req, &j)) return send_err(req, S400, "bad_json", "JSON invalido")

static const char *state_str(study_state_t s)
{
    switch (s) {
    case STUDY_ST_BLANK:     return "blank";
    case STUDY_ST_MEASURING: return "measuring";
    case STUDY_ST_ERROR:     return "error";
    default:                 return "idle";
    }
}

static bool query_u32(httpd_req_t *req, const char *key, uint32_t *out)
{
    char q[64], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) return false;
    if (httpd_query_key_value(q, key, v, sizeof(v)) != ESP_OK) return false;
    char *end = NULL;
    unsigned long n = strtoul(v, &end, 10);
    if (end == v || *end) return false;
    *out = (uint32_t)n;
    return true;
}

static int64_t body_ts(const jl_obj_t *j)
{
    double ts = 0;
    jl_get_num(j, "ts", &ts);
    return (int64_t)ts;
}

/* ------------------------------------------------------------------ */
/* Estaticos                                                          */
/* ------------------------------------------------------------------ */

static esp_err_t send_static(httpd_req_t *req, const char *type, const char *data)
{
    httpd_resp_set_type(req, type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, data, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_index(httpd_req_t *req) { return send_static(req, "text/html; charset=utf-8", index_html_start); }
static esp_err_t h_js(httpd_req_t *req)    { return send_static(req, "application/javascript; charset=utf-8", app_js_start); }
static esp_err_t h_barridos_js(httpd_req_t *req) { return send_static(req, "application/javascript; charset=utf-8", barridos_js_start); }
static esp_err_t h_calib_js(httpd_req_t *req) { return send_static(req, "application/javascript; charset=utf-8", calib_js_start); }
static esp_err_t h_css(httpd_req_t *req)   { return send_static(req, "text/css; charset=utf-8", app_css_start); }

static esp_err_t h_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    return httpd_resp_send(req, NULL, 0);
}

/* Cualquier otra ruta: la API responde JSON; el resto vuelve a "/" (sirve para portales cautivos). */
static esp_err_t h_404(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    if (strncmp(req->uri, "/api/", 5) == 0) return send_err(req, S404, "not_found", "Ruta inexistente");
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    return httpd_resp_send(req, NULL, 0);
}

/* ------------------------------------------------------------------ */
/* Estado y lecturas                                                  */
/* ------------------------------------------------------------------ */

static const char *wifi_mode_str(const wifi_info_t *wi)
{
    if (wi->connected && wi->ap_active) return "apsta";
    if (wi->ap_active) return "ap";
    return "sta";
}

static esp_err_t h_status(httpd_req_t *req)
{
    jw_t w;
    char *b = json_begin(&w, 1536);
    if (!b) return err_nomem(req);

    wifi_info_t wi;
    wifi_manager_get_info(&wi);
    study_status_t st;
    study_engine_get_status(&st);
    bool bvalid, bstale;
    int64_t bts;
    study_engine_blank_status(&bvalid, &bstale, &bts);
    uint8_t lr, lg, lb;
    led_ctrl_get(&lr, &lg, &lb);

    jw_obj_begin(&w);
    jw_kv_str(&w, "fw", FW_VERSION);
    jw_kv_num(&w, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    jw_kv_num(&w, "heap", (double)esp_get_free_heap_size());

    jw_key(&w, "wifi");
    jw_obj_begin(&w);
    jw_kv_str(&w, "mode", wifi_mode_str(&wi));
    jw_kv_str(&w, "ssid", wi.ssid);
    jw_kv_str(&w, "ip", wi.ip);
    jw_kv_num(&w, "rssi", wi.rssi);
    jw_kv_str(&w, "ap_ssid", wi.ap_ssid);
    jw_obj_end(&w);

    jw_kv_str(&w, "state", state_str(st.state));
    jw_kv_str(&w, "phase", st.phase);
    jw_key(&w, "progress");
    jw_obj_begin(&w);
    jw_kv_num(&w, "step", st.step);
    jw_kv_num(&w, "of", st.of);
    jw_kv_num(&w, "pct", st.pct);
    jw_obj_end(&w);
    jw_kv_str(&w, "error", st.error);

    jw_key(&w, "sensors");
    jw_arr_begin(&w);
    for (int i = 0; i < SENS_COUNT; i++) {
        sensor_info_t si;
        sensor_hub_info(i, &si);
        jw_obj_begin(&w);
        jw_kv_str(&w, "id", si.id);
        jw_kv_str(&w, "type", si.type);
        jw_kv_str(&w, "role", ROLE_STR[si.role > ROLE_F90 ? 0 : si.role]);
        jw_kv_bool(&w, "ok", si.ok);
        jw_kv_num(&w, "channels", si.channels);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);

    jw_key(&w, "led");
    jw_obj_begin(&w);
    jw_kv_num(&w, "r", lr);
    jw_kv_num(&w, "g", lg);
    jw_kv_num(&w, "b", lb);
    jw_obj_end(&w);

    jw_key(&w, "blank");
    jw_obj_begin(&w);
    jw_kv_bool(&w, "valid", bvalid);
    jw_kv_bool(&w, "stale", bstale);
    jw_kv_i64(&w, "ts", bts);
    jw_obj_end(&w);

    jw_key(&w, "cal");
    jw_obj_begin(&w);
    jw_kv_bool(&w, "sensor", s_cal.sensor_doc);
    jw_kv_bool(&w, "led", s_cal.led_doc);
    jw_kv_bool(&w, "lut", led_ctrl_lut_enabled());
    jw_kv_bool(&w, "session", calsens_active());
    jw_obj_end(&w);

    jw_kv_num(&w, "studies", study_store_count());
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_live(httpd_req_t *req)
{
    uint16_t raw[SENS_COUNT][STUDY_MAX_CH];
    bool ok[SENS_COUNT];
    if (study_engine_live(raw, ok) != ESP_OK) return send_err(req, S409, "busy", "Hay una tarea en curso");

    app_cfg_t cfg;
    app_settings_get(&cfg);

    jw_t w;
    char *b = json_begin(&w, 768);
    if (!b) return err_nomem(req);
    jw_obj_begin(&w);
    jw_key(&w, "sensors");
    jw_arr_begin(&w);
    for (int i = 0; i < SENS_COUNT; i++) {
        uint8_t role = cfg.sensor[i].role;
        if (role == ROLE_NONE) continue;
        jw_obj_begin(&w);
        jw_kv_str(&w, "id", SENS_ID[i]);
        jw_kv_str(&w, "role", ROLE_STR[role > ROLE_F90 ? 0 : role]);
        jw_kv_bool(&w, "ok", ok[i]);
        jw_key(&w, "raw");
        jw_u16_arr(&w, raw[i], study_channels(i));
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

/* ------------------------------------------------------------------ */
/* LED                                                                */
/* ------------------------------------------------------------------ */

static esp_err_t h_led(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    if (study_engine_busy()) { jl_free(&j); return send_err(req, S409, "busy", "Hay una tarea en curso"); }

    uint8_t v[3];
    led_ctrl_get(&v[0], &v[1], &v[2]);
    static const char *const K[3] = { "r", "g", "b" };
    for (int i = 0; i < 3; i++) {
        double d;
        if (jl_get_num(&j, K[i], &d)) v[i] = (uint8_t)(d < 0 ? 0 : (d > 100 ? 100 : d + 0.5));
    }
    bool raw = false;
    jl_get_bool(&j, "raw", &raw);             /* raw: PWM directo, sin linealizacion (calibracion de LEDs) */
    jl_free(&j);
    if (raw) led_ctrl_set_raw(v[0], v[1], v[2]);
    else led_ctrl_set(v[0], v[1], v[2]);
    led_ctrl_get(&v[0], &v[1], &v[2]);        /* valores pedidos */

    char buf[96];
    jw_t w;
    jw_init(&w, buf, sizeof(buf));
    jw_obj_begin(&w);
    jw_kv_bool(&w, "ok", true);
    jw_key(&w, "led");
    jw_obj_begin(&w);
    jw_kv_num(&w, "r", v[0]);
    jw_kv_num(&w, "g", v[1]);
    jw_kv_num(&w, "b", v[2]);
    jw_obj_end(&w);
    jw_obj_end(&w);
    return send_json(req, S200, buf, w.len);
}

/* ------------------------------------------------------------------ */
/* Estudios (JSON)                                                    */
/* ------------------------------------------------------------------ */

/* Escribe un estudio. is_blank: sin id y solo "sample" (el fondo es la muestra de referencia). */
static void write_study(jw_t *w, const study_t *s, bool is_blank)
{
    jw_obj_begin(w);
    if (!is_blank) jw_kv_num(w, "id", s->id);
    jw_kv_str(w, "name", s->name);
    jw_kv_str(w, "note", s->note);
    jw_kv_i64(w, "ts", s->ts);

    jw_key(w, "cfg");
    jw_obj_begin(w);
    jw_kv_num(w, "avg", s->avg);
    jw_kv_num(w, "settle_ms", s->settle_ms);
    jw_kv_num(w, "discard", s->discard);
    jw_kv_num(w, "led_freq_hz", s->led_freq_hz);
    jw_key(w, "sensors");
    jw_arr_begin(w);
    for (int i = 0; i < SENS_COUNT; i++) {
        sensor_cfg_t sc = { .role = s->sensor[i].role, .gain = s->sensor[i].gain,
                            .atime = s->sensor[i].atime, .astep = s->sensor[i].astep };
        double tint = (double)(int)(app_settings_tint_ms(&sc) * 100.0 + 0.5) / 100.0;
        jw_obj_begin(w);
        jw_kv_str(w, "id", SENS_ID[i]);
        jw_kv_str(w, "type", SENS_TYPE[i]);
        jw_kv_str(w, "role", ROLE_STR[s->sensor[i].role > ROLE_F90 ? 0 : s->sensor[i].role]);
        jw_kv_num(w, "gain", s->sensor[i].gain);
        jw_kv_num(w, "atime", s->sensor[i].atime);
        jw_kv_num(w, "astep", s->sensor[i].astep);
        jw_kv_num(w, "tint_ms", tint);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_obj_end(w);

    jw_key(w, "steps");
    jw_arr_begin(w);
    for (int k = 0; k < s->n_steps && k < STUDY_MAX_STEPS; k++) {
        const study_step_t *st = &s->steps[k];
        jw_obj_begin(w);
        jw_kv_str(w, "name", st->name);
        jw_kv_num(w, "r", st->r);
        jw_kv_num(w, "g", st->g);
        jw_kv_num(w, "b", st->b);
        for (int pass = is_blank ? 1 : 0; pass < 2; pass++) {
            jw_key(w, pass == 0 ? "blank" : "sample");
            jw_obj_begin(w);
            for (int i = 0; i < SENS_COUNT; i++) {
                jw_key(w, SENS_ID[i]);
                jw_u16_arr(w, pass == 0 ? st->blank[i] : st->sample[i], study_channels(i));
            }
            jw_obj_end(w);
        }
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_obj_end(w);
}

static esp_err_t send_study(httpd_req_t *req, const study_t *s)
{
    jw_t w;
    char *b = json_begin(&w, STUDY_JSON_MAX);
    if (!b) return err_nomem(req);
    write_study(&w, s, false);
    return json_done(req, S200, b, &w);
}

static study_t *study_alloc(httpd_req_t *req)
{
    study_t *s = calloc(1, sizeof(*s));
    if (!s) err_nomem(req);
    return s;
}

static esp_err_t reply_start(httpd_req_t *req, study_start_t r)
{
    switch (r) {
    case SE_OK:           return send_ok(req, S202);
    case SE_BUSY:         return send_err(req, S409, "busy", "Hay una tarea en curso");
    case SE_NO_BLANK:     return send_err(req, S409, "no_blank", "Primero calibre el fondo");
    case SE_STALE_BLANK:  return send_err(req, S409, "stale_blank", "El fondo esta obsoleto: vuelva a calibrar");
    case SE_NO_SENSORS:   return send_err(req, S409, "no_sensors", "Ambos sensores estan sin rol asignado");
    default:              return err_nomem(req);
    }
}

static esp_err_t h_blank_start(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    int64_t ts = body_ts(&j);
    jl_free(&j);
    return reply_start(req, study_engine_start_blank(ts));
}

static esp_err_t h_blank_get(httpd_req_t *req)
{
    study_t *s = study_alloc(req);
    if (!s) return ESP_OK;
    if (study_engine_get_blank(s) != ESP_OK) {
        free(s);
        static const char none[] = "{\"valid\":false}";
        return send_json(req, S200, none, sizeof(none) - 1);
    }
    bool valid, stale;
    int64_t ts;
    study_engine_blank_status(&valid, &stale, &ts);

    jw_t w;
    char *b = json_begin(&w, STUDY_JSON_MAX + 128);
    if (!b) { free(s); return err_nomem(req); }
    jw_obj_begin(&w);
    jw_kv_bool(&w, "valid", true);
    jw_kv_bool(&w, "stale", stale);
    jw_kv_i64(&w, "ts", s->ts);
    jw_key(&w, "study");
    write_study(&w, s, true);
    jw_obj_end(&w);
    free(s);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_measure_start(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *name = "Estudio", *note = "";
    jl_get_str(&j, "name", &name);
    jl_get_str(&j, "note", &note);
    int64_t ts = body_ts(&j);
    study_start_t r = study_engine_start_measure(name, note, ts);   /* copia los textos */
    jl_free(&j);
    return reply_start(req, r);
}

static esp_err_t h_measure_cancel(httpd_req_t *req)
{
    study_engine_cancel();
    return send_ok(req, S200);
}

static esp_err_t h_measure_result(httpd_req_t *req)
{
    study_t *s = study_alloc(req);
    if (!s) return ESP_OK;
    esp_err_t r = (study_engine_get_last(s) == ESP_OK) ? send_study(req, s)
                                                       : send_err(req, S404, "none", "Sin resultados");
    free(s);
    return r;
}

static esp_err_t h_studies(httpd_req_t *req)
{
    study_info_t *list = malloc(sizeof(*list) * STUDY_RING);
    if (!list) return err_nomem(req);
    int n = study_store_list(list, STUDY_RING);

    jw_t w;
    char *b = json_begin(&w, 256 + (size_t)STUDY_RING * 200);
    if (!b) { free(list); return err_nomem(req); }
    jw_obj_begin(&w);
    jw_key(&w, "studies");
    jw_arr_begin(&w);
    for (int i = 0; i < n; i++) {
        jw_obj_begin(&w);
        jw_kv_num(&w, "id", list[i].id);
        jw_kv_str(&w, "name", list[i].name);
        jw_kv_i64(&w, "ts", list[i].ts);
        jw_kv_str(&w, "note", list[i].note);
        jw_kv_num(&w, "steps", list[i].steps);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    free(list);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_study(httpd_req_t *req)
{
    uint32_t id;
    if (!query_u32(req, "id", &id)) return send_err(req, S400, "bad_request", "Falta el parametro id");

    if (req->method == HTTP_DELETE) {
        return study_store_delete(id) == ESP_OK ? send_ok(req, S200)
                                                : send_err(req, S404, "not_found", "Estudio inexistente");
    }
    study_t *s = study_alloc(req);
    if (!s) return ESP_OK;
    esp_err_t r = (study_store_load(id, s) == ESP_OK) ? send_study(req, s)
                                                      : send_err(req, S404, "not_found", "Estudio inexistente");
    free(s);
    return r;
}

/* ------------------------------------------------------------------ */
/* Configuracion                                                      */
/* ------------------------------------------------------------------ */

static esp_err_t send_config(httpd_req_t *req, const cfg_result_t *res)
{
    app_cfg_t cfg;
    app_settings_get(&cfg);

    char extra_buf[6][JSON_LITE_MAX_KEY + 32];
    const char *extra[6];
    int n = 0;
    if (res) {
        for (int i = 0; i < res->n_rej && i < 6; i++) {
            snprintf(extra_buf[n], sizeof(extra_buf[n]), "%s: pin reservado, rechazado", res->rej[i]);
            extra[n] = extra_buf[n];
            n++;
        }
    }
    jw_t w;
    char *b = json_begin(&w, 3072);
    if (!b) return err_nomem(req);
    app_settings_write_json(&cfg, &w, extra, n);
    return json_done(req, S200, b, &w);
}

/* Aplica en caliente lo que cambio. */
static void apply_changes(uint32_t changes)
{
    app_cfg_t cfg;
    app_settings_get(&cfg);
    if (changes & CFG_CHG_LED) led_ctrl_init(&cfg.led);
    if (changes & CFG_CHG_SENSOR) sensor_hub_apply(&cfg);
    if (changes & (CFG_CHG_AP | CFG_CHG_HOST)) wifi_manager_update_config(&cfg);
}

static esp_err_t h_config_get(httpd_req_t *req) { return send_config(req, NULL); }

static esp_err_t h_config_post(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    if (study_engine_busy()) { jl_free(&j); return send_err(req, S409, "busy", "Hay una tarea en curso"); }

    cfg_result_t res;
    esp_err_t r = app_settings_apply_json(&j, &res);
    jl_free(&j);
    if (r != ESP_OK) ESP_LOGW(TAG, "Config no guardada en NVS: %s", esp_err_to_name(r));
    apply_changes(res.changes);
    return send_config(req, &res);
}

static esp_err_t h_config_reset(httpd_req_t *req)
{
    if (study_engine_busy()) return send_err(req, S409, "busy", "Hay una tarea en curso");
    cfg_result_t res;
    app_settings_reset(&res);
    apply_changes(res.changes);
    return send_config(req, NULL);
}

/* ------------------------------------------------------------------ */
/* Wi-Fi                                                              */
/* ------------------------------------------------------------------ */

static esp_err_t h_wifi_get(httpd_req_t *req)
{
    wifi_info_t wi;
    wifi_manager_get_info(&wi);
    saved_net_t nets[NET_MAX];
    int n = app_settings_nets_get(nets);

    jw_t w;
    char *b = json_begin(&w, 1024);
    if (!b) return err_nomem(req);
    jw_obj_begin(&w);
    jw_kv_str(&w, "mode", wifi_mode_str(&wi));
    jw_kv_bool(&w, "connected", wi.connected);
    jw_kv_str(&w, "ssid", wi.ssid);
    jw_kv_str(&w, "ip", wi.ip);
    jw_kv_num(&w, "rssi", wi.rssi);
    jw_key(&w, "ap");
    jw_obj_begin(&w);
    jw_kv_str(&w, "ssid", wi.ap_ssid);
    jw_kv_str(&w, "ip", wi.ap_ip);
    jw_kv_num(&w, "clients", wi.ap_clients);
    jw_obj_end(&w);
    jw_key(&w, "saved");
    jw_arr_begin(&w);
    for (int i = 0; i < n; i++) {
        jw_obj_begin(&w);
        jw_kv_str(&w, "ssid", nets[i].ssid);
        jw_kv_bool(&w, "last", nets[i].last);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    memset(nets, 0, sizeof(nets));          /* no dejar claves en el stack */
    return json_done(req, S200, b, &w);
}

#define SCAN_MAX 16
static esp_err_t h_wifi_scan(httpd_req_t *req)
{
    wifi_scan_entry_t *aps = malloc(sizeof(*aps) * SCAN_MAX);
    if (!aps) return err_nomem(req);
    int n = wifi_manager_scan(aps, SCAN_MAX);
    if (n < 0) { free(aps); return send_err(req, S500, "scan_failed", "No se pudo escanear"); }

    jw_t w;
    char *b = json_begin(&w, 256 + (size_t)SCAN_MAX * 96);
    if (!b) { free(aps); return err_nomem(req); }
    jw_obj_begin(&w);
    jw_key(&w, "aps");
    jw_arr_begin(&w);
    for (int i = 0; i < n; i++) {
        jw_obj_begin(&w);
        jw_kv_str(&w, "ssid", aps[i].ssid);
        jw_kv_num(&w, "rssi", aps[i].rssi);
        jw_kv_bool(&w, "secure", aps[i].secure);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    free(aps);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_wifi_add(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *ssid = NULL, *pass = "";
    bool connect = false;
    jl_get_str(&j, "ssid", &ssid);
    jl_get_str(&j, "pass", &pass);
    jl_get_bool(&j, "connect", &connect);
    if (!ssid || !ssid[0]) { jl_free(&j); return send_err(req, S400, "bad_request", "Falta el SSID"); }

    esp_err_t r = app_settings_net_add(ssid, pass);
    if (r == ESP_OK && connect) r = wifi_manager_connect(ssid);
    jl_free(&j);

    if (r == ESP_ERR_NO_MEM) return send_err(req, S409, "full", "Maximo 5 redes guardadas");
    if (r != ESP_OK) return send_err(req, S500, "save_failed", "No se pudo guardar la red");
    return send_ok(req, connect ? S202 : S200);
}

static esp_err_t h_wifi_delete(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *ssid = NULL;
    jl_get_str(&j, "ssid", &ssid);
    esp_err_t r = ssid ? app_settings_net_delete(ssid) : ESP_ERR_INVALID_ARG;
    jl_free(&j);
    return r == ESP_OK ? send_ok(req, S200) : send_err(req, S404, "not_found", "Red no guardada");
}

static esp_err_t h_wifi_connect(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *ssid = NULL;
    jl_get_str(&j, "ssid", &ssid);
    esp_err_t r = ssid ? wifi_manager_connect(ssid) : ESP_ERR_INVALID_ARG;
    jl_free(&j);
    return r == ESP_OK ? send_ok(req, S202) : send_err(req, S404, "not_found", "Red no guardada");
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    send_ok(req, S200);
    vTaskDelay(pdMS_TO_TICKS(400));        /* deja salir la respuesta */
    esp_restart();
    return ESP_OK;
}


/* ------------------------------------------------------------------ */
/* Calibracion (docs/ARQUITECTURA.md §9)                              */
/* ------------------------------------------------------------------ */

#define CAL_BODY_MAX  (32 * 1024)

static int sens_idx(const char *id)
{
    if (!id) return -1;
    if (strcmp(id, "as7343") == 0) return SENS_AS7343;
    if (strcmp(id, "as7341") == 0) return SENS_AS7341;
    return -1;
}

static esp_err_t cal_fail(httpd_req_t *req, esp_err_t r)
{
    switch (r) {
    case ESP_ERR_INVALID_STATE:   return send_err(req, S409, "busy", "Hay un estudio en curso");
    case CAL_ERR_CFG_CHANGED:     return send_err(req, S409, "cfg_changed", "Cambió la configuración de los sensores: reiniciá la calibración");
    case ESP_ERR_INVALID_ARG:     return send_err(req, S400, "bad_request", "Parámetros inválidos");
    case ESP_ERR_INVALID_SIZE:    return send_err(req, S400, "too_big", "Demasiados datos para la memoria del equipo");
    case ESP_ERR_NO_MEM:          return send_err(req, S500, "no_mem", "Sin memoria (o tabla llena)");
    case ESP_ERR_NOT_FOUND:
        if (!calib_store_available()) return send_err(req, S500, "no_partition", "Falta la partición \"calib\": revisá partitions.csv y volvé a cargar el firmware");
        return send_err(req, S404, "not_found", "No hay calibración / sesión activa");
    default: return send_err(req, S500, "cal_failed", esp_err_to_name(r));
    }
}

static void write_cal_params(jw_t *w, const cal_hdr_t *h)
{
    jw_kv_num(w, "start", h->start_nm);
    jw_kv_num(w, "end", h->end_nm);
    jw_kv_num(w, "step", h->step_nm);
    jw_kv_bool(w, "as7343", h->sensor_mask & 1);
    jw_kv_bool(w, "as7341", h->sensor_mask & 2);
    jw_kv_num(w, "avg", h->avg);
    jw_kv_i64(w, "ts", h->ts);
    jw_kv_num(w, "count", h->count);
    jw_key(w, "cfg");
    jw_arr_begin(w);
    for (int i = 0; i < SENS_COUNT; i++) {
        jw_obj_begin(w);
        jw_kv_str(w, "id", SENS_ID[i]);
        jw_kv_num(w, "gain", h->cfg[i].gain);
        jw_kv_num(w, "atime", h->cfg[i].atime);
        jw_kv_num(w, "astep", h->cfg[i].astep);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

static esp_err_t h_cal_status(httpd_req_t *req)
{
    jw_t w;
    char *b = json_begin(&w, 1536);
    if (!b) return err_nomem(req);
    cal_hdr_t h;
    bool en = false;
    jw_obj_begin(&w);
    jw_kv_bool(&w, "storage", calib_store_available());

    jw_key(&w, "session");
    jw_obj_begin(&w);
    bool act = calsens_active();
    jw_kv_bool(&w, "active", act);
    if (act && calsens_get_header(&h) == ESP_OK) write_cal_params(&w, &h);
    jw_obj_end(&w);

    jw_key(&w, "saved");
    jw_obj_begin(&w);
    bool sv = calsens_saved_info(&h);
    jw_kv_bool(&w, "valid", sv);
    if (sv) write_cal_params(&w, &h);
    jw_obj_end(&w);

    cal_refresh();
    jw_kv_bool(&w, "sensor_doc", s_cal.sensor_doc);
    jw_kv_bool(&w, "led_doc", s_cal.led_doc);
    jw_key(&w, "lut");
    jw_obj_begin(&w);
    bool have = calib_led_get(NULL, &en);
    jw_kv_bool(&w, "saved", have);
    jw_kv_bool(&w, "enabled", led_ctrl_lut_enabled());
    jw_obj_end(&w);
    app_cfg_t ac;
    app_settings_get(&ac);
    jw_kv_num(&w, "max_pct", ac.led.max_pct);
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_cal_sensor_start(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    calsens_params_t p = { .start_nm = 380, .end_nm = 1000, .step_nm = 10, .sensor_mask = 3, .avg = 5 };
    double d;
    bool resume = false, on;
    if (jl_get_num(&j, "start", &d)) p.start_nm = (uint16_t)d;
    if (jl_get_num(&j, "end", &d))   p.end_nm = (uint16_t)d;
    if (jl_get_num(&j, "step", &d))  p.step_nm = (uint16_t)d;
    if (jl_get_num(&j, "avg", &d))   p.avg = (uint8_t)(d < 1 ? 1 : d > 16 ? 16 : d);
    p.sensor_mask = 0;
    on = true; jl_get_bool(&j, "as7343", &on); if (on) p.sensor_mask |= 1;
    on = true; jl_get_bool(&j, "as7341", &on); if (on) p.sensor_mask |= 2;
    p.ts = body_ts(&j);
    jl_get_bool(&j, "resume", &resume);
    jl_free(&j);

    esp_err_t r = calsens_start(&p, resume);
    if (r != ESP_OK) return cal_fail(req, r);
    return h_cal_status(req);
}

static esp_err_t h_cal_sensor_capture(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *sid = NULL;
    double nm = 0;
    bool dark = false;
    jl_get_str(&j, "sensor", &sid);
    jl_get_num(&j, "nm", &nm);
    jl_get_bool(&j, "dark", &dark);
    int s = sens_idx(sid);
    jl_free(&j);
    if (s < 0) return send_err(req, S400, "bad_request", "Sensor inválido");

    cal_point_t pt;
    esp_err_t r = calsens_capture(s, dark, (uint16_t)nm, &pt);
    if (r != ESP_OK) return cal_fail(req, r);

    jw_t w;
    char *b = json_begin(&w, 384);
    if (!b) return err_nomem(req);
    jw_obj_begin(&w);
    jw_kv_bool(&w, "ok", true);
    jw_key(&w, "point");
    jw_obj_begin(&w);
    jw_kv_str(&w, "sensor", SENS_ID[s]);
    jw_kv_num(&w, "nm", pt.nm);
    jw_kv_bool(&w, "dark", dark);
    jw_kv_bool(&w, "sat", pt.flags & CALP_SAT);
    jw_key(&w, "v");
    jw_u16_arr(&w, pt.v, study_channels(s));
    jw_obj_end(&w);
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_cal_sensor_remove(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *sid = NULL;
    double nm = 0;
    bool dark = false;
    jl_get_str(&j, "sensor", &sid);
    jl_get_num(&j, "nm", &nm);
    jl_get_bool(&j, "dark", &dark);
    int s = sens_idx(sid);
    jl_free(&j);
    if (s < 0) return send_err(req, S400, "bad_request", "Sensor inválido");
    esp_err_t r = calsens_remove(s, dark, (uint16_t)nm);
    return r == ESP_OK ? send_ok(req, S200) : cal_fail(req, r);
}

static esp_err_t h_cal_sensor_save(httpd_req_t *req)
{
    esp_err_t r = calsens_save();
    cal_refresh();
    return r == ESP_OK ? send_ok(req, S200) : cal_fail(req, r);
}

static esp_err_t h_cal_sensor_end(httpd_req_t *req)
{
    calsens_end();
    return send_ok(req, S200);
}

/* Tabla cruda completa, en tramos (puede pasar de 100 KB con paso de 1 nm). */
static esp_err_t h_cal_sensor_get(httpd_req_t *req)
{
    cal_hdr_t h;
    cal_src_t src = calsens_source();
    if (src == CAL_SRC_NONE || calsens_get_header(&h) != ESP_OK) return cal_fail(req, ESP_ERR_NOT_FOUND);

    char *buf = malloc(1400);
    if (!buf) return err_nomem(req);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    int n = snprintf(buf, 1400,
        "{\"source\":\"%s\",\"start\":%u,\"end\":%u,\"step\":%u,\"as7343\":%s,\"as7341\":%s,\"avg\":%u,\"ts\":%lld,"
        "\"cfg\":[{\"id\":\"as7343\",\"gain\":%u,\"atime\":%u,\"astep\":%u},{\"id\":\"as7341\",\"gain\":%u,\"atime\":%u,\"astep\":%u}],"
        "\"count\":%u,\"points\":[",
        src == CAL_SRC_RAM ? "ram" : "flash", h.start_nm, h.end_nm, h.step_nm,
        (h.sensor_mask & 1) ? "true" : "false", (h.sensor_mask & 2) ? "true" : "false", h.avg, (long long)h.ts,
        h.cfg[0].gain, h.cfg[0].atime, h.cfg[0].astep, h.cfg[1].gain, h.cfg[1].atime, h.cfg[1].astep,
        (unsigned)h.count);

    esp_err_t ret = ESP_OK;
    for (uint32_t i = 0; i < h.count && ret == ESP_OK; i++) {
        cal_point_t pt;
        if (calsens_get_point(i, &pt) != ESP_OK) break;
        n += snprintf(buf + n, 1400 - n, "%s{\"n\":%u,\"s\":%u,\"f\":%u,\"v\":[", i ? "," : "", pt.nm, pt.sensor, pt.flags);
        int nc = study_channels(pt.sensor);
        for (int c = 0; c < nc; c++) n += snprintf(buf + n, 1400 - n, "%s%u", c ? "," : "", pt.v[c]);
        n += snprintf(buf + n, 1400 - n, "]}");
        if (n > 1000) { ret = httpd_resp_send_chunk(req, buf, n); n = 0; }
    }
    if (ret == ESP_OK) {
        n += snprintf(buf + n, 1400 - n, "]}");
        ret = httpd_resp_send_chunk(req, buf, n);
    }
    if (ret == ESP_OK) ret = httpd_resp_send_chunk(req, NULL, 0);
    free(buf);
    return ret;
}

/* Descarga de archivos de calibracion: /api/cal/export?what=as7343|as7341 (CSV) | led (JSON del documento de LEDs). */
static esp_err_t h_cal_export(httpd_req_t *req)
{
    char q[48], w[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK || httpd_query_key_value(q, "what", w, sizeof(w)) != ESP_OK)
        return send_err(req, S400, "bad_request", "Falta what=as7343|as7341|led");

    if (strcmp(w, "led") == 0) {
        size_t len = 0;
        esp_err_t r = calib_store_size(CAL_REG_LED_DOC, &len);
        if (r != ESP_OK) return cal_fail(req, r);
        char *b = malloc(len + 1);
        if (!b) return err_nomem(req);
        r = calib_store_read(CAL_REG_LED_DOC, b, len, &len);
        if (r != ESP_OK) { free(b); return cal_fail(req, r); }
        httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"calibracion_leds_rgb.json\"");
        esp_err_t ret = send_json(req, S200, b, len);
        free(b);
        return ret;
    }

    int sensor = strcmp(w, "as7343") == 0 ? SENS_AS7343 : strcmp(w, "as7341") == 0 ? SENS_AS7341 : -1;
    if (sensor < 0) return send_err(req, S400, "bad_request", "what invalido");
    cal_hdr_t h;
    if (calsens_source() == CAL_SRC_NONE || calsens_get_header(&h) != ESP_OK) return cal_fail(req, ESP_ERR_NOT_FOUND);

    char *buf = malloc(400);
    if (!buf) return err_nomem(req);
    httpd_resp_set_type(req, "text/csv; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", sensor == SENS_AS7343
        ? "attachment; filename=\"calibracion_sensor_as7343.csv\"" : "attachment; filename=\"calibracion_sensor_as7341.csv\"");

    static const char *const H43 = "F1,F2,FZ,F3,F4,F5,FY,FXL,F6,F7,F8,NIR,CLR1,CLR2";
    static const char *const H41 = "F1,F2,F3,F4,F5,F6,F7,F8,CLR,NIR";
    int n = snprintf(buf, 400, "# sensor=%s gain=%u atime=%u astep=%u promedios=%u paso_nm=%u\nnm,flags,%s\n",
                     sensor == SENS_AS7343 ? "AS7343" : "AS7341", h.cfg[sensor].gain, h.cfg[sensor].atime,
                     h.cfg[sensor].astep, h.avg, h.step_nm, sensor == SENS_AS7343 ? H43 : H41);
    esp_err_t ret = httpd_resp_send_chunk(req, buf, n);
    for (uint32_t i = 0; i < h.count && ret == ESP_OK; i++) {
        cal_point_t pt;
        if (calsens_get_point(i, &pt) != ESP_OK) break;
        if (pt.sensor != sensor) continue;
        n = snprintf(buf, 400, "%u,%u", pt.nm, pt.flags);
        for (int c = 0; c < study_channels(sensor); c++) n += snprintf(buf + n, 400 - n, ",%u", pt.v[c]);
        buf[n++] = '\n';
        ret = httpd_resp_send_chunk(req, buf, n);
    }
    if (ret == ESP_OK) ret = httpd_resp_send_chunk(req, NULL, 0);
    free(buf);
    return ret;
}


/* ------------------------------------------------------------------ */
/* Barridos guiados (meas_run): casos de uso 1 y 2                    */
/* ------------------------------------------------------------------ */

static const char *const MR_STATE[] = { "idle", "wait_slider", "running", "wait_step", "done", "error", "cancelled" };

static esp_err_t h_meas_status(httpd_req_t *req)
{
    meas_run_status_t st;
    meas_run_status(&st);
    app_cfg_t cfg;
    app_settings_get(&cfg);

    jw_t w;
    char *b = json_begin(&w, 1536);
    if (!b) return err_nomem(req);
    jw_obj_begin(&w);
    jw_kv_str(&w, "state", MR_STATE[st.state <= MR_CANCELLED ? st.state : 0]);
    jw_kv_str(&w, "mode", st.mode == MR_MODE_PROBE ? "probe" : "led");
    jw_kv_str(&w, "sensor", st.sensor >= 0 && st.sensor < SENS_COUNT ? SENS_ID[st.sensor] : "");
    jw_kv_num(&w, "i", st.i);
    jw_kv_num(&w, "total", st.total);
    jw_kv_num(&w, "color", st.color);
    jw_key(&w, "pwm");
    jw_arr_begin(&w);
    for (int i = 0; i < 3; i++) jw_num(&w, st.pwm[i]);
    jw_arr_end(&w);
    jw_kv_num(&w, "step_pct", st.step_pct);
    jw_kv_num(&w, "rows", (double)st.rows);
    jw_kv_bool(&w, "busy", meas_run_busy());
    jw_kv_str(&w, "msg", st.msg);

    jw_key(&w, "cfg");
    jw_arr_begin(&w);
    for (int i = 0; i < SENS_COUNT; i++) {
        double x = cfg.sensor[i].gain == 0 ? 0.5 : (double)(1u << (cfg.sensor[i].gain - 1));
        double tint = (double)(int)(app_settings_tint_ms(&cfg.sensor[i]) * 100.0 + 0.5) / 100.0;
        jw_obj_begin(&w);
        jw_kv_str(&w, "id", SENS_ID[i]);
        jw_kv_num(&w, "gain", cfg.sensor[i].gain);
        jw_kv_num(&w, "gain_x", x);
        jw_kv_num(&w, "atime", cfg.sensor[i].atime);
        jw_kv_num(&w, "astep", cfg.sensor[i].astep);
        jw_kv_num(&w, "tint_ms", tint);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

static esp_err_t h_meas_start(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *mode = "led", *sens = "both";
    double step = 10, avg = 4, settle = 150;
    jl_get_str(&j, "mode", &mode);
    jl_get_str(&j, "sensor", &sens);
    jl_get_num(&j, "step", &step);
    jl_get_num(&j, "avg", &avg);
    jl_get_num(&j, "settle_ms", &settle);
    int which = -1;
    if (strcmp(sens, "as7343") == 0) which = SENS_AS7343;
    else if (strcmp(sens, "as7341") == 0) which = SENS_AS7341;
    mr_mode_t m = strcmp(mode, "probe") == 0 ? MR_MODE_PROBE : MR_MODE_LED;
    esp_err_t r = meas_run_start(m, (int)step, which, (int)avg, (int)settle);
    jl_free(&j);
    if (r == ESP_ERR_INVALID_STATE) return send_err(req, S409, "busy", "Hay un barrido o un estudio en curso");
    if (r == ESP_ERR_INVALID_ARG)   return send_err(req, S400, "bad_args", "Parametros fuera de rango (paso 1-50, promedios 1-32, espera 0-5000 ms)");
    if (r != ESP_OK) return err_nomem(req);
    return send_ok(req, S202);
}

static esp_err_t h_meas_next(httpd_req_t *req)
{
    return meas_run_next() == ESP_OK ? send_ok(req, S200) : send_err(req, S409, "idle", "No hay un barrido en curso");
}
static esp_err_t h_meas_back(httpd_req_t *req)
{
    return meas_run_back() == ESP_OK ? send_ok(req, S200) : send_err(req, S409, "idle", "No hay un barrido en curso");
}
static esp_err_t h_meas_cancel(httpd_req_t *req)
{
    meas_run_cancel();
    return send_ok(req, S200);
}

/* GET /api/meas/rows?from=N : hasta 40 filas del registro como JSON. */
static esp_err_t h_meas_rows(httpd_req_t *req)
{
    uint32_t from = 0;
    char q[32], v[12];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        httpd_query_key_value(q, "from", v, sizeof(v)) == ESP_OK) from = (uint32_t)atoi(v);

    meas_meta_t m;
    jw_t w;
    char *b = json_begin(&w, 9000);
    if (!b) return err_nomem(req);
    jw_obj_begin(&w);
    bool have = meas_log_meta(&m);
    jw_kv_num(&w, "count", have ? (double)m.count : 0);
    jw_key(&w, "rows");
    jw_arr_begin(&w);
    if (have) {
        for (uint32_t i = from; i < m.count && i < from + 40; i++) {
            meas_row_t r;
            if (!meas_log_row(i, &r)) break;
            int nch = r.sensor == SENS_AS7343 ? 14 : 10;
            jw_obj_begin(&w);
            jw_kv_num(&w, "i", i);
            jw_kv_str(&w, "sensor", r.sensor < SENS_COUNT ? SENS_ID[r.sensor] : "");
            jw_kv_num(&w, "color", r.color);
            jw_kv_num(&w, "pwm_r", r.pwm[0]);
            jw_kv_num(&w, "pwm_g", r.pwm[1]);
            jw_kv_num(&w, "pwm_b", r.pwm[2]);
            jw_kv_num(&w, "sat", r.flags & 1u);
            jw_key(&w, "v");
            jw_arr_begin(&w);
            for (int k = 0; k < nch; k++) jw_num(&w, r.v[k]);
            jw_arr_end(&w);
            jw_obj_end(&w);
        }
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

/* Ultimo barrido de LEDs (meas led) como CSV. */
static int meas_chunk(void *ctx, const char *str, size_t n)
{
    return httpd_resp_send_chunk((httpd_req_t *)ctx, str, (ssize_t)n) == ESP_OK ? 0 : 1;
}

static esp_err_t h_meas_csv(httpd_req_t *req)
{
    meas_meta_t m;
    if (!meas_log_meta(&m)) return send_err(req, S404, "not_found", "No hay un barrido de LEDs en memoria (consola: meas led)");
    httpd_resp_set_type(req, "text/csv; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"barrido_leds.csv\"");
    esp_err_t r = meas_log_csv(meas_chunk, req);
    if (r == ESP_OK) httpd_resp_send_chunk(req, NULL, 0);
    return r;
}

static bool doc_kind(httpd_req_t *req, cal_region_t *r)
{
    char q[48], v[16];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) return false;
    if (httpd_query_key_value(q, "kind", v, sizeof(v)) != ESP_OK) return false;
    if (strcmp(v, "sensor") == 0) { *r = CAL_REG_SENSOR_DOC; return true; }
    if (strcmp(v, "led") == 0)    { *r = CAL_REG_LED_DOC; return true; }
    return false;
}

/* Documentos de calibracion: JSON opaco que arma el navegador (el equipo solo lo guarda). */
static esp_err_t h_cal_doc_get(httpd_req_t *req)
{
    cal_region_t reg;
    if (!doc_kind(req, &reg)) return send_err(req, S400, "bad_request", "Falta kind=sensor|led");
    size_t len = 0;
    esp_err_t r = calib_store_size(reg, &len);
    if (r != ESP_OK) return cal_fail(req, r);
    char *buf = malloc(len + 1);
    if (!buf) return err_nomem(req);
    r = calib_store_read(reg, buf, len, &len);
    if (r != ESP_OK) { free(buf); return cal_fail(req, r); }
    esp_err_t ret = send_json(req, S200, buf, len);
    free(buf);
    return ret;
}

static esp_err_t h_cal_doc_post(httpd_req_t *req)
{
    cal_region_t reg;
    if (!doc_kind(req, &reg)) return send_err(req, S400, "bad_request", "Falta kind=sensor|led");
    size_t total = req->content_len;
    if (total < 2) return send_err(req, S400, "bad_request", "Cuerpo vacío");
    if (total > calib_store_capacity(reg)) return send_err(req, S400, "too_big", "El documento no entra en la memoria del equipo");

    char *buf = malloc(total);
    if (!buf) return err_nomem(req);
    size_t got = 0;
    int idle = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++idle < 8) continue;
        if (r <= 0) { free(buf); return send_err(req, S400, "bad_request", "Cuerpo incompleto"); }
        got += (size_t)r;
    }
    if (buf[0] != '{' || buf[total - 1] != '}') { free(buf); return send_err(req, S400, "bad_json", "Se espera un objeto JSON"); }
    esp_err_t r = calib_store_write(reg, buf, total);
    free(buf);
    cal_refresh();
    return r == ESP_OK ? send_ok(req, S200) : cal_fail(req, r);
}

/* "0,12,25,..." -> 11 valores. */
static bool parse_lut(const char *s, uint8_t out[LED_LUT_POINTS])
{
    if (!s) return false;
    for (int k = 0; k < LED_LUT_POINTS; k++) {
        char *end = NULL;
        long v = strtol(s, &end, 10);
        if (end == s || v < 0 || v > 100) return false;
        out[k] = (uint8_t)v;
        s = end;
        if (k < LED_LUT_POINTS - 1) { if (*s != ',') return false; s++; }
    }
    return *s == '\0';
}

static void write_lut(jw_t *w, const uint8_t inv[3][LED_LUT_POINTS], bool saved, bool enabled)
{
    static const char *const K[3] = { "r", "g", "b" };
    jw_kv_bool(w, "saved", saved);
    jw_kv_bool(w, "enabled", enabled);
    if (!saved) return;
    for (int c = 0; c < 3; c++) {
        char t[LED_LUT_POINTS * 4 + 1];
        int n = 0;
        for (int k = 0; k < LED_LUT_POINTS; k++) n += snprintf(t + n, sizeof(t) - n, "%s%u", k ? "," : "", inv[c][k]);
        jw_kv_str(w, K[c], t);
    }
}

static esp_err_t h_cal_lut_get(httpd_req_t *req)
{
    uint8_t inv[3][LED_LUT_POINTS];
    bool en = false;
    bool saved = calib_led_get(inv, &en);
    jw_t w;
    char *b = json_begin(&w, 384);
    if (!b) return err_nomem(req);
    jw_obj_begin(&w);
    write_lut(&w, inv, saved, led_ctrl_lut_enabled());
    jw_obj_end(&w);
    return json_done(req, S200, b, &w);
}

/* {"enabled":true, "r":"0,..", "g":"..", "b":".."}  -- sin r/g/b solo cambia "enabled". */
static esp_err_t h_cal_lut_post(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    bool en = true;
    jl_get_bool(&j, "enabled", &en);
    const char *rs = NULL, *gs = NULL, *bs = NULL;
    jl_get_str(&j, "r", &rs);
    jl_get_str(&j, "g", &gs);
    jl_get_str(&j, "b", &bs);

    esp_err_t r;
    if (rs || gs || bs) {
        uint8_t inv[3][LED_LUT_POINTS];
        if (!parse_lut(rs, inv[0]) || !parse_lut(gs, inv[1]) || !parse_lut(bs, inv[2])) {
            jl_free(&j);
            return send_err(req, S400, "bad_request", "La tabla debe tener 11 valores 0-100 por canal");
        }
        r = calib_led_set_lut(inv, en);
    } else {
        r = calib_led_enable(en);
    }
    jl_free(&j);
    cal_refresh();
    if (r != ESP_OK) return cal_fail(req, r);
    return h_cal_lut_get(req);
}

static esp_err_t h_cal_clear(httpd_req_t *req)
{
    BODY_OR_FAIL(req, j);
    const char *k = NULL;
    jl_get_str(&j, "kind", &k);
    esp_err_t r = ESP_ERR_INVALID_ARG;
    if (k && strcmp(k, "sensor_raw") == 0)      { calsens_end(); r = calib_store_erase(CAL_REG_SENSOR_RAW); }
    else if (k && strcmp(k, "sensor_doc") == 0) r = calib_store_erase(CAL_REG_SENSOR_DOC);
    else if (k && strcmp(k, "led_doc") == 0)    r = calib_store_erase(CAL_REG_LED_DOC);
    else if (k && strcmp(k, "lut") == 0)        { r = calib_store_erase(CAL_REG_LED_LUT); led_ctrl_set_lut(NULL, false); }
    jl_free(&j);
    cal_refresh();
    return r == ESP_OK ? send_ok(req, S200) : cal_fail(req, r);
}

/* ------------------------------------------------------------------ */
/* Tabla de rutas                                                     */
/* ------------------------------------------------------------------ */

static const httpd_uri_t ROUTES[] = {
    { .uri = "/",                   .method = HTTP_GET,    .handler = h_index },
    { .uri = "/app.js",             .method = HTTP_GET,    .handler = h_js },
    { .uri = "/calib.js",           .method = HTTP_GET,    .handler = h_calib_js },
    { .uri = "/barridos.js",        .method = HTTP_GET,    .handler = h_barridos_js },
    { .uri = "/app.css",            .method = HTTP_GET,    .handler = h_css },
    { .uri = "/favicon.ico",        .method = HTTP_GET,    .handler = h_favicon },
    { .uri = "/api/status",         .method = HTTP_GET,    .handler = h_status },
    { .uri = "/api/live",           .method = HTTP_GET,    .handler = h_live },
    { .uri = "/api/led",            .method = HTTP_POST,   .handler = h_led },
    { .uri = "/api/blank/start",    .method = HTTP_POST,   .handler = h_blank_start },
    { .uri = "/api/blank",          .method = HTTP_GET,    .handler = h_blank_get },
    { .uri = "/api/measure/start",  .method = HTTP_POST,   .handler = h_measure_start },
    { .uri = "/api/measure/cancel", .method = HTTP_POST,   .handler = h_measure_cancel },
    { .uri = "/api/measure/result", .method = HTTP_GET,    .handler = h_measure_result },
    { .uri = "/api/studies",        .method = HTTP_GET,    .handler = h_studies },
    { .uri = "/api/study",          .method = HTTP_GET,    .handler = h_study },
    { .uri = "/api/study",          .method = HTTP_DELETE, .handler = h_study },
    { .uri = "/api/config",         .method = HTTP_GET,    .handler = h_config_get },
    { .uri = "/api/config",         .method = HTTP_POST,   .handler = h_config_post },
    { .uri = "/api/config/reset",   .method = HTTP_POST,   .handler = h_config_reset },
    { .uri = "/api/wifi",           .method = HTTP_GET,    .handler = h_wifi_get },
    { .uri = "/api/wifi/scan",      .method = HTTP_GET,    .handler = h_wifi_scan },
    { .uri = "/api/wifi/add",       .method = HTTP_POST,   .handler = h_wifi_add },
    { .uri = "/api/wifi/delete",    .method = HTTP_POST,   .handler = h_wifi_delete },
    { .uri = "/api/wifi/connect",   .method = HTTP_POST,   .handler = h_wifi_connect },
    { .uri = "/api/system/reboot",  .method = HTTP_POST,   .handler = h_reboot },
    { .uri = "/api/cal/status",         .method = HTTP_GET,  .handler = h_cal_status },
    { .uri = "/api/cal/sensor",         .method = HTTP_GET,  .handler = h_cal_sensor_get },
    { .uri = "/api/cal/sensor/start",   .method = HTTP_POST, .handler = h_cal_sensor_start },
    { .uri = "/api/cal/sensor/capture", .method = HTTP_POST, .handler = h_cal_sensor_capture },
    { .uri = "/api/cal/sensor/remove",  .method = HTTP_POST, .handler = h_cal_sensor_remove },
    { .uri = "/api/cal/sensor/save",    .method = HTTP_POST, .handler = h_cal_sensor_save },
    { .uri = "/api/cal/sensor/end",     .method = HTTP_POST, .handler = h_cal_sensor_end },
    { .uri = "/api/cal/doc",            .method = HTTP_GET,  .handler = h_cal_doc_get },
    { .uri = "/api/cal/doc",            .method = HTTP_POST, .handler = h_cal_doc_post },
    { .uri = "/api/cal/led/lut",        .method = HTTP_GET,  .handler = h_cal_lut_get },
    { .uri = "/api/cal/led/lut",        .method = HTTP_POST, .handler = h_cal_lut_post },
    { .uri = "/api/meas/csv",           .method = HTTP_GET,  .handler = h_meas_csv },
    { .uri = "/api/meas/status",        .method = HTTP_GET,  .handler = h_meas_status },
    { .uri = "/api/meas/start",         .method = HTTP_POST, .handler = h_meas_start },
    { .uri = "/api/meas/next",          .method = HTTP_POST, .handler = h_meas_next },
    { .uri = "/api/meas/back",          .method = HTTP_POST, .handler = h_meas_back },
    { .uri = "/api/meas/cancel",        .method = HTTP_POST, .handler = h_meas_cancel },
    { .uri = "/api/meas/rows",          .method = HTTP_GET,  .handler = h_meas_rows },
    { .uri = "/api/cal/export",         .method = HTTP_GET,  .handler = h_cal_export },
    { .uri = "/api/cal/clear",          .method = HTTP_POST, .handler = h_cal_clear },
};

/* Marca de la ultima peticion HTTP: el matcher de URIs se invoca en cada peticion. */
static volatile int64_t s_last_req_us = -1;

static bool uri_match_stamp(const char *tmpl, const char *uri, size_t len)
{
    s_last_req_us = esp_timer_get_time();
    return httpd_uri_match_wildcard(tmpl, uri, len);
}

int32_t web_server_idle_seconds(void)
{
    int64_t t = s_last_req_us;
    if (t < 0) return INT32_MAX;
    return (int32_t)((esp_timer_get_time() - t) / 1000000);
}

esp_err_t web_server_start(void)
{
    if (s_server) return ESP_OK;

    cal_refresh();

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = sizeof(ROUTES) / sizeof(ROUTES[0]) + 2;
    cfg.max_open_sockets = 7;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = uri_match_stamp;

    esp_err_t r = httpd_start(&s_server, &cfg);
    if (r != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start: %s", esp_err_to_name(r));
        s_server = NULL;
        return r;
    }
    for (size_t i = 0; i < sizeof(ROUTES) / sizeof(ROUTES[0]); i++) {
        r = httpd_register_uri_handler(s_server, &ROUTES[i]);
        if (r != ESP_OK) ESP_LOGE(TAG, "Ruta %s: %s", ROUTES[i].uri, esp_err_to_name(r));
    }
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, h_404);
    ESP_LOGI(TAG, "Servidor web iniciado (%u rutas)", (unsigned)(sizeof(ROUTES) / sizeof(ROUTES[0])));
    return ESP_OK;
}

esp_err_t web_server_stop(void)
{
    if (!s_server) return ESP_OK;
    esp_err_t r = httpd_stop(s_server);
    s_server = NULL;
    return r;
}
