#include "web_server.h"
#include <stdio.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "spectral_types.h"

static const char *TAG = "WEB_SERVER";
static httpd_handle_t s_server = NULL;

// Endpoint GET /api/status
static esp_err_t api_status_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    const char *resp = "{\"status\":\"ok\",\"device\":\"Analizador Espectro\"}";
    httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// Endpoint GET /api/spectrum (Simulación/Estructura base)
static esp_err_t api_spectrum_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    
    char json_buffer[256];
    snprintf(json_buffer, sizeof(json_buffer),
             "{\"as7341_raw\":[100,200,300,400,500,600],\"as7343_raw\":[150,250,350,450,550,650]}");

    httpd_resp_send(req, json_buffer, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static const httpd_uri_t uri_status = {
    .uri       = "/api/status",
    .method    = HTTP_GET,
    .handler   = api_status_get_handler,
    .user_ctx  = NULL
};

static const httpd_uri_t uri_spectrum = {
    .uri       = "/api/spectrum",
    .method    = HTTP_GET,
    .handler   = api_spectrum_get_handler,
    .user_ctx  = NULL
};

esp_err_t web_server_start(void)
{
    if (s_server != NULL) return ESP_OK;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true;

    ESP_LOGI(TAG, "Iniciando servidor HTTP en puerto: %d", config.server_port);
    esp_err_t ret = httpd_start(&s_server, &config);
    if (ret == ESP_OK) {
        httpd_register_uri_handler(s_server, &uri_status);
        httpd_register_uri_handler(s_server, &uri_spectrum);
    }
    return ret;
}

esp_err_t web_server_stop(void)
{
    if (s_server) {
        esp_err_t ret = httpd_stop(s_server);
        s_server = NULL;
        return ret;
    }
    return ESP_OK;
}