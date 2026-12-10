#ifndef IP_ANNOUNCE_H
#define IP_ANNOUNCE_H

/*
 * ip_announce: mientras el equipo esta conectado a una red Wi-Fi y nadie usa la app web
 * (sin peticiones HTTP hace mas de IP_ANNOUNCE_IDLE_S), "publicita" donde encontrarlo:
 *   - por el puerto serie: "ANUNCIO ... abrir http://<ip>"
 *   - broadcast UDP al puerto IP_BEACON_PORT con el texto
 *       ESPECTRO;ip=<ip>;host=<hostname>.local;ssid=<red>;url=http://<ip>/
 *     (tools/buscar_espectro.py en la PC lo escucha; sirve donde mDNS no pasa).
 * En cuanto alguien abre la app el aviso se calla solo.
 */

#include "esp_err.h"

/* Parametros (se pueden redefinir antes de incluir este archivo). */
#ifndef IP_ANNOUNCE_IDLE_S
#define IP_ANNOUNCE_IDLE_S    30      /* segundos sin peticiones HTTP para considerar "nadie conectado" */
#endif
#ifndef IP_BEACON_PERIOD_S
#define IP_BEACON_PERIOD_S    5       /* periodo del broadcast UDP */
#endif
#ifndef IP_BEACON_PORT
#define IP_BEACON_PORT        48500
#endif
#ifndef IP_LOG_PERIOD_S
#define IP_LOG_PERIOD_S       45      /* periodo del aviso por puerto serie */
#endif

esp_err_t ip_announce_start(void);

#endif
