#include "console_cli.h"
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_console.h"
#include "esp_log.h"
#include "esp_mac.h"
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

static const char *TAG = "CLI";
static volatile int64_t s_last_act_us = -1;

static void touch(void) { s_last_act_us = esp_timer_get_time(); }

int32_t console_cli_idle_seconds(void)
{
    int64_t t = s_last_act_us;
    return t < 0 ? INT32_MAX : (int32_t)((esp_timer_get_time() - t) / 1000000);
}

static const char CNAME[3] = { 'R', 'G', 'B' };
static const char *const CH7343[14] = { "F1","F2","FZ","F3","F4","F5","FY","FXL","F6","F7","F8","NIR","CLR1","CLR2" };
static const char *const CH7341[10] = { "F1","F2","F3","F4","F5","F6","F7","F8","CLR","NIR" };

/* ------------------------------------------------------------------ */
/* Utilidades                                                         */
/* ------------------------------------------------------------------ */

static bool parse_int(const char *s, long lo, long hi, long *out)
{
    if (!s || !*s) return false;
    char *e;
    errno = 0;
    long v = strtol(s, &e, 10);
    if (errno || *e || v < lo || v > hi) return false;
    *out = v;
    return true;
}

/* "7343"/"as7343"/"0" -> SENS_AS7343; "7341"/"as7341"/"1" -> SENS_AS7341; "all" -> -1; error -2 */
static int parse_sensor(const char *s)
{
    if (!s) return -2;
    if (!strcasecmp(s, "all") || !strcasecmp(s, "ambos")) return -1;
    if (!strcmp(s, "7343") || !strcasecmp(s, "as7343") || !strcmp(s, "0")) return SENS_AS7343;
    if (!strcmp(s, "7341") || !strcasecmp(s, "as7341") || !strcmp(s, "1")) return SENS_AS7341;
    return -2;
}

static const char *sname(int s) { return s == SENS_AS7343 ? "AS7343" : "AS7341"; }

static const char *channel_name(int sensor, int i)
{
    return sensor == SENS_AS7343 ? CH7343[i] : CH7341[i];
}

/* Lee una linea de la consola (bloqueante). false si hubo EOF. */
static bool ask(const char *prompt, char *buf, size_t n)
{
    printf("%s", prompt);
    fflush(stdout);
    touch();
    if (!fgets(buf, (int)n, stdin)) return false;
    size_t l = strlen(buf);
    while (l && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
    return true;
}

static void print_header(int sensor, const char *prefix)
{
    printf("%s", prefix);
    for (int i = 0; i < study_channels(sensor); i++) printf(",%s", channel_name(sensor, i));
    printf("\n");
}

static bool busy_check(void)
{
    if (study_engine_busy()) {
        printf("Hay un estudio en curso: esperar a que termine.\n");
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* status / reboot                                                    */
/* ------------------------------------------------------------------ */

static int cmd_status(int argc, char **argv)
{
    touch();
    (void)argc; (void)argv;
    uint8_t mac[6] = { 0 };
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK)
        printf("MAC   : %02X:%02X:%02X:%02X:%02X:%02X (estacion Wi-Fi: la que hay que habilitar si la red filtra por MAC)\n",
               mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    wifi_info_t wi;
    wifi_manager_get_info(&wi);
    if (wi.connected) printf("Wi-Fi : conectado a \"%s\"  IP %s  RSSI %d dBm\n", wi.ssid, wi.ip, wi.rssi);
    else              printf("Wi-Fi : %s\n", wi.connecting ? "conectando..." : "sin conexion");
    if (wi.ap_active) printf("AP    : \"%s\"  %s  %u cliente(s)%s\n", wi.ap_ssid, wi.ap_ip,
                             (unsigned)wi.ap_clients, wifi_manager_ap_forced() ? "  [forzado]" : "");

    for (int s = 0; s < SENS_COUNT; s++) {
        sensor_info_t si;
        sensor_hub_info(s, &si);
        printf("Sensor: %s %s\n", sname(s), si.ok ? "ok" : "SIN RESPUESTA");
    }
    uint8_t r, g, b;
    led_ctrl_get(&r, &g, &b);
    printf("LED   : R%u G%u B%u %%  linealizacion %s\n", r, g, b, led_ctrl_lut_enabled() ? "ACTIVA" : "inactiva");

    printf("Calib : particion %s", calib_store_available() ? "ok" : "AUSENTE");
    cal_hdr_t h;
    if (calsens_saved_info(&h)) printf(", tabla de sensores guardada (%u puntos)", (unsigned)h.count);
    if (calsens_active()) printf(", sesion en RAM activa");
    printf("\n");
    printf("Estudio: %s\n", study_engine_busy() ? "en curso" : "reposo");
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    touch();
    (void)argc; (void)argv;
    printf("Reiniciando...\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
    return 0;
}

/* ------------------------------------------------------------------ */
/* wifi                                                               */
/* ------------------------------------------------------------------ */

static int cmd_wifi(int argc, char **argv)
{
    touch();
    const char *sub = argc > 1 ? argv[1] : "status";

    if (!strcmp(sub, "status")) return cmd_status(0, NULL);

    if (!strcmp(sub, "list")) {
        saved_net_t nets[NET_MAX];
        int n = app_settings_nets_get(nets);
        if (!n) printf("No hay redes guardadas.\n");
        for (int i = 0; i < n; i++) printf("%d) \"%s\"%s\n", i + 1, nets[i].ssid, nets[i].last ? "  (ultima)" : "");
        memset(nets, 0, sizeof(nets));
        return 0;
    }
    if (!strcmp(sub, "scan")) {
        wifi_scan_entry_t *e = calloc(20, sizeof(*e));
        if (!e) { printf("Sin memoria.\n"); return 1; }
        printf("Escaneando (3-4 s)...\n");
        int n = wifi_manager_scan(e, 20);
        if (n < 0) printf("Error al escanear.\n");
        for (int i = 0; i < n; i++) printf("%3d dBm  %s  \"%s\"\n", e[i].rssi, e[i].secure ? "protegida" : "abierta   ", e[i].ssid);
        free(e);
        return 0;
    }
    if (!strcmp(sub, "add") && argc >= 3) {
        esp_err_t r = app_settings_net_add(argv[2], argc > 3 ? argv[3] : "");
        printf("%s\n", r == ESP_OK ? "Red guardada." : r == ESP_ERR_NO_MEM ? "Lista llena (borrar una)." : "Datos invalidos.");
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "del") && argc >= 3) {
        esp_err_t r = app_settings_net_delete(argv[2]);
        printf("%s\n", r == ESP_OK ? "Red borrada." : "No existe esa red.");
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "connect") && argc >= 3) {
        esp_err_t r = wifi_manager_connect(argv[2]);
        printf("%s\n", r == ESP_OK ? "Conectando (mirar 'wifi status')..." : "Esa red no esta guardada.");
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "ap")) {
        wifi_manager_force_ap();
        printf("Cortando la red y abriendo el AP propio...\n");
        return 0;
    }
    printf("Uso: wifi [status|list|scan|add <ssid> [clave]|del <ssid>|connect <ssid>|ap]\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* led                                                                */
/* ------------------------------------------------------------------ */

static int cmd_led(int argc, char **argv)
{
    touch();
    if (argc >= 2 && !strcmp(argv[1], "off")) { led_ctrl_off(); printf("LED apagado.\n"); return 0; }

    int base = 1;
    bool raw = false;
    if (argc >= 2 && !strcmp(argv[1], "raw")) { raw = true; base = 2; }
    long v[3];
    if (argc == base + 3 && parse_int(argv[base], 0, 100, &v[0]) && parse_int(argv[base + 1], 0, 100, &v[1])
        && parse_int(argv[base + 2], 0, 100, &v[2])) {
        esp_err_t r = raw ? led_ctrl_set_raw((uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2])
                          : led_ctrl_set((uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2]);
        printf("LED R%ld G%ld B%ld %% (%s): %s\n", v[0], v[1], v[2], raw ? "PWM directo" : "con linealizacion si esta activa",
               esp_err_to_name(r));
        return r == ESP_OK ? 0 : 1;
    }
    printf("Uso: led <r> <g> <b> | led raw <r> <g> <b> | led off   (valores 0..100)\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* sensor                                                             */
/* ------------------------------------------------------------------ */

/* Promedia n lecturas (descarta una). out = promedios; *sat = algun canal >= 65000. */
static esp_err_t read_avg(int sensor, int avg, uint16_t out[STUDY_MAX_CH], bool *sat)
{
    uint32_t acc[STUDY_MAX_CH] = { 0 };
    uint16_t raw[STUDY_MAX_CH];
    uint8_t n = 0;
    bool s = false;

    esp_err_t r = sensor_hub_prepare(sensor);
    if (r != ESP_OK) return r;
    r = sensor_hub_read(sensor, raw, &n);                      /* descarta la primera */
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

static int cmd_sensor(int argc, char **argv)
{
    touch();
    const char *sub = argc > 1 ? argv[1] : "info";
    if (!strcmp(sub, "info")) {
        for (int s = 0; s < SENS_COUNT; s++) {
            sensor_info_t si;
            sensor_hub_info(s, &si);
            printf("%s: %s, %u canales, rol %u\n", si.type, si.ok ? "ok" : "SIN RESPUESTA", si.channels, si.role);
        }
        return 0;
    }
    if (!strcmp(sub, "read")) {
        int s = parse_sensor(argc > 2 ? argv[2] : "7343");
        long n = 1;
        if (s < 0 || (argc > 3 && !parse_int(argv[3], 1, 100, &n))) { printf("Uso: sensor read <7343|7341> [promedios]\n"); return 1; }
        if (busy_check()) return 1;
        uint16_t v[STUDY_MAX_CH];
        bool sat;
        esp_err_t r = read_avg(s, (int)n, v, &sat);
        if (r != ESP_OK) { printf("Error de lectura: %s\n", esp_err_to_name(r)); return 1; }
        for (int i = 0; i < study_channels(s); i++) printf("%-5s %u\n", channel_name(s, i), v[i]);
        if (sat) printf("AVISO: algun canal saturado.\n");
        return 0;
    }
    if (!strcmp(sub, "cfg")) {
        /* sensor cfg [7343|7341|all] [gain=N] [atime=N] [astep=N] */
        int which = argc > 2 ? parse_sensor(argv[2]) : -1;
        if (which == -2) goto usage;
        char json[160];
        int n = snprintf(json, sizeof(json), "{");
        int nset = 0;
        for (int i = 3; i < argc; i++) {
            const char *eq = strchr(argv[i], '=');
            long v;
            if (!eq || which < 0 || !parse_int(eq + 1, 0, 65534, &v)) goto usage;
            size_t kl = (size_t)(eq - argv[i]);
            if (!((kl == 4 && !strncmp(argv[i], "gain", 4)) || (kl == 5 && !strncmp(argv[i], "atime", 5)) || (kl == 5 && !strncmp(argv[i], "astep", 5)))) goto usage;
            n += snprintf(json + n, sizeof(json) - (size_t)n, "%s\"sensor.%s.%.*s\":%ld", nset ? "," : "",
                          which == SENS_AS7343 ? "as7343" : "as7341", (int)kl, argv[i], v);
            nset++;
        }
        if (nset) {
            snprintf(json + n, sizeof(json) - (size_t)n, "}");
            jl_obj_t j;
            if (!jl_parse(json, strlen(json), &j)) { printf("Error interno al armar la configuracion.\n"); return 1; }
            cfg_result_t res;
            esp_err_t r = app_settings_apply_json(&j, &res);
            jl_free(&j);
            if (r != ESP_OK) { printf("No se pudo guardar: %s\n", esp_err_to_name(r)); return 1; }
            app_cfg_t c;
            app_settings_get(&c);
            sensor_hub_apply(&c);
            if (res.changes & CFG_CHG_SENSOR) printf("Configuracion aplicada y guardada (el fondo de 'Operacion' queda desactualizado).\n");
            else printf("Sin cambios (valores iguales o fuera de rango).\n");
        }
        app_cfg_t c;
        app_settings_get(&c);
        for (int s2 = 0; s2 < SENS_COUNT; s2++) {
            if (which >= 0 && s2 != which) continue;
            const sensor_cfg_t *sc = &c.sensor[s2];
            printf("%s: ganancia=%u (x%g) ATIME=%u ASTEP=%u -> integracion %.2f ms\n", sname(s2), sc->gain,
                   sc->gain == 0 ? 0.5 : (double)(1u << (sc->gain - 1)), sc->atime, sc->astep, app_settings_tint_ms(sc));
        }
        return 0;
    }
usage:
    printf("Uso: sensor info | sensor read <7343|7341> [prom] | sensor cfg [7343|7341|all] [gain=N] [atime=N] [astep=N]\n"
           "     gain: 0..12 (AS7343) / 0..10 (AS7341), x2^(N-1); integracion = (ATIME+1)(ASTEP+1)*2.78us\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* lecturas: conteos crudos con LED apagado, R, G y B                  */
/* ------------------------------------------------------------------ */

static int cmd_lecturas(int argc, char **argv)
{
    touch();
    /* lecturas [7343|7341|all] [pct=100] [promedios=4] [asentamiento_ms=500] */
    int only = argc > 1 ? parse_sensor(argv[1]) : -1;
    long pct = 100, avg = 4, settle = 500;
    if (only == -2 || (argc > 2 && !parse_int(argv[2], 1, 100, &pct)) || (argc > 3 && !parse_int(argv[3], 1, 32, &avg))
        || (argc > 4 && !parse_int(argv[4], 0, 5000, &settle))) {
        printf("Uso: lecturas [7343|7341|all] [pct_led=100] [promedios=4] [asent_ms=500]\n");
        return 1;
    }
    if (busy_check()) return 1;
    app_cfg_t cfg;
    app_settings_get(&cfg);

    static const char *const EST[4] = { "negro", "R", "G", "B" };
    static uint16_t val[4][STUDY_MAX_CH];
    static bool sat[4];
    static bool okv[4];

    for (int s = 0; s < SENS_COUNT; s++) {
        if (only >= 0 && s != only) continue;
        printf("\n# %s: CONTEOS CRUDOS promediados (%ld lecturas), sin calibracion ni normalizacion.\n", sname(s), avg);
        printf("# gain=%u atime=%u astep=%u | LED al %ld %% de PWM directo (sin linealizacion)%s\n",
               cfg.sensor[s].gain, cfg.sensor[s].atime, cfg.sensor[s].astep, pct,
               pct > cfg.led.max_pct ? " | AVISO: supera el tope led.max_pct, el PWM real es menor" : "");
        for (int e = 0; e < 4; e++) {
            uint8_t v[3] = { 0, 0, 0 };
            if (e > 0) v[e - 1] = (uint8_t)pct;
            led_ctrl_set_raw(v[0], v[1], v[2]);
            vTaskDelay(pdMS_TO_TICKS(settle));
            okv[e] = read_avg(s, (int)avg, val[e], &sat[e]) == ESP_OK;
        }
        led_ctrl_off();
        print_header(s, "estado,saturado");
        for (int e = 0; e < 4; e++) {
            if (!okv[e]) { printf("%s,ERROR_DE_LECTURA\n", EST[e]); continue; }
            printf("%s,%u", EST[e], sat[e] ? 1u : 0u);
            for (int i = 0; i < study_channels(s); i++) printf(",%u", val[e][i]);
            printf("\n");
        }
    }
    printf("\n(Si hay dos sensores y un solo slider: correr 'lecturas 7343' y despues 'lecturas 7341' con el slider en cada posicion.)\n");
    return 0;
}

/* ------------------------------------------------------------------ */
/* meas: barrido de LEDs (casos 1 y 2)                                */
/* ------------------------------------------------------------------ */

#define PLAN_MAX MEAS_PLAN_MAX
#define plan_build meas_plan_build

static int meas_out(void *ctx, const char *str, size_t n)
{
    (void)ctx;
    fwrite(str, 1, n, stdout);
    return 0;
}

static int cmd_meas(int argc, char **argv)
{
    touch();
    if (meas_run_busy()) { printf("Hay un barrido en curso desde la web (pantalla Barridos). Cancelalo ahi primero.\n"); return 1; }
    const char *sub = argc > 1 ? argv[1] : "help";
    static uint8_t col[PLAN_MAX], pwm[PLAN_MAX];

    if (!strcmp(sub, "dump")) {
        esp_err_t r = meas_log_csv(meas_out, NULL);
        if (r != ESP_OK) printf("No hay un barrido en memoria (correr 'meas led').\n");
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "info")) {
        meas_meta_t m;
        if (!meas_log_meta(&m)) { printf("No hay un barrido en memoria.\n"); return 0; }
        printf("Barrido en memoria: %u filas, paso %u %%, %u promedios, hecho a los %u s de arranque. CSV: 'meas dump' o http://<ip>/api/meas/csv\n",
               (unsigned)m.count, m.step_pct, m.avg, (unsigned)m.uptime_s);
        return 0;
    }

    long step = 10;
    if (!strcmp(sub, "plan") || !strcmp(sub, "probe")) {
        if (argc > 2 && !parse_int(argv[2], 1, 50, &step)) { printf("Uso: meas %s [paso_pct=10]\n", sub); return 1; }
        int total = plan_build((int)step, col, pwm);
        bool probe = sub[1] == 'r';
        printf("# secuencia de iluminacion (paso %ld %%): igual a la de 'meas led'\npaso,color,pwm_r,pwm_g,pwm_b\n", step);
        if (!probe) {
            for (int i = 0; i < total; i++)
                printf("%d,%c,%u,%u,%u\n", i + 1, CNAME[col[i]], col[i] == 0 ? pwm[i] : 0, col[i] == 1 ? pwm[i] : 0, col[i] == 2 ? pwm[i] : 0);
            return 0;
        }
        if (busy_check()) return 1;
        printf("# Slider en la SONDA. ENTER = siguiente | b = volver un paso | q = terminar\n");
        char line[16];
        int i = 0;
        while (i < total) {
            uint8_t v[3] = { 0, 0, 0 };
            v[col[i]] = pwm[i];
            led_ctrl_set_raw(v[0], v[1], v[2]);
            char prompt[100];
            snprintf(prompt, sizeof(prompt), "[%d/%d | %c %u%%] capturar en WAVES y ENTER > ", i + 1, total, CNAME[col[i]], pwm[i]);
            if (!ask(prompt, line, sizeof(line)) || line[0] == 'q' || line[0] == 'Q') break;
            if (line[0] == 'b' || line[0] == 'B') { if (i > 0) i--; continue; }
            printf("%d,%c,%u,%u,%u\n", i + 1, CNAME[col[i]], v[0], v[1], v[2]);
            i++;
        }
        led_ctrl_off();
        printf("%s\n", i >= total ? "Secuencia completa (LED apagado)." : "Secuencia interrumpida (LED apagado).");
        return 0;
    }

    if (!strcmp(sub, "led")) {
        /* meas led [paso=10] [7343|7341|both] [promedios=4] [asent_ms=500] */
        long avg = 4, settle = 500;
        int which = -1;
        if ((argc > 2 && !parse_int(argv[2], 1, 50, &step)) || (argc > 3 && (which = parse_sensor(argv[3])) == -2)
            || (argc > 4 && !parse_int(argv[4], 1, 32, &avg)) || (argc > 5 && !parse_int(argv[5], 0, 5000, &settle))) {
            printf("Uso: meas led [paso_pct=10] [7343|7341|both] [promedios=4] [asent_ms=500]\n");
            return 1;
        }
        if (busy_check()) return 1;

        int total = plan_build((int)step, col, pwm);
        app_cfg_t cfg;
        app_settings_get(&cfg);
        meas_meta_t m;
        memset(&m, 0, sizeof(m));
        m.step_pct = (uint8_t)step; m.avg = (uint8_t)avg; m.settle_ms = (uint16_t)settle;
        m.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
        int order[SENS_COUNT], ns = 0;                           /* orden del slider: AS7343 y despues AS7341 */
        for (int s2 = 0; s2 < SENS_COUNT; s2++) {
            if (which >= 0 && s2 != which) continue;
            sensor_info_t si;
            sensor_hub_info(s2, &si);
            if (!si.ok) { printf("%s no responde: se omite.\n", sname(s2)); continue; }
            order[ns++] = s2;
            m.used[s2] = true;
            m.cfg[s2] = cfg.sensor[s2];
        }
        if (!ns) { printf("No hay sensores disponibles.\n"); return 1; }
        if ((long)total * ns > MEAS_MAX_ROWS) { printf("Demasiadas filas (%d): usar un paso mayor.\n", total * ns); return 1; }
        if (meas_log_begin(&m) != ESP_OK) { printf("Sin memoria para el registro.\n"); return 1; }

        printf("Barrido de LEDs: %d pasos por sensor (R, G, B de 0 a 100 %% cada %ld %%), %ld promedios, asentamiento %ld ms.\n", total, step, avg, settle);
        char hb[1100];
        meas_log_format_header(&m, hb, sizeof(hb));
        printf("%s", hb);

        bool cancelled = false;
        char line[16];
        for (int q = 0; q < ns && !cancelled; q++) {
            int s2 = order[q];
            char prompt[110];
            snprintf(prompt, sizeof(prompt), "\n== Poner el slider en %s y presionar ENTER para empezar (q = cancelar) > ", sname(s2));
            if (!ask(prompt, line, sizeof(line)) || line[0] == 'q' || line[0] == 'Q') { cancelled = true; break; }
            for (int i = 0; i < total; i++) {
                uint8_t v[3] = { 0, 0, 0 };
                v[col[i]] = pwm[i];
                led_ctrl_set_raw(v[0], v[1], v[2]);
                vTaskDelay(pdMS_TO_TICKS(settle));
                meas_row_t row;
                memset(&row, 0, sizeof(row));
                row.sensor = (uint8_t)s2; row.color = col[i];
                row.pwm[0] = v[0]; row.pwm[1] = v[1]; row.pwm[2] = v[2];
                bool sat = false;
                esp_err_t r = read_avg(s2, (int)avg, row.v, &sat);
                if (r != ESP_OK) { printf("Error de lectura en %s: %s\n", sname(s2), esp_err_to_name(r)); cancelled = true; break; }
                row.flags = sat ? 1u : 0u;
                meas_log_add(&row);
                char rb[300];
                meas_log_format_row(&m, &row, rb, sizeof(rb));
                printf("%s", rb);
            }
            led_ctrl_off();
        }
        led_ctrl_off();
        meas_meta_t done;
        meas_log_meta(&done);
        printf("\n%s: %u filas guardadas en memoria. Descargar: http://<ip>/api/meas/csv  o  'meas dump'.\n",
               cancelled ? "Barrido interrumpido" : "Barrido completo", (unsigned)done.count);
        return 0;
    }

    printf("Uso:\n"
           "  meas led [paso_pct=10] [7343|7341|both] [prom=4] [asent_ms=500]\n"
           "      Caso 1: R, G y B de 0 a 100 %% en pasos programables, un sensor por vez (el slider se cambia\n"
           "      a mano entre uno y otro). Guarda un CSV con el PWM, las cuentas por canal y las condiciones\n"
           "      de registro (ganancia, ATIME, ASTEP, integracion). Los sensores se configuran con 'sensor cfg'.\n"
           "  meas probe [paso_pct=10]   Caso 2: la misma secuencia, con ENTER en cada paso para medir con la sonda.\n"
           "  meas plan [paso_pct=10]    Lista la secuencia sin encender nada.\n"
           "  meas dump | meas info      CSV del ultimo barrido / resumen.\n"
           "  Caso 3 (monocromador, sin LED): calsens start ... y calsens sweep.\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* calsens: calibracion de sensores con monocromador                  */
/* ------------------------------------------------------------------ */

static void print_point(const cal_point_t *p)
{
    printf("%u,%s,%u", p->nm, sname(p->sensor), p->flags);
    for (int i = 0; i < study_channels(p->sensor); i++) printf(",%u", p->v[i]);
    printf("%s\n", (p->flags & CALP_SAT) ? "  <-- SATURADO" : "");
}

static const char *cal_err(esp_err_t r)
{
    if (r == ESP_ERR_NOT_FOUND) return "no hay sesion (usar 'calsens start' o 'calsens resume')";
    if (r == ESP_ERR_INVALID_STATE) return "hay un estudio en curso";
    if (r == CAL_ERR_CFG_CHANGED) return "cambio la configuracion de sensores durante la sesion";
    if (r == ESP_ERR_INVALID_ARG) return "argumento invalido o sensor fuera de la sesion";
    if (r == ESP_ERR_NO_MEM) return "tabla llena";
    return esp_err_to_name(r);
}

static int cmd_calsens(int argc, char **argv)
{
    touch();
    if (meas_run_busy()) { printf("Hay un barrido en curso desde la web (pantalla Barridos). Cancelalo ahi primero.\n"); return 1; }
    const char *sub = argc > 1 ? argv[1] : "info";

    if (!strcmp(sub, "start")) {
        long a, b, st, mask = 3, avg = 4;
        if (argc < 5 || !parse_int(argv[2], CAL_NM_MIN, CAL_NM_MAX, &a) || !parse_int(argv[3], CAL_NM_MIN, CAL_NM_MAX, &b)
            || !parse_int(argv[4], 1, 500, &st) || b < a || (argc > 5 && !parse_int(argv[5], 1, 3, &mask))
            || (argc > 6 && !parse_int(argv[6], 1, 32, &avg))) {
            printf("Uso: calsens start <desde_nm> <hasta_nm> <paso_nm> [mascara 1=AS7343 2=AS7341 3=ambos] [promedios]\n");
            return 1;
        }
        calsens_params_t p = { .start_nm = (uint16_t)a, .end_nm = (uint16_t)b, .step_nm = (uint16_t)st,
                               .sensor_mask = (uint8_t)mask, .avg = (uint8_t)avg, .ts = 0, .count = 0 };
        esp_err_t r = calsens_start(&p, false);
        if (r == ESP_OK) printf("Sesion iniciada: %ld..%ld nm paso %ld, sensores %ld, %ld promedios.\nSiga con 'calsens sweep' o 'calsens cap <nm>'.\n", a, b, st, mask, avg);
        else printf("Error: %s\n", cal_err(r));
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "resume")) {
        calsens_params_t dummy = { 0 };
        esp_err_t r = calsens_start(&dummy, true);
        printf(r == ESP_OK ? "Sesion retomada desde flash.\n" : "Error: %s\n", cal_err(r));
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "end"))  { calsens_end(); printf("Sesion en RAM cerrada (lo guardado en flash no se toca).\n"); return 0; }
    if (!strcmp(sub, "save")) {
        esp_err_t r = calsens_save();
        printf(r == ESP_OK ? "Tabla guardada en flash.\n" : "Error al guardar: %s\n", esp_err_to_name(r));
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "info")) {
        cal_hdr_t h;
        cal_src_t src = calsens_source();
        if (src == CAL_SRC_NONE || calsens_get_header(&h) != ESP_OK) { printf("No hay tabla (ni en RAM ni en flash).\n"); return 0; }
        printf("Origen: %s | %u..%u nm paso %u | sensores %u | %u promedios | %u puntos\n",
               src == CAL_SRC_RAM ? "sesion en RAM" : "flash", h.start_nm, h.end_nm, h.step_nm, h.sensor_mask, h.avg, (unsigned)h.count);
        return 0;
    }
    if (!strcmp(sub, "dump")) {
        cal_hdr_t h;
        if (calsens_get_header(&h) != ESP_OK) { printf("No hay tabla.\n"); return 1; }
        int want = argc > 2 ? parse_sensor(argv[2]) : -1;
        if (want == -2) { printf("Uso: calsens dump [7343|7341]\n"); return 1; }
        printf("nm,sensor,flags,c0..c13 (nm=0 y flags&1: lectura oscura)\n");
        for (uint32_t i = 0; i < h.count; i++) {
            cal_point_t p;
            if (calsens_get_point(i, &p) != ESP_OK) continue;
            if (want >= 0 && p.sensor != want) continue;
            print_point(&p);
            if ((i & 31) == 31) vTaskDelay(1);
        }
        return 0;
    }
    if (!strcmp(sub, "dark")) {
        int s = parse_sensor(argc > 2 ? argv[2] : "all");
        if (s == -2) { printf("Uso: calsens dark [7343|7341|all]\n"); return 1; }
        cal_hdr_t h;
        if (calsens_get_header(&h) != ESP_OK) { printf("No hay sesion.\n"); return 1; }
        for (int k = 0; k < SENS_COUNT; k++) {
            if ((s >= 0 && k != s) || !((h.sensor_mask >> k) & 1u)) continue;
            cal_point_t p;
            esp_err_t r = calsens_capture(k, true, 0, &p);
            if (r != ESP_OK) { printf("%s: %s\n", sname(k), cal_err(r)); return 1; }
            print_point(&p);
        }
        return 0;
    }
    if (!strcmp(sub, "cap") || !strcmp(sub, "del")) {
        bool del = sub[0] == 'd';
        long nm;
        int s = parse_sensor(argc > 3 ? argv[3] : "all");
        if (argc < 3 || !parse_int(argv[2], CAL_NM_MIN, CAL_NM_MAX, &nm) || s == -2) {
            printf("Uso: calsens %s <nm> [7343|7341|all]\n", sub);
            return 1;
        }
        cal_hdr_t h;
        if (calsens_get_header(&h) != ESP_OK) { printf("No hay sesion.\n"); return 1; }
        for (int k = 0; k < SENS_COUNT; k++) {
            if ((s >= 0 && k != s) || !((h.sensor_mask >> k) & 1u)) continue;
            if (del) { printf("%s %ld nm: %s\n", sname(k), nm, esp_err_to_name(calsens_remove(k, false, (uint16_t)nm))); continue; }
            cal_point_t p;
            esp_err_t r = calsens_capture(k, false, (uint16_t)nm, &p);
            if (r != ESP_OK) { printf("%s: %s\n", sname(k), cal_err(r)); return 1; }
            print_point(&p);
        }
        return 0;
    }
    if (!strcmp(sub, "sweep")) {
        /* calsens sweep [7343|7341|all] [porlambda] [sonda] [desde_nm]
         * Por defecto, UN SENSOR POR VEZ (igual que 'meas led'): se recorren todas las longitudes de onda con el
         * slider en el primer sensor, se pide cambiarlo, y se recorren con el segundo. Sin LED.
         * 'porlambda': en cada longitud de onda se pide AS7343, [sonda] y AS7341 en serpiente ('sonda' incluye la sonda). */
        int only = -1;
        bool bylambda = false, probe = false;
        long from = 0;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "porlambda")) bylambda = true;
            else if (!strcmp(argv[i], "sonda")) { probe = true; bylambda = true; }
            else if (parse_int(argv[i], CAL_NM_MIN, CAL_NM_MAX, &from)) { }
            else if ((only = parse_sensor(argv[i])) == -2) { printf("Uso: calsens sweep [7343|7341|all] [porlambda] [sonda] [desde_nm]\n"); return 1; }
        }
        cal_hdr_t h;
        if (calsens_get_header(&h) != ESP_OK || !calsens_active()) { printf("No hay sesion activa (calsens start / resume).\n"); return 1; }
        if (h.step_nm == 0 || h.end_nm < h.start_nm) { printf("Parametros de sesion invalidos.\n"); return 1; }

        int pos[3], np = 0;                                    /* -1 = sonda */
        if (((h.sensor_mask >> SENS_AS7343) & 1u) && (only < 0 || only == SENS_AS7343)) pos[np++] = SENS_AS7343;
        if (probe && only < 0) pos[np++] = -1;
        if (((h.sensor_mask >> SENS_AS7341) & 1u) && (only < 0 || only == SENS_AS7341)) pos[np++] = SENS_AS7341;
        if (np == 0) { printf("Ningun sensor para recorrer.\n"); return 1; }

        long nwl = (h.end_nm - h.start_nm) / h.step_nm + 1;
        long total = nwl * np;
        long first = from > h.start_nm ? ((from - h.start_nm) / h.step_nm) : 0;     /* longitud de onda inicial */
        long i = bylambda ? first * np : first;
        printf("Barrido %u..%u nm paso %u: %ld pasos, %s.\n", h.start_nm, h.end_nm, h.step_nm, total,
               bylambda ? (np > 1 ? "por longitud de onda, en serpiente" : "un sensor") : "un sensor por vez");
        printf("ENTER = capturar y seguir | s = saltear | b = volver un paso | q = terminar (guarda en flash)\n");

        char line[16];
        int captured = 0, since_save = 0;
        bool warned = false;
        while (i < total) {
            long w, k;
            int p;
            if (bylambda) { w = i / np; k = i % np; p = pos[(w & 1) && np > 1 ? np - 1 - (int)k : (int)k]; }
            else          { w = i % nwl; k = i / nwl; p = pos[k]; }
            unsigned nm = h.start_nm + (unsigned)w * h.step_nm;
            char prompt[110];

            if (!bylambda && (k == 0 ? i == first : w == 0)) {
                /* inicio de la pasada de un sensor: pedir que el slider este en su posicion */
                snprintf(prompt, sizeof(prompt), "== Pasada de %s (%ld pasos): poner el slider en %s y ENTER (q = terminar) > ", sname(p), nwl - first, sname(p));
                if (!ask(prompt, line, sizeof(line)) || line[0] == 'q' || line[0] == 'Q') break;
            }
            if (p < 0) snprintf(prompt, sizeof(prompt), "[%ld/%ld | %u nm] slider en la SONDA: capturar en WAVES y ENTER > ", i + 1, total, nm);
            else       snprintf(prompt, sizeof(prompt), "[%ld/%ld | %u nm | %s] ENTER > ", i + 1, total, nm, sname(p));
            if (!ask(prompt, line, sizeof(line)) || line[0] == 'q' || line[0] == 'Q') break;
            if (line[0] == 'b' || line[0] == 'B') { if (i > 0) i--; continue; }
            if (line[0] == 's' || line[0] == 'S') { i++; continue; }
            if (p >= 0) {
                cal_point_t pt;
                esp_err_t r = calsens_capture(p, false, (uint16_t)nm, &pt);
                if (r != ESP_OK) { printf("%s\n", cal_err(r)); break; }
                print_point(&pt);
                captured++;
                if (++since_save >= 25) {                      /* resguardo periodico en flash */
                    since_save = 0;
                    esp_err_t sr = calsens_save();
                    if (sr == ESP_OK) printf("(tabla guardada en flash)\n");
                    else if (!warned) { warned = true; printf("(no se pudo guardar en flash: %s)\n", esp_err_to_name(sr)); }
                }
            }
            i++;
        }
        esp_err_t sr = calsens_save();
        printf("%s. %d punto(s) capturados en este barrido; %s\n", i >= total ? "Barrido completo" : "Barrido terminado",
               captured, sr == ESP_OK ? "tabla guardada en flash." : "NO se pudo guardar en flash.");
        printf("Archivos CSV por sensor: http://<ip>/api/cal/export?what=as7343  y  ?what=as7341  (o 'calsens dump 7343' / 'calsens dump 7341').\n");
        return 0;
    }
    printf("Uso: calsens start|resume|sweep|cap|dark|del|dump|info|save|end   (calsens sin argumentos: info)\n");
    return 1;
}

/* ------------------------------------------------------------------ */
/* ledcal: curva PWM -> respuesta optica de los LEDs                  */
/* ------------------------------------------------------------------ */

static int color_index(const char *s)
{
    if (!s || s[1]) return -1;
    switch (tolower((unsigned char)s[0])) { case 'r': return 0; case 'g': return 1; case 'b': return 2; default: return -1; }
}

static void ledcal_show_lut(void)
{
    uint8_t inv[3][LED_LUT_POINTS];
    bool en;
    if (!calib_led_get(inv, &en)) { printf("No hay linealizacion guardada.\n"); return; }
    printf("Linealizacion %s. PWM %% para 0,10,...,100 %% de potencia optica:\n", en ? "ACTIVA" : "inactiva");
    for (int c = 0; c < 3; c++) {
        printf("%c:", CNAME[c]);
        for (int k = 0; k < LED_LUT_POINTS; k++) printf(" %u", inv[c][k]);
        printf("\n");
    }
}

static int cmd_ledcal(int argc, char **argv)
{
    touch();
    if (meas_run_busy()) { printf("Hay un barrido en curso desde la web (pantalla Barridos). Cancelalo ahi primero.\n"); return 1; }
    const char *sub = argc > 1 ? argv[1] : "lut";

    if (!strcmp(sub, "lut")) {
        if (argc > 2 && (!strcmp(argv[2], "on") || !strcmp(argv[2], "off"))) {
            esp_err_t r = calib_led_enable(argv[2][1] == 'n');
            printf(r == ESP_OK ? "Linealizacion %s.\n" : "Error: %s (no hay tabla guardada?)\n", r == ESP_OK ? argv[2] : esp_err_to_name(r));
        }
        ledcal_show_lut();
        return 0;
    }
    if (!strcmp(sub, "lutset")) {
        int c = color_index(argc > 2 ? argv[2] : NULL);
        long v[LED_LUT_POINTS];
        bool ok = c >= 0 && argc == 3 + LED_LUT_POINTS;
        for (int k = 0; ok && k < LED_LUT_POINTS; k++) ok = parse_int(argv[3 + k], 0, 100, &v[k]);
        if (!ok) { printf("Uso: ledcal lutset <r|g|b> <11 valores de PWM %% para 0,10,..,100 %% de potencia>\n"); return 1; }
        uint8_t inv[3][LED_LUT_POINTS];
        bool en;
        if (!calib_led_get(inv, &en)) for (int i = 0; i < 3; i++) for (int k = 0; k < LED_LUT_POINTS; k++) inv[i][k] = (uint8_t)(k * 10);
        for (int k = 0; k < LED_LUT_POINTS; k++) inv[c][k] = (uint8_t)v[k];
        esp_err_t r = calib_led_set_lut(inv, true);
        printf("%s\n", r == ESP_OK ? "Linealizacion guardada y activa." : esp_err_to_name(r));
        ledcal_show_lut();
        return r == ESP_OK ? 0 : 1;
    }
    if (!strcmp(sub, "sweep")) {
        /* ledcal sweep <r|g|b|all> [paso=10] [manual|auto] [none|7343|7341] [promedios=2] [asentamiento_ms=400]
         * Por defecto: manual y sin leer los sensores propios (el slider esta en la sonda comercial). */
        const char *cs = argc > 2 ? argv[2] : NULL;
        int only = !cs ? -2 : !strcasecmp(cs, "all") ? -1 : color_index(cs);
        long step = 10, avg = 2, settle = 400;
        bool manual = true;
        int sensor = SENS_AS7343;
        bool none = true;
        if (only == -2 || (argc > 3 && !parse_int(argv[3], 1, 50, &step))) goto usage;
        if (argc > 4) { if (!strcmp(argv[4], "auto")) manual = false; else if (strcmp(argv[4], "manual")) goto usage; }
        if (argc > 5) { if (!strcmp(argv[5], "none")) none = true; else if ((sensor = parse_sensor(argv[5])) < 0) goto usage; else none = false; }
        if (argc > 6 && !parse_int(argv[6], 1, 32, &avg)) goto usage;
        if (argc > 7 && !parse_int(argv[7], 0, 5000, &settle)) goto usage;
        if (busy_check()) return 1;
        if (none && !manual) { printf("Con 'none' el modo debe ser 'manual'.\n"); return 1; }

        static uint8_t sc[3 * 101], sp[3 * 101];
        int total = 0;
        for (int c = 0; c < 3; c++) {
            if (only >= 0 && c != only) continue;
            for (int pwm = 0; pwm <= 100; pwm += (int)step) { sc[total] = (uint8_t)c; sp[total] = (uint8_t)pwm; total++; }
        }
        printf("Barrido de PWM: %d pasos (cada %ld %%), PWM directo sin linealizacion.\n", total, step);
        if (manual) printf("Slider en %s. ENTER = siguiente | b = volver un paso | q = terminar\n", none ? "la SONDA (capturar en WAVES en cada paso)" : sname(sensor));
        if (!none) print_header(sensor, "color,pwm_pct,flags"); else printf("paso,color,pwm_pct\n");

        char line[16];
        int i = 0;
        bool quit = false;
        while (i < total && !quit) {
            uint8_t v[3] = { 0, 0, 0 };
            v[sc[i]] = sp[i];
            led_ctrl_set_raw(v[0], v[1], v[2]);
            if (manual) {
                char prompt[100];
                snprintf(prompt, sizeof(prompt), "[%d/%d | %c %u%%] %s y ENTER > ", i + 1, total, CNAME[sc[i]], sp[i],
                         none ? "capturar en WAVES" : "leer");
                if (!ask(prompt, line, sizeof(line)) || line[0] == 'q' || line[0] == 'Q') break;
                if (line[0] == 'b' || line[0] == 'B') { if (i > 0) i--; continue; }
            } else {
                vTaskDelay(pdMS_TO_TICKS(settle));
            }
            if (none) { printf("%d,%c,%u\n", i + 1, CNAME[sc[i]], sp[i]); i++; continue; }
            if (manual) vTaskDelay(pdMS_TO_TICKS(settle));
            uint16_t val[STUDY_MAX_CH];
            bool sat = false;
            esp_err_t r = read_avg(sensor, (int)avg, val, &sat);
            if (r != ESP_OK) { printf("Error de lectura: %s\n", esp_err_to_name(r)); quit = true; break; }
            printf("%c,%u,%u", CNAME[sc[i]], sp[i], sat ? CALP_SAT : 0);
            for (int k = 0; k < study_channels(sensor); k++) printf(",%u", val[k]);
            printf("\n");
            i++;
        }
        led_ctrl_off();
        printf("%s\n", i >= total ? "Barrido completo (LED apagado)." : "Barrido interrumpido (LED apagado).");
        return 0;
    }
usage:
    printf("Uso:\n"
           "  ledcal sweep <r|g|b|all> [paso%%=10] [manual|auto] [none|7343|7341] [promedios=2] [asent_ms=400]\n"
           "      por defecto manual + none: el LED queda fijo en cada paso hasta ENTER (slider en la sonda).\n"
           "      auto: avanza solo y lee los sensores propios; b vuelve un paso, q termina.\n"
           "  ledcal lut [on|off]       muestra/activa/desactiva la linealizacion guardada\n"
           "  ledcal lutset <r|g|b> <11 valores>  guarda la fila de la LUT de un color\n");
    return 1;
}

/* ------------------------------------------------------------------ */

static void reg(const char *name, const char *help, esp_console_cmd_func_t fn)
{
    esp_console_cmd_t c = { .command = name, .help = help, .hint = NULL, .func = fn };
    esp_err_t r = esp_console_cmd_register(&c);
    if (r != ESP_OK) ESP_LOGE(TAG, "No se pudo registrar '%s': %s", name, esp_err_to_name(r));
}

esp_err_t console_cli_start(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t rc = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    rc.prompt = "espectro> ";
    rc.max_cmdline_length = 160;
    rc.task_stack_size = 8192;

    esp_err_t r;
#if CONFIG_ESP_CONSOLE_UART_DEFAULT || CONFIG_ESP_CONSOLE_UART_CUSTOM
    esp_console_dev_uart_config_t hw = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    r = esp_console_new_repl_uart(&hw, &rc, &repl);
#elif CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t hw = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    r = esp_console_new_repl_usb_serial_jtag(&hw, &rc, &repl);
#else
    ESP_LOGW(TAG, "Consola serie no disponible con esta configuracion de consola");
    return ESP_ERR_NOT_SUPPORTED;
#endif
    if (r != ESP_OK) { ESP_LOGE(TAG, "REPL: %s", esp_err_to_name(r)); return r; }

    esp_console_register_help_command();
    reg("status", "Estado general: Wi-Fi, sensores, LED, calibracion", cmd_status);
    reg("wifi",   "Wi-Fi: status|list|scan|add <ssid> [clave]|del <ssid>|connect <ssid>|ap", cmd_wifi);
    reg("led",    "LED: led <r> <g> <b> | led raw <r> <g> <b> | led off", cmd_led);
    reg("sensor", "Sensores: sensor info | sensor read <7343|7341> [promedios]", cmd_sensor);
    reg("lecturas", "Conteos crudos (negro, R, G, B) de los sensores: lecturas [7343|7341|all] [pct] [prom] [asent_ms]", cmd_lecturas);
    reg("meas",   "Barrido de LEDs: meas led|probe|plan|dump|info (casos 1 y 2)", cmd_meas);
    reg("calsens","Calibracion de sensores con monocromador: start|resume|sweep|cap|dark|del|dump|info|save|end", cmd_calsens);
    reg("ledcal", "Curva de los LEDs: sweep <r|g|b|all> ... | lut [on|off] | lutset", cmd_ledcal);
    reg("reboot", "Reinicia el equipo", cmd_reboot);

    printf("\nConsola lista. Escriba 'help' para ver los comandos.\n");
    return esp_console_start_repl(repl);
}
