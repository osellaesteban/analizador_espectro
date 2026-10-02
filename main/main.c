#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "mdns.h"
#include "driver/i2c_master.h"
#include "keys.h"
// --- CONFIGURACIÓN WI-FI ---

#define MDNS_HOSTNAME  "aguaspectra"

// --- CONFIGURACIÓN I2C ---
#define I2C_MASTER_SDA_IO 6
#define I2C_MASTER_SCL_IO 7
#define TCA9548A_ADDR     0x70
#define SENSOR_I2C_ADDR   0x39

// Registros ams OSRAM
#define REG_ENABLE        0x80
#define REG_ATIME         0x81
#define REG_AGAIN         0xAA
#define REG_STATUS        0x93
#define REG_CH0_DATA_L    0x95

static const char *TAG = "SPECTRA_WEB";
static httpd_handle_t server = NULL;

// Buffers globales para almacenar lecturas
static uint16_t latest_as7341[6] = {0};
static uint16_t latest_as7343[6] = {0};

static i2c_master_dev_handle_t tca_handle = NULL;
static i2c_master_dev_handle_t sensor_handle = NULL;

static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0

static void event_handler(void* arg, esp_event_base_t event_base, int32_t event_id, void* event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "Conectado a Wi-Fi! IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

void wifi_init_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, &instance_got_ip));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_ERROR_CHECK(mdns_init());
    ESP_ERROR_CHECK(mdns_hostname_set(MDNS_HOSTNAME));
    ESP_ERROR_CHECK(mdns_instance_name_set("Analizador de Espectro AguaSpectra"));
}

// --- DRIVER I2C ---
esp_err_t tca_select_channel(uint8_t channel)
{
    if (channel > 7) return ESP_ERR_INVALID_ARG;
    uint8_t mask = (1 << channel);
    return i2c_master_transmit(tca_handle, &mask, 1, 100);
}

void configure_sensor(void)
{
    uint8_t pwr = 0x01;
    i2c_master_transmit_receive(sensor_handle, (uint8_t[]){REG_ENABLE}, 1, &pwr, 1, 50);
    i2c_master_transmit(sensor_handle, (uint8_t[]){REG_ENABLE, 0x01}, 2, 100);
    vTaskDelay(pdMS_TO_TICKS(10));
    i2c_master_transmit(sensor_handle, (uint8_t[]){REG_ATIME, 29}, 2, 100);
    i2c_master_transmit(sensor_handle, (uint8_t[]){REG_AGAIN, 0x07}, 2, 100);
    i2c_master_transmit(sensor_handle, (uint8_t[]){REG_ENABLE, 0x03}, 2, 100);
}

esp_err_t read_adc_channels(uint16_t adc[6])
{
    uint8_t status = 0;
    for (int i = 0; i < 20; i++) {
        i2c_master_transmit_receive(sensor_handle, (uint8_t[]){REG_STATUS}, 1, &status, 1, 50);
        if (status & 0x08) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    uint8_t raw_buf[12];
    esp_err_t ret = i2c_master_transmit_receive(sensor_handle, (uint8_t[]){REG_CH0_DATA_L}, 1, raw_buf, 12, 100);
    if (ret == ESP_OK) {
        for (int i = 0; i < 6; i++) {
            adc[i] = (uint16_t)(raw_buf[i * 2 + 1] << 8) | raw_buf[i * 2];
        }
    }
    return ret;
}

// --- INTERFAZ WEB COMPACTA Y ROBUSTA ---
const char html_page[] = 
"<!DOCTYPE html><html><head><meta charset='UTF-8'>"
"<meta name='viewport' content='width=device-width, initial-scale=1.0'>"
"<link rel='icon' href='data:,'>"
"<title>AguaSpectra - Monitor Espectral</title>"
"<script src='https://cdn.jsdelivr.net/npm/chart.js'></script>"
"<style>"
"body { font-family: Arial, sans-serif; background: #121212; color: #fff; text-align: center; margin: 0; padding: 15px; }"
".container { max-width: 800px; margin: auto; background: #1e1e1e; padding: 20px; border-radius: 12px; }"
"h2 { color: #00bcd4; margin-bottom: 5px; }"
".status { font-size: 0.9em; color: #ffca28; margin-bottom: 10px; font-weight: bold; }"
".raw-box { background: #2a2a2a; border: 1px solid #444; border-radius: 6px; padding: 10px; font-family: monospace; font-size: 0.85em; text-align: left; margin-bottom: 15px; color: #00e676; word-break: break-all; }"
"canvas { background: #2a2a2a; border-radius: 8px; margin-top: 10px; }"
"</style></head><body>"
"<div class='container'>"
"<h2>AguaSpectra - Monitor Espectral</h2>"
"<div class='status' id='st'>Iniciando lectura...</div>"
"<div class='raw-box' id='raw'>Esperando primera respuesta...</div>"
"<canvas id='chart' width='400' height='220'></canvas>"
"</div>"
"<script>"
"const st = document.getElementById('st');"
"const raw = document.getElementById('raw');"
"let chart = null;"

"if (typeof Chart !== 'undefined') {"
"  const ctx = document.getElementById('chart').getContext('2d');"
"  chart = new Chart(ctx, {"
"    type: 'bar',"
"    data: {"
"      labels: ['F1', 'F2', 'F3', 'F4', 'F5', 'F6'],"
"      datasets: ["
"        { label: 'AS7341 (VIS)', data: [0,0,0,0,0,0], backgroundColor: 'rgba(0, 188, 212, 0.7)' },"
"        { label: 'AS7343 (NIR Ext)', data: [0,0,0,0,0,0], backgroundColor: 'rgba(255, 87, 34, 0.7)' }"
"      ]"
"    },"
"    options: { responsive: true, animation: false, scales: { y: { beginAtZero: true, max: 35000 } } }"
"  });"
"}"

"async function updateData() {"
"  try {"
"    const res = await fetch('/data');"
"    if (!res.ok) throw new Error('HTTP ' + res.status);"
"    const d = await res.json();"
"    st.style.color = '#00e676';"
"    st.innerText = 'Estado: Transmitiendo datos en tiempo real';"
"    raw.innerText = 'Ultima trama recibida: ' + JSON.stringify(d);"
"    if (chart) {"
"      if (d.as7341) chart.data.datasets[0].data = d.as7341;"
"      if (d.as7343) chart.data.datasets[1].data = d.as7343;"
"      chart.update();"
"    }"
"  } catch(e) {"
"    st.style.color = '#ff5252';"
"    st.innerText = 'Error al conectar con la ESP32: ' + e.message;"
"  }"
"}"

"setInterval(updateData, 300);"
"updateData();"
"</script></body></html>";

// --- MANEJADORES HTTP ---
static esp_err_t root_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_send(req, html_page, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t data_get_handler(httpd_req_t *req)
{
    char json_buf[256];
    snprintf(json_buf, sizeof(json_buf),
        "{\"as7341\":[%d,%d,%d,%d,%d,%d],"
        "\"as7343\":[%d,%d,%d,%d,%d,%d]}",
        latest_as7341[0], latest_as7341[1], latest_as7341[2], latest_as7341[3], latest_as7341[4], latest_as7341[5],
        latest_as7343[0], latest_as7343[1], latest_as7343[2], latest_as7343[3], latest_as7343[4], latest_as7343[5]
    );
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Connection", "close");
    return httpd_resp_send(req, json_buf, HTTPD_RESP_USE_STRLEN);
}

httpd_handle_t start_web_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192; // Aumentar memoria del servidor para evitar bloqueos
    config.max_open_sockets = 5;
    config.lru_purge_enable = true;

    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_uri_t root_uri = { .uri = "/", .method = HTTP_GET, .handler = root_get_handler };
        httpd_register_uri_handler(server, &root_uri);

        httpd_uri_t data_uri = { .uri = "/data", .method = HTTP_GET, .handler = data_get_handler };
        httpd_register_uri_handler(server, &data_uri);

        ESP_LOGI(TAG, "Servidor HTTP optimizado iniciado correctamente");
        return server;
    }
    return server;
}

// --- TAREA DE ADQUISICIÓN ---
void acquisition_task(void *pvParameters)
{
    ESP_LOGI(TAG, "Tarea de adquisicion iniciada.");

    while (1) {
        // 1. Leer AS7341 (Canal 0)
        if (tca_select_channel(0) == ESP_OK) {
            configure_sensor();
            read_adc_channels(latest_as7341);
        } else {
            ESP_LOGE(TAG, "Falla I2C Canal 0 (AS7341)");
        }

        vTaskDelay(pdMS_TO_TICKS(40));

        // 2. Leer AS7343 (Canal 1)
        if (tca_select_channel(1) == ESP_OK) {
            configure_sensor();
            read_adc_channels(latest_as7343);
        } else {
            ESP_LOGE(TAG, "Falla I2C Canal 1 (AS7343)");
        }

        // Logs de verificación por consola
        ESP_LOGI(TAG, "AS7341 (VIS): [%d, %d, %d, %d, %d, %d]", 
                 latest_as7341[0], latest_as7341[1], latest_as7341[2], latest_as7341[3], latest_as7341[4], latest_as7341[5]);
        ESP_LOGI(TAG, "AS7343 (NIR): [%d, %d, %d, %d, %d, %d]", 
                 latest_as7343[0], latest_as7343[1], latest_as7343[2], latest_as7343[3], latest_as7343[4], latest_as7343[5]);

        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_init_sta();
    xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

    i2c_master_bus_config_t i2c_mst_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = I2C_NUM_0,
        .scl_io_num = I2C_MASTER_SCL_IO,
        .sda_io_num = I2C_MASTER_SDA_IO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus_handle;
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_mst_config, &bus_handle));

    i2c_device_config_t tca_cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = TCA9548A_ADDR, .scl_speed_hz = 100000 };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus_handle, &tca_cfg, &tca_handle));

    i2c_device_config_t sensor_cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = SENSOR_I2C_ADDR, .scl_speed_hz = 100000 };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(bus_handle, &sensor_cfg, &sensor_handle));

    start_web_server();
    xTaskCreate(acquisition_task, "acquisition_task", 4096, NULL, 5, NULL);
}