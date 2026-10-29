#ifndef AS7343_H
#define AS7343_H

/*
 * Driver AS7343 (14 canales, 18 lecturas por medicion en modo Auto-SMUX)
 * para el analizador de espectro.
 *
 * Se integra con la capa de polimorfismo (spectral_sensor_if.h) igual que el
 * AS7341: todo el acceso I2C pasa por hal_i2c_* usando el handle del
 * dispositivo, y la seleccion del canal del TCA9548A la hace el llamador
 * (main) antes de invocar cualquier funcion de este driver.
 *
 * Basado en la version operativa del proyecto as7343_test (ESP32-C6).
 */

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "spectral_sensor_if.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Registros                                                          */
/* ------------------------------------------------------------------ */
#define AS7343_I2C_ADDR_DEFAULT     0x39

#define AS7343_REG_ID               0x5A   /* Solo accesible con REG_BANK = 1 */
#define AS7343_REG_ENABLE           0x80
#define AS7343_REG_ATIME            0x81
#define AS7343_REG_STATUS2          0x90   /* AVALID (bit 6) */
#define AS7343_REG_STATUS           0x93
#define AS7343_REG_ASTATUS          0x94   /* Leerlo "traba" el set de datos */
#define AS7343_REG_DATA_START       0x95   /* CH0_DATA_L */
#define AS7343_REG_STATUS4          0xBC
#define AS7343_REG_CFG0             0xBF   /* REG_BANK (bit 4) */
#define AS7343_REG_CFG1             0xC6   /* AGAIN */
#define AS7343_REG_CFG6             0xF5   /* SMUX_CMD (bits 4:3) */
#define AS7343_REG_ASTEP_L          0xD4
#define AS7343_REG_ASTEP_H          0xD5
#define AS7343_REG_CFG20            0xD6   /* auto_smux (bits 6:5) */
#define AS7343_REG_CONTROL          0xFA

#define AS7343_ID_EXPECTED          0x81

/* ENABLE (0x80) */
#define AS7343_ENABLE_PON           (1 << 0)
#define AS7343_ENABLE_SP_EN         (1 << 1)
#define AS7343_ENABLE_SMUXEN        (1 << 4)

/* CONTROL (0xFA) */
#define AS7343_CONTROL_SW_RESET     (1 << 3)

/* STATUS2 (0x90) */
#define AS7343_STATUS2_AVALID       (1 << 6)

/* STATUS4 (0xBC) */
#define AS7343_STATUS4_INT_BUSY     (1 << 0)

/* ASTATUS (0x94) */
#define AS7343_ASTATUS_ASAT         (1 << 7)   /* Saturacion analogica/digital */

/* CFG0 (0xBF) */
#define AS7343_CFG0_REG_BANK        (1 << 4)

/* CFG6 (0xF5): SMUX_CMD en bits 4:3 */
#define AS7343_CFG6_SMUX_CMD_MASK   (0x03 << 3)
#define AS7343_SMUX_CMD_ROM_INIT    0x00

/* CFG20 (0xD6): auto_smux en bits 6:5 */
#define AS7343_CFG20_AUTO_SMUX_SHIFT 5
#define AS7343_CFG20_AUTO_SMUX_MASK  (0x03 << AS7343_CFG20_AUTO_SMUX_SHIFT)

/* ------------------------------------------------------------------ */
/* Tipos                                                              */
/* ------------------------------------------------------------------ */

/* Ganancia (CFG1/AGAIN). Coincide numericamente con spectral_gain_t. */
typedef enum {
    AS7343_GAIN_0_5X  = 0,
    AS7343_GAIN_1X    = 1,
    AS7343_GAIN_2X    = 2,
    AS7343_GAIN_4X    = 3,
    AS7343_GAIN_8X    = 4,
    AS7343_GAIN_16X   = 5,
    AS7343_GAIN_32X   = 6,
    AS7343_GAIN_64X   = 7,
    AS7343_GAIN_128X  = 8,
    AS7343_GAIN_256X  = 9,
    AS7343_GAIN_512X  = 10,
    AS7343_GAIN_1024X = 11,
    AS7343_GAIN_2048X = 12
} AS7343_Gain_t;

/* Modo Auto-SMUX (CFG20 bits 6:5). Cada ciclo entrega 6 canales. */
typedef enum {
    AS7343_SMUX_MODE_6CH  = 1,   /* 1 ciclo : FZ FY FXL NIR VIS FD            */
    AS7343_SMUX_MODE_12CH = 2,   /* 2 ciclos: + F2 F3 F4 F6 VIS FD            */
    AS7343_SMUX_MODE_18CH = 3    /* 3 ciclos: + F1 F7 F8 F5 VIS FD (validado) */
} AS7343_SmuxMode_t;

#define AS7343_RAW_CHANNELS   18   /* Lecturas de una rafaga completa (18CH) */
#define AS7343_SORTED_CHANNELS 14  /* Salida ordenada por longitud de onda   */

/* Orden de la rafaga cruda (indices en el buffer uint16_t de 18 elementos). */
typedef enum {
    AS7343_RAW_FZ = 0, AS7343_RAW_FY,  AS7343_RAW_FXL, AS7343_RAW_NIR,
    AS7343_RAW_VIS_1,  AS7343_RAW_FD_1,
    AS7343_RAW_F2,     AS7343_RAW_F3,  AS7343_RAW_F4,  AS7343_RAW_F6,
    AS7343_RAW_VIS_2,  AS7343_RAW_FD_2,
    AS7343_RAW_F1,     AS7343_RAW_F7,  AS7343_RAW_F8,  AS7343_RAW_F5,
    AS7343_RAW_VIS_3,  AS7343_RAW_FD_3
} AS7343_RawIndex_t;

/* Orden de salida ordenado por longitud de onda (as7343_sort_channels). */
typedef enum {
    AS7343_SORT_F1 = 0,   /* 405 nm */
    AS7343_SORT_F2,       /* 425 nm */
    AS7343_SORT_FZ,       /* 450 nm */
    AS7343_SORT_F3,       /* 475 nm */
    AS7343_SORT_F4,       /* 515 nm */
    AS7343_SORT_F5,       /* 550 nm */
    AS7343_SORT_FY,       /* 555 nm */
    AS7343_SORT_FXL,      /* 600 nm */
    AS7343_SORT_F6,       /* 640 nm */
    AS7343_SORT_F7,       /* 690 nm */
    AS7343_SORT_F8,       /* 745 nm */
    AS7343_SORT_NIR,      /* 855 nm */
    AS7343_SORT_CLR_1,    /* VIS (clear) ciclo 1 */
    AS7343_SORT_CLR_2     /* VIS (clear) ciclo 2 */
} AS7343_SortIndex_t;

/* Lectura completa con nombres. FD = canal de flicker detection. */
typedef struct {
    uint16_t ch_FZ, ch_FY, ch_FXL, ch_NIR, vis_1, fd_1;   /* Ciclo 1 */
    uint16_t ch_F2, ch_F3, ch_F4, ch_F6,  vis_2, fd_2;    /* Ciclo 2 */
    uint16_t ch_F1, ch_F7, ch_F8, ch_F5,  vis_3, fd_3;    /* Ciclo 3 */
} AS7343_Readings_t;

/* ------------------------------------------------------------------ */
/* API                                                                */
/* ------------------------------------------------------------------ */

/**
 * Crea la instancia (VTable) para un AS7343 y reserva sus datos privados.
 * Mismo contrato que as7341_create(). No hace I2C.
 */
esp_err_t as7343_create(spectral_sensor_dev_t *dev, void *i2c_dev_handle, uint8_t mux_channel);

/** Libera los datos privados y apaga el sensor (best effort). */
esp_err_t as7343_destroy(spectral_sensor_dev_t *dev);

/** Ganancia, tiempo de integracion (ATIME/ASTEP). Deja la medicion detenida. */
esp_err_t as7343_set_config(spectral_sensor_dev_t *dev, AS7343_Gain_t gain,
                            uint8_t atime, uint16_t astep);

/** Selecciona Auto-SMUX 6/12/18 canales (CFG20). */
esp_err_t as7343_set_smux_mode(spectral_sensor_dev_t *dev, AS7343_SmuxMode_t mode);

esp_err_t as7343_enable_spectral(spectral_sensor_dev_t *dev);
esp_err_t as7343_disable_spectral(spectral_sensor_dev_t *dev);

/** Reinicia la integracion (SP_EN 0->1): el proximo AVALID es una trama completa y nueva. */
esp_err_t as7343_restart(spectral_sensor_dev_t *dev);

/** 1 si hay un set de datos nuevo (STATUS2.AVALID). */
uint8_t as7343_is_data_ready(spectral_sensor_dev_t *dev);

/**
 * Espera AVALID y lee la rafaga cruda (6/12/18 valores segun el modo).
 * @param out_count  cantidad de valores escritos en buf (puede ser NULL).
 */
esp_err_t as7343_read_raw(spectral_sensor_dev_t *dev, uint16_t *buf,
                          uint8_t max_len, uint8_t *out_count);

/** Lectura con nombres (requiere modo 18CH). */
esp_err_t as7343_read_all_channels(spectral_sensor_dev_t *dev, AS7343_Readings_t *readings);

/**
 * Reordena una rafaga cruda de 18 valores a 14 canales por longitud de onda
 * (ver AS7343_SortIndex_t).
 */
void as7343_sort_channels(const uint16_t raw[AS7343_RAW_CHANNELS],
                          uint16_t sorted[AS7343_SORTED_CHANNELS]);

void as7343_print_report(const AS7343_Readings_t *readings);

#ifdef __cplusplus
}
#endif

#endif /* AS7343_H */
