#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "keys.h"
#include "app_settings.h"
#include "i2c_master_mgr.h"
#include "led_ctrl.h"
#include "sensor_hub.h"
#include "study_engine.h"
#include "web_server.h"
#include "wifi_manager.h"

/*
 * main solo orquesta el arranque (docs/ARQUITECTURA.md §1). Toda la logica vive en los componentes.
 * Orden: NVS -> configuracion -> I2C -> LED -> sensores -> motor de estudios -> Wi-Fi -> web.
 */

static const char *TAG = "MAIN";
static bool s_mdns_started;

/* Se llama (tarea de eventos) cada vez que la STA obtiene IP: anuncia espectro.local. */
static void on_got_ip(void)
{
    app_cfg_t cfg;
    app_settings_get(&cfg);

    if (!s_mdns_started) {
        if (mdns_init() != ESP_OK) { ESP_LOGW(TAG, "mDNS no disponible"); return; }
        s_mdns_started = true;
        mdns_instance_name_set("Analizador espectral");
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    mdns_hostname_set(cfg.hostname);
    ESP_LOGI(TAG, "Disponible en http://%s.local", cfg.hostname);
}

static void check(const char *what, esp_err_t r)
{
    if (r != ESP_OK) ESP_LOGE(TAG, "%s: %s", what, esp_err_to_name(r));
}

/* Carga las redes de fabrica de keys.h (ver ese archivo para cuando se aplica). */
static void seed_default_networks(void)
{
    saved_net_t cur[NET_MAX];
    int have = app_settings_nets_get(cur);
    if (DEFAULT_NETS_ONLY_IF_EMPTY && have > 0) return;

    int added = 0;
    for (size_t i = 0; i < sizeof(DEFAULT_NETS) / sizeof(DEFAULT_NETS[0]); i++) {
        const char *ssid = DEFAULT_NETS[i].ssid, *pass = DEFAULT_NETS[i].pass;
        if (!ssid || !ssid[0]) continue;

        bool exists = false;
        for (int k = 0; k < have; k++) if (strcmp(cur[k].ssid, ssid) == 0) exists = true;
        if (exists) continue;

        esp_err_t r = app_settings_net_add(ssid, pass);
        if (r == ESP_OK) added++;
        else if (r == ESP_ERR_NO_MEM) { ESP_LOGW(TAG, "Hay mas redes de fabrica que lugares (max %d)", NET_MAX); break; }
        else ESP_LOGW(TAG, "Red de fabrica \"%s\" invalida: %s", ssid, esp_err_to_name(r));
    }
    memset(cur, 0, sizeof(cur));            /* no dejar claves en el stack */
    if (added) ESP_LOGI(TAG, "%d red(es) de fabrica cargada(s)", added);
}

/* Tarea de arranque: la inicializacion de sensores tarda unos segundos y necesita mas pila que app_main. */
static void boot_task(void *arg)
{
    (void)arg;

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(app_settings_init());
    check("study_store_init", study_store_init());
    seed_default_networks();

    app_cfg_t cfg;
    app_settings_get(&cfg);

    ESP_ERROR_CHECK(hal_i2c_master_init(I2C_MASTER_SDA_IO, I2C_MASTER_SCL_IO, I2C_MASTER_NUM, I2C_MASTER_FREQ_HZ));

    check("led_ctrl_init", led_ctrl_init(&cfg.led));
    check("sensor_hub_init", sensor_hub_init(&cfg));        /* los sensores caidos se reintentan al aplicar config */
    check("study_engine_init", study_engine_init());

    ESP_ERROR_CHECK(wifi_manager_init(&cfg));
    wifi_manager_set_ip_callback(on_got_ip);
    check("web_server_start", web_server_start());
    check("wifi_manager_start", wifi_manager_start());      /* redes guardadas -> AP de respaldo */

    ESP_LOGI(TAG, "Arranque completo. Heap libre: %u bytes", (unsigned)esp_get_free_heap_size());
    vTaskDelete(NULL);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Analizador espectral");
    if (xTaskCreate(boot_task, "boot", 8192, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "No se pudo crear la tarea de arranque");
    }
}
