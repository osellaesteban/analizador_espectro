#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "i2c_master_mgr.h"
#include "tca9548a.h"
#include "spectral_sensor_if.h"
#include "as7341.h"
#include "as7343.h"

static const char *TAG = "FASE3_WEB";

// --- Estructura Global de Datos Espectrales ---
typedef struct {
    uint16_t as7341[10];
    uint8_t  as7341_count;
    uint16_t as7343[14];
    uint8_t  as7343_count;
    SemaphoreHandle_t mutex;
} sensor_data_store_t;

static sensor_data_store_t g_sensor_data;

// --- Interfaz Web Integrada (HTML + CSS + JavaScript) ---
// --- Interfaz Web Integrada Completa con Longitudes de Onda y Colores Espectrales ---
static const char html_page[] = 
"<!DOCTYPE html><html><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width, initial-scale=1'>"
"<title>Analizador Espectral ESP32-C6</title>"
"<style>"
"body { font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif; background: #0f111a; color: #eceff4; margin: 0; padding: 20px; }"
"h1 { text-align: center; color: #00e676; margin-bottom: 25px; font-weight: 600; }"
".card { background: #1a1d2e; padding: 20px; border-radius: 12px; margin-bottom: 25px; border: 1px solid #2e3440; box-shadow: 0 8px 16px rgba(0,0,0,0.4); }"
"h2 { margin-top: 0; font-size: 1.1rem; color: #88c0d0; border-bottom: 1px solid #2e3440; padding-bottom: 10px; }"
".bar-container { display: flex; align-items: flex-end; height: 220px; gap: 8px; padding-top: 20px; overflow-x: auto; }"
".bar-col { flex: 1; min-width: 45px; display: flex; flex-direction: column; align-items: center; height: 100%; justify-content: flex-end; }"
".bar { width: 100%; border-radius: 4px 4px 0 0; transition: height 0.3s ease; min-height: 2px; box-shadow: 0 0 8px rgba(255,255,255,0.1); }"
".bar-val { font-size: 11px; margin-bottom: 6px; color: #d8dee9; font-weight: bold; }"
".bar-lbl { font-size: 11px; margin-top: 8px; color: #e5e9f0; text-align: center; font-weight: 500; }"
".bar-sub { font-size: 9px; color: #4c566a; display: block; }"
"</style></head><body>"
"<h1>Analizador Espectral ESP32-C6</h1>"
"<div class='card'><h2>AS7341 — Espectro Visible (10 Canales)</h2><div id='as7341' class='bar-container'></div></div>"
"<div class='card'><h2>AS7343 — Espectro Extendido / NIR (14 Canales)</h2><div id='as7343' class='bar-container'></div></div>"
"<script>"
"const AS7341_META = ["
"  { lbl: '415nm', sub: 'F1', col: '#7b2cbf' },"
"  { lbl: '445nm', sub: 'F2', col: '#3a86ff' },"
"  { lbl: '480nm', sub: 'F3', col: '#00b4d8' },"
"  { lbl: '515nm', sub: 'F4', col: '#06d6a0' },"
"  { lbl: '555nm', sub: 'F5', col: '#70e000' },"
"  { lbl: '590nm', sub: 'F6', col: '#ffd166' },"
"  { lbl: '630nm', sub: 'F7', col: '#ff6b35' },"
"  { lbl: '680nm', sub: 'F8', col: '#d62828' },"
"  { lbl: 'Clear', sub: 'CLR', col: '#e0e1dd' },"
"  { lbl: '910nm', sub: 'NIR', col: '#9d4edd' }"
"];"
"const AS7343_META = ["
"  { lbl: '405nm', sub: 'F1', col: '#5a189a' },"
"  { lbl: '425nm', sub: 'F2', col: '#480ca8' },"
"  { lbl: '450nm', sub: 'F3', col: '#3f37c9' },"
"  { lbl: '475nm', sub: 'F4', col: '#0077b6' },"
"  { lbl: '515nm', sub: 'F5', col: '#0096c7' },"
"  { lbl: '555nm', sub: 'F6', col: '#52b788' },"
"  { lbl: '600nm', sub: 'F7', col: '#e9c46a' },"
"  { lbl: '640nm', sub: 'F8', col: '#f4a261' },"
"  { lbl: '690nm', sub: 'F9', col: '#e76f51' },"
"  { lbl: '450nm', sub: 'FZ', col: '#4895ef' },"
"  { lbl: '555nm', sub: 'FY', col: '#70e000' },"
"  { lbl: '600nm', sub: 'FX', col: '#ff9f1c' },"
"  { lbl: 'Clear', sub: 'CLR', col: '#e0e1dd' },"
"  { lbl: '850nm', sub: 'NIR', col: '#7209b7' }"
"];"
"async function updateData() {"
"  try {"
"    const res = await fetch('/api/data');"
"    const data = await res.json();"
"    renderChart('as7341', data.as7341, AS7341_META);"
"    renderChart('as7343', data.as7343, AS7343_META);"
"  } catch(e) { console.error(e); }"
"}"
"function renderChart(id, arr, meta) {"
"  const container = document.getElementById(id);"
"  container.innerHTML = '';"
"  const max = Math.max(...arr, 1);"
"  arr.forEach((v, i) => {"
"    const m = meta[i] || { lbl: 'CH' + (i+1), sub: '', col: '#29b6f6' };"
"    const pct = (v / max) * 100;"
"    container.innerHTML += `<div class='bar-col'>"
"      <span class='bar-val'>${v}</span>"
"      <div class='bar' style='height:${pct}%; background:${m.col};'></div>"
"      <span class='bar-lbl'>${m.lbl}<span class='bar-sub'>${m.sub}</span></span>"
"    </div>`;"
"  });"
"}"
"setInterval(updateData, 800);"
"updateData();"
"</script></body></html>";

// --- Endpoint HTTP GET / ---
static esp_err_t root_get_handler(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, html_page, HTTPD_RESP_USE_STRLEN);
}

// --- Endpoint HTTP GET /api/data ---
static esp_err_t api_data_get_handler(httpd_req_t *req) {
    char json_response[512];
    
    xSemaphoreTake(g_sensor_data.mutex, portMAX_DELAY);
    
    int offset = snprintf(json_response, sizeof(json_response), "{\"as7341\":[");
    for (int i = 0; i < g_sensor_data.as7341_count; i++) {
        offset += snprintf(json_response + offset, sizeof(json_response) - offset, 
                           "%d%s", g_sensor_data.as7341[i], (i < g_sensor_data.as7341_count - 1) ? "," : "");
    }
    
    offset += snprintf(json_response + offset, sizeof(json_response) - offset, "],\"as7343\":[");
    for (int i = 0; i < g_sensor_data.as7343_count; i++) {
        offset += snprintf(json_response + offset, sizeof(json_response) - offset, 
                           "%d%s", g_sensor_data.as7343[i], (i < g_sensor_data.as7343_count - 1) ? "," : "");
    }
    snprintf(json_response + offset, sizeof(json_response) - offset, "]}");
    
    xSemaphoreGive(g_sensor_data.mutex);

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json_response, HTTPD_RESP_USE_STRLEN);
}

// --- Iniciar Servidor Web ---
static void start_webserver(void) {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    httpd_handle_t server = NULL;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t uri_root = { .uri = "/", .method = HTTP_GET, .handler = root_get_handler };
        httpd_uri_t uri_data = { .uri = "/api/data", .method = HTTP_GET, .handler = api_data_get_handler };
        
        httpd_register_uri_handler(server, &uri_root);
        httpd_register_uri_handler(server, &uri_data);
        ESP_LOGI(TAG, "Servidor Web iniciado con exito.");
    }
}

// --- Manejador de Eventos Wi-Fi ---
static void wifi_event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data) {
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "Conexion Wi-Fi perdida. Reintentando...");
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "===============================================");
        ESP_LOGI(TAG, "Conectado a Wi-Fi. IP asignada: " IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "Abrir en el navegador: http://" IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "===============================================");
        start_webserver();
    }
}

// --- Inicialización Wi-Fi STA ---
static void wifi_init_sta(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, &instance_got_ip));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

// --- Tarea de Lectura Continuada de Sensores ---
static void sensor_reading_task(void *pvParameters) {
    tca9548a_dev_t mux_dev;
    ESP_ERROR_CHECK(tca9548a_init(&mux_dev, TCA9548A_I2C_ADDR, I2C_MASTER_FREQ_HZ));

    i2c_master_dev_handle_t sensor_i2c_handle = NULL;
    ESP_ERROR_CHECK(hal_i2c_add_device(AS7341_I2C_ADDR, I2C_MASTER_FREQ_HZ, &sensor_i2c_handle));

    spectral_sensor_dev_t dev_as7341, dev_as7343;
    as7341_create(&dev_as7341, sensor_i2c_handle, MUX_CHAN_AS7341);
    as7343_create(&dev_as7343, sensor_i2c_handle, MUX_CHAN_AS7343);

    spectral_config_t cfg = { .gain = SPECTRAL_GAIN_16X, .atime = 29, .astep = 599 };

    tca9548a_select_channel(&mux_dev, dev_as7341.mux_channel);
    spectral_sensor_init(&dev_as7341);
    spectral_sensor_configure(&dev_as7341, &cfg);

    tca9548a_select_channel(&mux_dev, dev_as7343.mux_channel);
    spectral_sensor_init(&dev_as7343);
    spectral_sensor_configure(&dev_as7343, &cfg);

    uint16_t temp_buf[14];
    uint8_t count = 0;

    while (1) {
        // Leer AS7341
        tca9548a_select_channel(&mux_dev, dev_as7341.mux_channel);
        if (spectral_sensor_read(&dev_as7341, temp_buf, 10, &count) == ESP_OK) {
            xSemaphoreTake(g_sensor_data.mutex, portMAX_DELAY);
            memcpy(g_sensor_data.as7341, temp_buf, count * sizeof(uint16_t));
            g_sensor_data.as7341_count = count;
            xSemaphoreGive(g_sensor_data.mutex);
        }

        // Leer AS7343
        tca9548a_select_channel(&mux_dev, dev_as7343.mux_channel);
        if (spectral_sensor_read(&dev_as7343, temp_buf, 14, &count) == ESP_OK) {
            xSemaphoreTake(g_sensor_data.mutex, portMAX_DELAY);
            memcpy(g_sensor_data.as7343, temp_buf, count * sizeof(uint16_t));
            g_sensor_data.as7343_count = count;
            xSemaphoreGive(g_sensor_data.mutex);
        }

        vTaskDelay(pdMS_TO_TICKS(500)); // Muestreo cada 500 ms
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "Iniciando Analizador Espectral - Fase 3");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    g_sensor_data.mutex = xSemaphoreCreateMutex();
    
    // Inicializar I2C Maestro
    ESP_ERROR_CHECK(hal_i2c_master_init(I2C_MASTER_SDA_IO, I2C_MASTER_SCL_IO, I2C_MASTER_NUM, I2C_MASTER_FREQ_HZ));

    // Iniciar tarea de lectura de hardware
    xTaskCreate(sensor_reading_task, "sensor_task", 4096, NULL, 5, NULL);

    // Conectar a Wi-Fi (al obtener IP, se inicia el servidor Web)
    wifi_init_sta();
}