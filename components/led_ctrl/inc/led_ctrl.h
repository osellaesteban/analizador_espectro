#ifndef LED_CTRL_H
#define LED_CTRL_H

/*
 * led_ctrl: LED RGB por LEDC (PWM). Soporta anodo comun (duty invertido),
 * pines y frecuencia configurables y tope de intensidad (led.max_pct).
 *
 * Los niveles 0 % y 100 % se generan como nivel constante (sin conmutacion),
 * para que no haya rizado de PWM sobre la medicion (docs/ARQUITECTURA.md §3).
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "app_settings.h"

/* (Re)configura pines/frecuencia. Apaga el LED. Puede llamarse varias veces. */
esp_err_t led_ctrl_init(const led_cfg_t *cfg);

/* Apaga y libera los pines (quedan como salida en nivel apagado). */
void led_ctrl_deinit(void);

/*
 * Intensidades en % (0..100). Si la linealizacion esta activa, el valor es el % de la potencia
 * optica obtenida a PWM 100 % y se convierte a PWM con la LUT de calibracion. Se aplica el tope max_pct
 * (siempre sobre el PWM final).
 */
esp_err_t led_ctrl_set(uint8_t r, uint8_t g, uint8_t b);

/* Igual, pero el valor es PWM % directo (sin LUT). Lo usa la calibracion de LEDs. */
esp_err_t led_ctrl_set_raw(uint8_t r, uint8_t g, uint8_t b);

/*
 * Linealizacion de la potencia optica. inv[c][k] = PWM % que da el (10*k) % de la potencia
 * optica del canal c (c = R,G,B; k = 0..10). inv == NULL o enabled == false la desactiva.
 */
#define LED_LUT_POINTS 11
void led_ctrl_set_lut(const uint8_t inv[3][LED_LUT_POINTS], bool enabled);
bool led_ctrl_lut_enabled(void);
void      led_ctrl_off(void);

/* Valores pedidos en la ultima llamada a led_ctrl_set (escala del usuario, 0..100). */
void led_ctrl_get(uint8_t *r, uint8_t *g, uint8_t *b);

/* Resolucion de duty elegida para una frecuencia (bits). Util para pruebas. */
uint8_t led_ctrl_resolution_bits(uint32_t freq_hz);

#endif /* LED_CTRL_H */
