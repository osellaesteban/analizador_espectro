#include "wifi_manager.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "WIFI_MGR";

#define CONNECT_TIMEOUT_MS   12000
#define CONNECT_RETRIES      10      /* intentos por red cuando el rechazo parece transitorio */
#define RETRY_DELAY_MS       800
#define AP_OFF_DELAY_MS      60000
#define AP_RETRY_PERIOD_MS   60000
#define WIFI_POWER_SAVE      1       /* MIN_MODEM en modo STA puro (bateria) */

#define BIT_GOT_IP  BIT0
#define BIT_FAIL    BIT1

typedef enum { CMD_BOOT, CMD_CONNECT, CMD_AP_OFF, CMD_LOST, CMD_FORCE_AP } cmd_type_t;
typedef struct { cmd_type_t type; char ssid[SSID_LEN]; } cmd_t;

static EventGroupHandle_t s_bits;
static QueueHandle_t      s_queue;
static SemaphoreHandle_t  s_mu;          /* protege los campos de estado */
static esp_netif_t       *s_sta_netif;
static esp_netif_t       *s_ap_netif;
static wifi_ip_cb_t       s_ip_cb;

static app_cfg_t s_cfg;
static bool      s_inited;
static bool      s_sta_connected;
static bool      s_connecting;           /* intento de conexion en curso */
static bool      s_ap_active;
static char      s_ssid[SSID_LEN];
static char      s_ip[16];
static TickType_t s_ap_off_at;           /* 0 = sin programar */
static volatile bool s_force_req;        /* pedido de AP forzado: cortar los intentos en curso */
static bool      s_force_ap;             /* AP forzado (boton): sin reintentos ni apagado automatico */
static volatile int  s_last_reason;      /* ultimo motivo de desconexion (WIFI_REASON_*) */
static volatile bool s_quiet;            /* desconexion provocada por nosotros: no es una perdida */

/* ------------------------------------------------------------------ */
/* Eventos                                                            */
/* ------------------------------------------------------------------ */

static const char *reason_text(int r)
{
    switch (r) {
    case 2:   return "autenticacion vencida: el AP no respondio o la rechazo";
    case 4:   return "asociacion vencida";
    case 5:   return "el AP no tiene lugar para mas clientes";
    case 6: case 7: return "trama de clase invalida";
    case 8:   return "el AP te desasocio";
    case 15:  return "handshake de 4 vias vencido: clave incorrecta o mala senal";
    case 23:  return "autenticacion 802.1X fallida (red empresarial?)";
    case 201: return "no se encontro el AP";
    case 202: return "autenticacion fallida: clave incorrecta o filtrado por MAC";
    case 203: return "asociacion rechazada por el AP";
    case 204: return "handshake vencido";
    case 205: return "conexion fallida";
    case 210: case 211: case 212: return "modo de seguridad no compatible";
    default:  return "ver WIFI_REASON_* de ESP-IDF";
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        switch (id) {
        case WIFI_EVENT_STA_DISCONNECTED: {
            const wifi_event_sta_disconnected_t *d = data;
            if (!s_quiet) s_last_reason = d->reason;
            if (!s_quiet) ESP_LOGW(TAG, "Desconectado/rechazado: motivo %d (%s)", d->reason, reason_text(d->reason));
            bool was_up, connecting;
            xSemaphoreTake(s_mu, portMAX_DELAY);
            connecting = s_connecting;
            was_up = s_sta_connected;
            s_sta_connected = false;
            s_ip[0] = '\0';
            xSemaphoreGive(s_mu);
            if (s_quiet) {
                /* desconexion intencional */
            } else if (connecting) {
                xEventGroupSetBits(s_bits, BIT_FAIL);
            } else if (was_up) {
                ESP_LOGW(TAG, "Conexion perdida");
                cmd_t c = { .type = CMD_LOST };
                xQueueSend(s_queue, &c, 0);
            }
            break;
        }
        case WIFI_EVENT_AP_START:
            xSemaphoreTake(s_mu, portMAX_DELAY); s_ap_active = true; xSemaphoreGive(s_mu);
            break;
        case WIFI_EVENT_AP_STOP:
            xSemaphoreTake(s_mu, portMAX_DELAY); s_ap_active = false; xSemaphoreGive(s_mu);
            break;
        default: break;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        xSemaphoreTake(s_mu, portMAX_DELAY);
        s_sta_connected = true;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        xSemaphoreGive(s_mu);
        ESP_LOGI(TAG, "IP: %s", s_ip);
        xEventGroupSetBits(s_bits, BIT_GOT_IP);
        if (s_ip_cb) s_ip_cb();
    }
}

/* ------------------------------------------------------------------ */
/* Operaciones (solo desde la tarea administradora)                   */
/* ------------------------------------------------------------------ */

static void apply_ap_config(void)
{
    wifi_config_t ap = { 0 };
    strlcpy((char *)ap.ap.ssid, s_cfg.ap_ssid, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = (uint8_t)strlen(s_cfg.ap_ssid);
    if (strlen(s_cfg.ap_pass) >= 8) {
        strlcpy((char *)ap.ap.password, s_cfg.ap_pass, sizeof(ap.ap.password));
        ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    } else {
        ap.ap.authmode = WIFI_AUTH_OPEN;
    }
    ap.ap.max_connection = 4;
    ap.ap.channel = 1;
    esp_wifi_set_config(WIFI_IF_AP, &ap);
}

static void ensure_ap(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool active = s_ap_active;
    xSemaphoreGive(s_mu);
    s_ap_off_at = 0;
    if (active) return;

    ESP_LOGW(TAG, "Levantando AP propio \"%s\"", s_cfg.ap_ssid);
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    apply_ap_config();
}

static void ap_off(void)
{
    s_ap_off_at = 0;
    ESP_LOGI(TAG, "Apagando AP propio");
    esp_wifi_set_mode(WIFI_MODE_STA);
#if WIFI_POWER_SAVE
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#endif
}

static bool connect_once(const saved_net_t *net)
{
    s_quiet = true;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    s_quiet = false;
    xEventGroupClearBits(s_bits, BIT_GOT_IP | BIT_FAIL);
    s_last_reason = 0;

    wifi_config_t sta = { 0 };
    strlcpy((char *)sta.sta.ssid, net->ssid, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, net->pass, sizeof(sta.sta.password));
    sta.sta.threshold.authmode = net->pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &sta);

    xSemaphoreTake(s_mu, portMAX_DELAY); s_connecting = true; xSemaphoreGive(s_mu);
    esp_err_t r = esp_wifi_connect();
    EventBits_t bits = 0;
    if (r == ESP_OK) {
        bits = xEventGroupWaitBits(s_bits, BIT_GOT_IP | BIT_FAIL, pdFALSE, pdFALSE,
                                   pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
    }
    xSemaphoreTake(s_mu, portMAX_DELAY); s_connecting = false; xSemaphoreGive(s_mu);
    return (bits & BIT_GOT_IP) != 0;
}

/* Reintenta CONNECT_RETRIES veces cuando el rechazo puede ser transitorio (el AP no contesto la
 * autenticacion/asociacion). No reintenta si la red no esta (201) ni con clave incorrecta (202, 15). */
static bool connect_one(const saved_net_t *net)
{
    ESP_LOGI(TAG, "Probando red \"%s\"", net->ssid);

    bool ok = false;
    for (int attempt = 1; attempt <= CONNECT_RETRIES && !ok; attempt++) {
        if (attempt > 1) ESP_LOGW(TAG, "Reintento %d/%d", attempt, CONNECT_RETRIES);
        ok = connect_once(net);
        if (ok) break;
        int r = s_last_reason;
        bool transient = (r == 2 || r == 4 || r == 5 || r == 203 || r == 205);
        if (!transient || s_force_req) break;
        vTaskDelay(pdMS_TO_TICKS(RETRY_DELAY_MS));
    }

    if (ok) {
        xSemaphoreTake(s_mu, portMAX_DELAY);
        strlcpy(s_ssid, net->ssid, sizeof(s_ssid));
        xSemaphoreGive(s_mu);
        app_settings_net_set_last(net->ssid);
        ESP_LOGI(TAG, "Conectado a \"%s\"", net->ssid);
        return true;
    }
    ESP_LOGW(TAG, "No se pudo conectar a \"%s\"", net->ssid);
    esp_wifi_disconnect();
    return false;
}

/* Prueba todas las guardadas, la ultima exitosa primero. */
static bool try_saved(void)
{
    saved_net_t nets[NET_MAX];
    int n = app_settings_nets_get(nets);
    for (int pass = 0; pass < 2; pass++) {              /* pass 0: ultima; pass 1: el resto */
        for (int i = 0; i < n; i++) {
            if (s_force_req) return false;
            if ((pass == 0) != nets[i].last) continue;
            if (connect_one(&nets[i])) return true;
        }
    }
    return false;
}

static void after_connected(void)
{
    s_force_ap = false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool ap = s_ap_active;
    xSemaphoreGive(s_mu);
    if (ap) {
        s_ap_off_at = xTaskGetTickCount() + pdMS_TO_TICKS(AP_OFF_DELAY_MS);
        ESP_LOGI(TAG, "AP se apagara en %d s", AP_OFF_DELAY_MS / 1000);
    } else {
#if WIFI_POWER_SAVE
        esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#endif
    }
}

/* Corta la STA y deja solo el AP propio, esperando un cliente. */
static void do_force_ap(void)
{
    ESP_LOGW(TAG, "AP forzado: se corta la red Wi-Fi y se espera un cliente");
    s_quiet = true;
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(300));
    s_quiet = false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_sta_connected = false; s_connecting = false; s_ip[0] = '\0';
    xSemaphoreGive(s_mu);
    s_force_ap = true;
    s_force_req = false;
    ensure_ap();
}

static void do_boot(void)
{
    if (s_force_ap) return;
    if (try_saved()) after_connected();
    else ensure_ap();
}

static void manager_task(void *arg)
{
    (void)arg;
    TickType_t last_retry = xTaskGetTickCount();

    for (;;) {
        cmd_t c;
        if (xQueueReceive(s_queue, &c, pdMS_TO_TICKS(1000)) == pdTRUE) {
            switch (c.type) {
            case CMD_BOOT:
                do_boot();
                break;
            case CMD_LOST:
                vTaskDelay(pdMS_TO_TICKS(2000));
                do_boot();
                break;
            case CMD_CONNECT: {
                s_force_ap = false;
                saved_net_t nets[NET_MAX];
                int n = app_settings_nets_get(nets);
                bool done = false;
                for (int i = 0; i < n && !done; i++) {
                    if (strcmp(nets[i].ssid, c.ssid) == 0) {
                        done = true;
                        if (connect_one(&nets[i])) after_connected();
                        else ensure_ap();
                    }
                }
                break;
            }
            case CMD_AP_OFF:
                ap_off();
                break;
            case CMD_FORCE_AP:
                do_force_ap();
                break;
            }
            last_retry = xTaskGetTickCount();
            continue;
        }

        /* Supervision periodica */
        TickType_t now = xTaskGetTickCount();
        xSemaphoreTake(s_mu, portMAX_DELAY);
        bool conn = s_sta_connected, ap = s_ap_active;
        xSemaphoreGive(s_mu);

        if (s_force_ap) continue;                       /* AP forzado: no apagar ni reintentar */
        if (conn && ap && s_ap_off_at && (int32_t)(now - s_ap_off_at) >= 0) {
            ap_off();
        } else if (!conn && ap && (now - last_retry) >= pdMS_TO_TICKS(AP_RETRY_PERIOD_MS)) {
            last_retry = now;
            wifi_sta_list_t list = { 0 };
            if (esp_wifi_ap_get_sta_list(&list) == ESP_OK && list.num == 0) {
                saved_net_t tmp[NET_MAX];
                if (app_settings_nets_get(tmp) > 0 && try_saved()) after_connected();
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* API                                                                */
/* ------------------------------------------------------------------ */

esp_err_t wifi_manager_init(const app_cfg_t *cfg)
{
    if (!cfg) return ESP_ERR_INVALID_ARG;
    if (s_inited) return ESP_OK;
    s_cfg = *cfg;

    s_bits = xEventGroupCreate();
    s_queue = xQueueCreate(4, sizeof(cmd_t));
    s_mu = xSemaphoreCreateMutex();
    if (!s_bits || !s_queue || !s_mu) return ESP_ERR_NO_MEM;

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t r = esp_event_loop_create_default();
    if (r != ESP_OK && r != ESP_ERR_INVALID_STATE) return r;

    s_sta_netif = esp_netif_create_default_wifi_sta();
    s_ap_netif = esp_netif_create_default_wifi_ap();
    esp_netif_set_hostname(s_sta_netif, s_cfg.hostname);

    wifi_init_config_t wc = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wc));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);          /* las credenciales viven en app_settings */

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    if (xTaskCreate(manager_task, "wifi_mgr", 4096, NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    s_inited = true;
    return ESP_OK;
}

esp_err_t wifi_manager_start(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    cmd_t c = { .type = CMD_BOOT };
    return xQueueSend(s_queue, &c, 0) == pdTRUE ? ESP_OK : ESP_FAIL;
}

esp_err_t wifi_manager_connect(const char *ssid)
{
    if (!s_inited || !ssid) return ESP_ERR_INVALID_STATE;
    saved_net_t nets[NET_MAX];
    int n = app_settings_nets_get(nets);
    bool found = false;
    for (int i = 0; i < n; i++) if (strcmp(nets[i].ssid, ssid) == 0) found = true;
    if (!found) return ESP_ERR_NOT_FOUND;

    cmd_t c = { .type = CMD_CONNECT };
    strlcpy(c.ssid, ssid, sizeof(c.ssid));
    return xQueueSend(s_queue, &c, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

void wifi_manager_get_info(wifi_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_inited) return;

    xSemaphoreTake(s_mu, portMAX_DELAY);
    out->connected = s_sta_connected;
    out->connecting = s_connecting;
    out->ap_active = s_ap_active;
    if (s_sta_connected) {
        strlcpy(out->ssid, s_ssid, sizeof(out->ssid));
        strlcpy(out->ip, s_ip, sizeof(out->ip));
    }
    strlcpy(out->ap_ssid, s_cfg.ap_ssid, sizeof(out->ap_ssid));
    bool ap = s_ap_active, conn = s_sta_connected;
    xSemaphoreGive(s_mu);

    if (conn) {
        wifi_ap_record_t rec;
        if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) out->rssi = rec.rssi;
    }
    if (ap) {
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(s_ap_netif, &ip) == ESP_OK) {
            snprintf(out->ap_ip, sizeof(out->ap_ip), IPSTR, IP2STR(&ip.ip));
        }
        wifi_sta_list_t list = { 0 };
        if (esp_wifi_ap_get_sta_list(&list) == ESP_OK) out->ap_clients = (uint8_t)list.num;
    }
}

int wifi_manager_scan(wifi_scan_entry_t *out, int max)
{
    if (!s_inited || !out || max <= 0) return -1;

    wifi_scan_config_t sc = { 0 };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return -1;

    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num > 24) num = 24;
    wifi_ap_record_t *recs = calloc(num ? num : 1, sizeof(*recs));
    if (!recs) return -1;
    esp_wifi_scan_get_ap_records(&num, recs);

    int n = 0;
    for (int i = 0; i < num; i++) {
        const char *ssid = (const char *)recs[i].ssid;
        if (!ssid[0]) continue;
        int dup = -1;
        for (int k = 0; k < n; k++) if (strcmp(out[k].ssid, ssid) == 0) { dup = k; break; }
        if (dup >= 0) {
            if (recs[i].rssi > out[dup].rssi) out[dup].rssi = recs[i].rssi;
            continue;
        }
        if (n >= max) continue;
        strlcpy(out[n].ssid, ssid, sizeof(out[n].ssid));
        out[n].rssi = recs[i].rssi;
        out[n].secure = recs[i].authmode != WIFI_AUTH_OPEN;
        n++;
    }
    free(recs);

    for (int a = 1; a < n; a++) {                      /* mas fuerte primero */
        wifi_scan_entry_t t = out[a];
        int b = a - 1;
        while (b >= 0 && out[b].rssi < t.rssi) { out[b + 1] = out[b]; b--; }
        out[b + 1] = t;
    }
    return n;
}

esp_err_t wifi_manager_update_config(const app_cfg_t *cfg)
{
    if (!s_inited || !cfg) return ESP_ERR_INVALID_STATE;
    bool ap_changed = strcmp(cfg->ap_ssid, s_cfg.ap_ssid) != 0 || strcmp(cfg->ap_pass, s_cfg.ap_pass) != 0;
    s_cfg = *cfg;
    esp_netif_set_hostname(s_sta_netif, s_cfg.hostname);
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool ap = s_ap_active;
    xSemaphoreGive(s_mu);
    if (ap && ap_changed) apply_ap_config();
    return ESP_OK;
}

esp_err_t wifi_manager_force_ap(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    s_force_req = true;
    xEventGroupSetBits(s_bits, BIT_FAIL);                /* corta un intento de conexion en curso */
    cmd_t c = { .type = CMD_FORCE_AP };
    if (xQueueSend(s_queue, &c, 0) != pdTRUE) { s_force_req = false; return ESP_FAIL; }
    return ESP_OK;
}

bool wifi_manager_ap_forced(void) { return s_force_ap; }

void wifi_manager_set_ip_callback(wifi_ip_cb_t cb) { s_ip_cb = cb; }

bool wifi_manager_is_connected(void)
{
    if (!s_inited) return false;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    bool c = s_sta_connected;
    xSemaphoreGive(s_mu);
    return c;
}
