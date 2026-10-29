#ifndef LED_CTRL_H
#define LED_CTRL_H

/*
 * led_ctrl: LED RGB por LEDC (PWM). Soporta anodo comun (duty invertido),
 * pines y frecuencia configurables y tope de intensidad (led.max_pct).
 *
 * Los niveles 0 % y 100 % se generan como nivel constante (sin conmutacion),
 * para que no haya rizado de PWM sobre la medicion (docs/ARQUITECTURA.md §3).
 */

#include <stdint.h>
#include "esp_err.h"
#include "app_settings.h"

/* (Re)configura pines/frecuencia. Apaga el LED. Puede llamarse varias veces. */
esp_err_t led_ctrl_init(const led_cfg_t *cfg);

/* Apaga y libera los pines (quedan como salida en nivel apagado). */
void led_ctrl_deinit(void);

/* Intensidades en % (0..100). Se aplica el tope max_pct. */
esp_err_t led_ctrl_set(uint8_t r, uint8_t g, uint8_t b);
void      led_ctrl_off(void);

/* Valores efectivos (ya con tope) de la ultima llamada a led_ctrl_set. */
void led_ctrl_get(uint8_t *r, uint8_t *g, uint8_t *b);

/* Resolucion de duty elegida para una frecuencia (bits). Util para pruebas. */
uint8_t led_ctrl_resolution_bits(uint32_t freq_hz);

#endif /* LED_CTRL_H */
