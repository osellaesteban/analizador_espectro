#ifndef CONSOLE_CLI_H
#define CONSOLE_CLI_H

/*
 * console_cli: consola interactiva por el puerto serie (esp_console REPL) para operar el equipo
 * sin la app web. Pensada sobre todo para calibrar:
 *   calsens ...  barrido con monocromador y tabla de sensores
 *   ledcal  ...  barrido de PWM de los LEDs (con los sensores propios y/o un espectrometro de referencia)
 * Usa la consola configurada en menuconfig (UART0 o USB-Serial-JTAG). Escribir "help".
 */

#include <stdint.h>
#include "esp_err.h"

esp_err_t console_cli_start(void);

/* Segundos desde el ultimo comando tipeado por el puerto serie (INT32_MAX si nunca hubo uno). */
int32_t console_cli_idle_seconds(void);

#endif
