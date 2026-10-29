#ifndef SPECTRAL_TYPES_H
#define SPECTRAL_TYPES_H

#include <stdint.h>
#include <stdbool.h>

#define AS7341_NUM_CHANNELS 10
#define AS7343_NUM_CHANNELS 14

// Pasos discretos de ganancia soportados por el hardware (Registro AGAIN)
typedef enum {
    SPECTRAL_GAIN_0_5X = 0,
    SPECTRAL_GAIN_1X   = 1,
    SPECTRAL_GAIN_2X   = 2,
    SPECTRAL_GAIN_4X   = 3,
    SPECTRAL_GAIN_8X   = 4,
    SPECTRAL_GAIN_16X  = 5,
    SPECTRAL_GAIN_32X  = 6,
    SPECTRAL_GAIN_64X  = 7,
    SPECTRAL_GAIN_128X = 8,
    SPECTRAL_GAIN_256X = 9,
    SPECTRAL_GAIN_512X = 10,
    SPECTRAL_GAIN_1024X = 11,   // Solo AS7343
    SPECTRAL_GAIN_2048X = 12    // Solo AS7343
} spectral_gain_t;

// Estructura de configuración de tiempos e integración
typedef struct {
    spectral_gain_t gain;
    uint8_t atime;        // Registro ATIME (29 por defecto para ~50ms)
    uint16_t astep;       // Registro ASTEP (599 por defecto)
} spectral_config_t;

#endif // SPECTRAL_TYPES_H