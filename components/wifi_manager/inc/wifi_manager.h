#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include "esp_err.h"

// Inicializa el Wi-Fi en modo Estacion y bloquea/espera hasta obtener IP
esp_err_t wifi_manager_init_sta(const char *ssid, const char *password);

// Consulta si la interfaz se encuentra conectada y con IP asignada
bool wifi_manager_is_connected(void);

#endif // WIFI_MANAGER_H