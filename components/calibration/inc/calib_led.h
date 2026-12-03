#ifndef CALIB_LED_H
#define CALIB_LED_H

/*
 * calib_led: linealizacion del LED (resultado de comparar PWM % contra un espectrometro de
 * referencia). El navegador calcula la tabla inversa; el equipo la guarda (CAL_REG_LED_LUT) y la
 * aplica en led_ctrl para que "50 %" sea la mitad de la potencia optica y no la mitad del PWM.
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "led_ctrl.h"

/* Carga la LUT guardada y la aplica a led_ctrl (llamar tras led_ctrl_init). Sin LUT: no hace nada. */
esp_err_t calib_led_load(void);

/* Guarda y aplica. inv[c][k] = PWM % para (10*k) % de potencia optica. */
esp_err_t calib_led_set_lut(const uint8_t inv[3][LED_LUT_POINTS], bool enabled);

/* Activa/desactiva sin cambiar la tabla (ESP_ERR_NOT_FOUND si no hay tabla guardada). */
esp_err_t calib_led_enable(bool enabled);

/* false si no hay LUT guardada. */
bool calib_led_get(uint8_t inv[3][LED_LUT_POINTS], bool *enabled);

#endif
