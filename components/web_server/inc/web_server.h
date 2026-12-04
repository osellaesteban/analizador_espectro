#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include <stdint.h>
#include "esp_err.h"

// Inicia el servidor web e inscribe los handlers de la API REST
esp_err_t web_server_start(void);

// Detiene el servidor HTTP
esp_err_t web_server_stop(void);

// Segundos desde la ultima peticion HTTP (INT32_MAX si nunca hubo una)
int32_t web_server_idle_seconds(void);

#endif // WEB_SERVER_H