#ifndef KEYS_H
#define KEYS_H

/*
 * Redes Wi-Fi de fabrica (hasta 5, en orden de prioridad).
 * Se cargan en la memoria del equipo (NVS) la primera vez que arranca, es decir cuando no hay ninguna
 * red guardada: tras borrar la flash completa o en un equipo nuevo. Despues se administran desde la
 * app (modulo Conexion) y estas no vuelven a pisar lo que el usuario cargo o borro.
 *
 * Poner DEFAULT_NETS_ONLY_IF_EMPTY en 0 para agregar en cada arranque las que falten (si el usuario
 * borra una de la app, reaparece al reiniciar).
 *
 * Este archivo tiene claves: no se sube al repositorio (ver .gitignore). Copia de ejemplo: keys.h.example
 */

#define DEFAULT_NETS_ONLY_IF_EMPTY  0

typedef struct { const char *ssid; const char *pass; } default_net_t;

static const default_net_t DEFAULT_NETS[] = {
    { "Deco",   "Chiqui74.053114" },
    { "fiuner", "wifiuner08" },
    /* { "OtraRed", "clave" }, */
};

#endif // KEYS_H
