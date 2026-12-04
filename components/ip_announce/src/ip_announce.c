#include "ip_announce.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "app_settings.h"
#include "console_cli.h"
#include "web_server.h"
#include "wifi_manager.h"

static const char *TAG = "IP";

static void announce_task(void *arg)
{
    (void)arg;
    int sock = -1;
    unsigned ticks = 0;
    const unsigned log_every = (IP_LOG_PERIOD_S + IP_BEACON_PERIOD_S - 1) / IP_BEACON_PERIOD_S;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(IP_BEACON_PERIOD_S * 1000));

        wifi_info_t wi;
        wifi_manager_get_info(&wi);
        bool idle = web_server_idle_seconds() >= IP_ANNOUNCE_IDLE_S && console_cli_idle_seconds() >= IP_ANNOUNCE_IDLE_S;
        if (!wi.connected || !idle) {
            ticks = 0;
            if (sock >= 0) { close(sock); sock = -1; }
            continue;
        }

        app_cfg_t cfg;
        app_settings_get(&cfg);

        char msg[160];
        int n = snprintf(msg, sizeof(msg), "ESPECTRO;ip=%s;host=%s.local;ssid=%s;url=http://%s/",
                         wi.ip, cfg.hostname, wi.ssid, wi.ip);

        if (sock < 0) {
            sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
            if (sock >= 0) {
                int on = 1;
                setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on));
            }
        }
        if (sock >= 0) {
            struct sockaddr_in to = { 0 };
            to.sin_family = AF_INET;
            to.sin_port = htons(IP_BEACON_PORT);
            to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
            sendto(sock, msg, n, 0, (struct sockaddr *)&to, sizeof(to));
        }

        if (ticks++ % log_every == 0) {
            ESP_LOGI("ANUNCIO", "Esperando cliente en \"%s\": abrir http://%s  (o http://%s.local)", wi.ssid, wi.ip, cfg.hostname);
        }
    }
}

esp_err_t ip_announce_start(void)
{
    if (xTaskCreate(announce_task, "ip_announce", 3584, NULL, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "No se pudo crear la tarea");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
