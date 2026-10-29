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
#include "json_lite.h"
#include "led_ctrl.h"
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

/* Archivos embebidos (EMBED_TXTFILES en CMakeLists.txt, terminados en NUL). */
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char app_js_start[]     asm("_binary_app_js_start");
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
    jl_free(&j);
    led_ctrl_set(v[0], v[1], v[2]);
    led_ctrl_get(&v[0], &v[1], &v[2]);        /* valores efectivos (con tope) */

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
/* Tabla de rutas                                                     */
/* ------------------------------------------------------------------ */

static const httpd_uri_t ROUTES[] = {
    { .uri = "/",                   .method = HTTP_GET,    .handler = h_index },
    { .uri = "/app.js",             .method = HTTP_GET,    .handler = h_js },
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
};

esp_err_t web_server_start(void)
{
    if (s_server) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    cfg.max_uri_handlers = sizeof(ROUTES) / sizeof(ROUTES[0]) + 2;
    cfg.max_open_sockets = 7;
    cfg.lru_purge_enable = true;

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
