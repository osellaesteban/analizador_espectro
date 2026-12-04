#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "mdns.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "keys.h"
#include "app_settings.h"
#include "calib_led.h"
#include "console_cli.h"
#include "driver/gpio.h"
#include "ip_announce.h"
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


/* Informe periodico por el puerto serie: estado de la conexion (y del estudio en curso). */
static void status_log_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(STATUS_LOG_PERIOD_S * 1000));

        wifi_info_t wi;
        wifi_manager_get_info(&wi);
        study_status_t st;
        study_engine_get_status(&st);
        static const char *const ST[] = { "reposo", "calibrando fondo", "midiendo", "error" };

        char sta[96], ap[96];
        if (wi.connected)       snprintf(sta, sizeof(sta), "conectado a \"%s\" IP %s RSSI %d dBm", wi.ssid, wi.ip, wi.rssi);
        else if (wi.connecting) snprintf(sta, sizeof(sta), "conectando...");
        else                    snprintf(sta, sizeof(sta), "sin conexion");
        if (wi.ap_active)       snprintf(ap, sizeof(ap), " | AP \"%s\" %s, %u cliente(s)%s", wi.ap_ssid, wi.ap_ip, (unsigned)wi.ap_clients, wifi_manager_ap_forced() ? " [forzado]" : "");
        else                    ap[0] = '\0';

        ESP_LOGI("ESTADO", "Wi-Fi: %s%s | estudio: %s | activo %llu s | heap %u B",
                 sta, ap, ST[st.state <= STUDY_ST_ERROR ? st.state : 0],
                 (unsigned long long)(esp_timer_get_time() / 1000000), (unsigned)esp_get_free_heap_size());
    }
}

/* Boton BOOT mantenido BOOT_BTN_HOLD_MS: corta la red, abre el AP propio y espera un cliente. */
static void button_task(void *arg)
{
    (void)arg;
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOOT_BTN_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&io);

    int held_ms = 0;
    bool fired = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (gpio_get_level(BOOT_BTN_GPIO) == 0) {            /* activo en bajo */
            held_ms += 50;
            if (!fired && held_ms >= BOOT_BTN_HOLD_MS) {
                fired = true;
                ESP_LOGW(TAG, "BOOT mantenido %d ms: abriendo hotspot", BOOT_BTN_HOLD_MS);
                wifi_manager_force_ap();
            }
        } else {
            held_ms = 0;
            fired = false;
        }
    }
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
    calib_led_load();                                       /* linealizacion de LEDs (si esta calibrada) */
    check("sensor_hub_init", sensor_hub_init(&cfg));        /* los sensores caidos se reintentan al aplicar config */
    check("study_engine_init", study_engine_init());

    ESP_ERROR_CHECK(wifi_manager_init(&cfg));
    wifi_manager_set_ip_callback(on_got_ip);
    check("web_server_start", web_server_start());
    check("wifi_manager_start", wifi_manager_start());      /* redes guardadas -> AP de respaldo */

    xTaskCreate(button_task, "boot_btn", 2560, NULL, 2, NULL);
    check("ip_announce_start", ip_announce_start());
    check("console_cli_start", console_cli_start());

    if (STATUS_LOG_PERIOD_S > 0) xTaskCreate(status_log_task, "status_log", 3072, NULL, 1, NULL);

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
