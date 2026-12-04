#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

/*
 * wifi_manager (docs/ARQUITECTURA.md §4):
 *  1. Al arrancar prueba las redes guardadas (la ultima exitosa primero, ~12 s c/u).
 *  2. Si ninguna conecta (o no hay), levanta un AP propio (modo AP+STA) para
 *     poder escanear y guardar redes.
 *  3. Con el AP activo reintenta cada 60 s las redes guardadas si nadie esta
 *     conectado al AP; al conectar a una red el AP se apaga a los 60 s.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_settings.h"

typedef struct {
    bool    connected;        /* STA con IP */
    bool    connecting;       /* intentando conectar */
    bool    ap_active;
    char    ssid[SSID_LEN];   /* red a la que esta conectado */
    char    ip[16];
    int8_t  rssi;
    char    ap_ssid[SSID_LEN];
    char    ap_ip[16];
    uint8_t ap_clients;
} wifi_info_t;

typedef struct {
    char   ssid[SSID_LEN];
    int8_t rssi;
    bool   secure;
} wifi_scan_entry_t;

typedef void (*wifi_ip_cb_t)(void);

/* Inicializa pila Wi-Fi, netifs y la tarea administradora. No conecta aun. */
esp_err_t wifi_manager_init(const app_cfg_t *cfg);

/* Arranca la secuencia (asincrona): redes guardadas -> AP de respaldo. */
esp_err_t wifi_manager_start(void);

/* Conecta (asincrono) a una red guardada. ESP_ERR_NOT_FOUND si no esta guardada. */
esp_err_t wifi_manager_connect(const char *ssid);

void wifi_manager_get_info(wifi_info_t *out);

/* Escaneo bloqueante (2-4 s). Devuelve la cantidad (SSIDs unicos, mas fuerte primero) o -1. */
int wifi_manager_scan(wifi_scan_entry_t *out, int max);

/* Aplica ap.ssid / ap.pass / net.hostname nuevos. */
esp_err_t wifi_manager_update_config(const app_cfg_t *cfg);

/* Se invoca (en la tarea de eventos) cada vez que la STA obtiene IP. */
void wifi_manager_set_ip_callback(wifi_ip_cb_t cb);

bool wifi_manager_is_connected(void);

/*
 * Desconecta de la red, levanta el AP propio y se queda esperando un cliente (asincrono).
 * Mientras el AP este "forzado" no hay reintentos ni apagado automatico; se sale con
 * wifi_manager_connect() (desde la app web o la consola) o reiniciando.
 */
esp_err_t wifi_manager_force_ap(void);
bool      wifi_manager_ap_forced(void);

#endif /* WIFI_MANAGER_H */
