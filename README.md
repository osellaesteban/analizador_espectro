# Analizador espectral portátil

Firmware para un espectrofotómetro portátil, a batería, basado en **ESP32-C6**. Mide espectros de **absorción** y **fluorescencia** de muestras en campo y se opera desde el navegador del celular, sin instalar nada.

Se coloca una probeta, se ilumina con un LED RGB y se mide la luz resultante en dos geometrías, comparando contra una medición de fondo (sin muestra):

- **180° (transmisión):** de ahí sale la absorbancia.
- **90° (emisión):** de ahí sale la fluorescencia.

> **Estado:** prototipo en desarrollo. Los drivers de sensores están probados en hardware. El servidor web, el motor de estudios y la interfaz están implementados pero tienen poca prueba en la placa. Ver [Estado y pendientes](#estado-y-pendientes).

## Hardware

| Pieza | Función |
|---|---|
| ESP32-C6-DevKitC-1 | Microcontrolador, Wi-Fi 2,4 GHz |
| AS7343 (14 canales, 405–855 nm) | Sensor a 180° (transmisión) |
| AS7341 (10 canales, 415–910 nm) | Sensor a 90° (fluorescencia) |
| TCA9548A | Multiplexor I²C: ambos sensores tienen la dirección `0x39` |
| LED RGB de ánodo común | Fuente de iluminación, manejado por PWM (LEDC) |

El rol de cada sensor (`t180` / `f90` / `none`) es configurable desde la app.

### Conexiones por defecto

| Señal | GPIO | Pin del J1 |
|---|---|---|
| I²C SDA | 6 | 5 |
| I²C SCL | 7 | 6 |
| LED R | 1 | 8 |
| LED G | 2 | 12 |
| LED B | 3 | 13 |

- Multiplexor TCA9548A en `0x70`. En el prototipo: AS7343 en el canal 0 y AS7341 en el canal 1 (configurable).
- Los pines del LED y el canal de cada sensor se cambian desde la app (módulo Configuración). Se rechazan los GPIO 6/7 (I²C), 12/13 (USB) y 16/17 (consola).
- LED de ánodo común: el ánodo va a 3V3 y cada cátodo a su GPIO con una resistencia en serie (por ejemplo 220–330 Ω). Si el LED consume más de unos 10–20 mA por canal, usar transistor o driver.

## Cómo funciona

0. **Calibración previa (una vez):** de los sensores con un monocromador y de los LEDs con un espectrómetro de referencia (ver [Calibración](#calibración)).
1. **Calibración de fondo:** se recorre una *secuencia de iluminación* sin muestra (o con el solvente). Por defecto: oscuro, R, G, B, blanco.
2. **Medición:** se recorre la misma secuencia con la probeta. Cada estudio guarda los datos crudos de la muestra, el fondo vigente y la configuración usada, así que es autocontenido.
3. **Cálculo** (en el navegador), con `D` = paso oscuro, `B` = fondo y `S` = muestra, por canal:
   - Absorbancia (sensor a 180°): `A = −log10((S − D) / (B − D))`.
   - Fluorescencia neta (sensor a 90°): `F = (S − D) − (B − D)`.
   - Los canales con menos de 20 cuentas de fondo neto se omiten.
4. **Informe:** el navegador genera un PDF con la configuración, los gráficos y las tablas de datos. El equipo no necesita ninguna librería de PDF.

Si cambia la configuración de sensores, de medición o de secuencia, el fondo pasa a *obsoleto* y hay que recalibrar.

### PWM del LED y medición

El rizado de un LED con PWM integrado durante el tiempo de integración `tint` es como máximo ≈ `1 / (f_pwm · tint)`. La regla del proyecto es mantener `f_pwm · tint ≥ 100` (error ≤ 1 %). Con 20 kHz (valor por defecto) y ≈ 50 ms hay unos 1000 períodos. Los niveles 0 % y 100 % se generan como nivel constante, sin conmutación. La API avisa cuando no se cumple la regla.

## Calibración

Módulo **Calibración** de la interfaz. Se hace una vez (y se repite si cambian los sensores, la geometría o los LEDs).

1. **Sensores con monocromador:** se elige el rango y el paso (1, 5, 10, 25, 50 o 100 nm). La app indica la longitud de onda; se pone en el monocromador, se apunta el haz a un sensor, luego al otro, y se registra (Enter captura y avanza). Se toma también un punto oscuro por sensor. El equipo guarda la tabla cruda y la app deriva por canal el **centroide**, el **FWHM**, el pico y la curva de respuesta; el centroide reemplaza a la longitud de onda nominal en gráficos e informes.
2. **LEDs con espectrómetro calibrado:** la app enciende cada color con distintos PWM (5, 10, 20 … 100 %); se mide con el espectrómetro y se carga el archivo exportado (CSV/TXT con nm y valor, se aceptan varios a la vez en orden). Se obtienen la potencia óptica real en función del PWM, el espectro de cada LED y una **tabla de linealización** que el equipo aplica: con ella activa, los pasos de la secuencia en % son potencia óptica relativa y no ciclo de trabajo.
3. **Cobertura LED × canal:** con ambas calibraciones la app muestra qué fracción de la luz de cada LED ve cada canal, o sea con qué pasos se puede medir cada longitud de onda.

Los datos se guardan en una partición propia de la flash (`calib`, ver `partitions.csv`) que no toca NVS: no se pierden redes ni estudios al actualizar. Detalles y API en [`docs/ARQUITECTURA.md`](docs/ARQUITECTURA.md#8-calibración-componente-calibration).

> Al pasar de una versión anterior hay que cargar el firmware con `idf.py flash` (escribe la nueva tabla de particiones). Las redes y estudios guardados se conservan porque NVS no se mueve.

## Interfaz web

Aplicación de una sola página en HTML/JS puro, sin dependencias, embebida en el binario. Menú lateral con seis módulos:

- **Inicio:** descripción del sistema y estado breve.
- **Operación:** calibración de fondo, estado de los LED, lectura en vivo, iniciar y cancelar mediciones.
- **Configuración:** LED (pines, frecuencia, tope de intensidad), sensores (rol, canal del mux, ganancia, tiempos), parámetros de medición y secuencia.
- **Calibración:** barrido con monocromador, caracterización de LEDs, linealización y cobertura.
- **Reporte:** estudios guardados y generación del PDF.
- **Conexión:** redes Wi-Fi guardadas, escaneo, alta y baja.

## Conectividad

1. Al arrancar, el equipo prueba las redes guardadas (la última exitosa primero, unos 12 s cada una).
2. Si ninguna conecta, levanta su propia red **`ESPECTRO-XXXX`** (WPA2, clave por defecto `espectro123`, configurable) en `192.168.4.1`, donde se pueden escanear y guardar redes.
3. En modo estación se anuncia como `http://espectro.local` (mDNS) además de su IP.

4. **Botón BOOT** (GPIO9): mantenido 3 s corta la red, levanta el AP propio y queda esperando un cliente (sin reintentos ni apagado automático). Se sale conectando una red desde la app, con `wifi connect` en la consola o reiniciando.
5. **Aviso de IP:** conectado a una red y sin peticiones HTTP hace más de 30 s, el equipo imprime por serie `ANUNCIO ... abrir http://<ip>` y manda un broadcast UDP (puerto 48500). `python tools/buscar_espectro.py` en la PC lo muestra aunque mDNS (`.local`) no pase entre subredes.

Uso típico en campo: conectar el celular al AP del equipo, cargar la red del hotspot del celular, activar el hotspot y abrir la IP que se le asignó al equipo. El ESP32-C6 solo usa **2,4 GHz** (en iPhone, activar «Maximizar compatibilidad»).

## Consola serie

Con el equipo conectado por USB, abrir el monitor (en VS Code: *ESP-IDF: Monitor Device*, o Tera Term/PuTTY a 115200) y escribir `help`.

### Casos de uso de calibración

1. **LEDs medidos con los sensores propios** (`meas led`): R, G y B de 0 a 100 % en pasos programables, primero con un sensor y, tras cambiar el slider a mano, con el otro. Guarda un CSV con el PWM de cada color, las cuentas de cada canal y las condiciones de registro (ganancia, ATIME, ASTEP, tiempo de integración, promedios).
   - Configurar antes cada sensor: `sensor cfg 7343 gain=5 atime=29 astep=599`.
   - Correr: `meas led 10 both` (paso 10 %, ambos sensores, ENTER para empezar cada sensor).
   - Exportar: `meas dump` o `http://<ip>/api/meas/csv`.
2. **LEDs medidos con la sonda comercial** (`meas probe`): la misma secuencia de iluminación, con ENTER en cada paso para capturar a mano en WAVES. `meas plan` lista la secuencia sin encender nada.
3. **Monocromador, sin LED** (`calsens`): un sensor por vez, igual que en 1.
   - `calsens start 400 700 10` (desde, hasta, paso en nm; máscara 1=AS7343, 2=AS7341, 3=ambos), después `calsens sweep`.
   - Descarga: `http://<ip>/api/cal/export?what=as7343` y `?what=as7341` (o `calsens dump 7343`).

### Comandos

| Comando | Qué hace |
|---|---|
| `status` | Wi-Fi (con la MAC), sensores, LED, calibración |
| `wifi list\|scan\|add <ssid> [clave]\|del <ssid>\|connect <ssid>\|ap` | Redes y modo AP |
| `led <r> <g> <b>` / `led raw <r> <g> <b>` / `led off` | LED (con o sin linealización) |
| `sensor info\|read <7343\|7341> [n]\|cfg [sensor] [gain=N] [atime=N] [astep=N]` | Lectura y configuración de sensores |
| `lecturas [7343\|7341\|all] [pct] [prom]` | Conteos crudos con LED apagado, R, G y B |
| `meas led\|probe\|plan\|dump\|info` | Casos 1 y 2 |
| `calsens start\|resume\|sweep\|cap\|dark\|del\|dump\|info\|save\|end` | Caso 3. `sweep`: un sensor por vez; `porlambda` pide ambos en cada longitud de onda (serpiente), `sonda` agrega la sonda |
| `ledcal sweep\|lut\|lutset` | Barrido manual de PWM y linealización de LEDs |

La consola usa el puerto configurado en `menuconfig` (*Component config → ESP System Settings → Channel for console output*): UART o USB-Serial-JTAG.

## Compilar y cargar

Requisitos: [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/latest/esp32c6/get-started/) 6.1 (probado) y la placa ESP32-C6-DevKitC-1. El componente `espressif/mdns` se descarga solo con el gestor de componentes de IDF.

```bash
# 1. Redes Wi-Fi de fábrica (opcional)
cp main/inc/keys.h.example main/inc/keys.h   # editar con tus redes

# 2. Compilar, cargar y ver el log
idf.py set-target esp32c6
idf.py build flash monitor
```

`main/inc/keys.h` contiene credenciales y está en `.gitignore`. Las redes de fábrica se cargan en la memoria del equipo (NVS) según `DEFAULT_NETS_ONLY_IF_EMPTY`; después se administran desde la app. Un `flash` normal no borra las redes guardadas, pero un borrado completo de la flash sí.

Por el puerto serie, cada 10 s (`STATUS_LOG_PERIOD_S` en `main/inc/app_config.h`) se imprime con el tag `ESTADO` el estado del Wi-Fi (SSID, IP, RSSI, clientes del AP), del estudio, el tiempo activo y la memoria libre.

### Probar la interfaz sin hardware

```bash
node tools/mock_server.js 8080   # abrir http://localhost:8080
```

Simula sensores, LED, calibración (sensores y LEDs), mediciones, configuración y Wi-Fi con la misma API que el firmware.

## Estructura del proyecto

```
main/                 Arranque: orquesta los componentes (sin lógica de negocio)
components/
  hal_i2c/            Bus I²C maestro y multiplexor TCA9548A
  spectral_sensors/   Drivers AS7341 / AS7343 con interfaz polimórfica
  sensor_hub/         Dueño del mux y los sensores; asigna roles; serializa el acceso
  led_ctrl/           LED RGB por LEDC (ánodo común, frecuencia y pines configurables, linealización)
  calibration/        Sesión del monocromador, almacenamiento en la partición calib, LUT de LEDs
  study_engine/       Máquina de estados: calibración de fondo, medición, cancelación
  app_settings/       Configuración, redes Wi-Fi y estudios en NVS
  wifi_manager/       Estación + redes guardadas + AP de respaldo (AP forzado por botón)
  ip_announce/        Aviso de IP (serie + broadcast UDP) cuando nadie usa la app
  console_cli/        Consola serie: calibración de sensores y curva de LEDs
  meas_log/           Registro en RAM del barrido de LEDs y exportación a CSV
  web_server/         API REST y archivos estáticos embebidos (www/)
  json_lite/          Parser y escritor JSON mínimo, sin dependencias
  common/             Tipos compartidos
partitions.csv        Tabla de particiones (agrega «calib»)
docs/ARQUITECTURA.md  Arquitectura, flujo de medición, calibración y contrato completo de la API
tools/mock_server.js  Servidor simulado de la API
tools/buscar_espectro.py  Escucha el aviso de IP del equipo (UDP 48500)
```

## API

API REST en JSON, sin autenticación (pensada para una red local). El contrato completo (rutas, formatos y claves de configuración) está en [`docs/ARQUITECTURA.md`](docs/ARQUITECTURA.md). Ejemplos:

```bash
curl http://espectro.local/api/status
curl -X POST http://espectro.local/api/blank/start -d '{"ts":1760000000000}'
curl -X POST http://espectro.local/api/measure/start -d '{"name":"Muestra 1","ts":1760000000000}'
curl http://espectro.local/api/measure/result
```

## Estado y pendientes

- Los drivers AS7341 y AS7343 funcionan en el prototipo.
- Servidor web, motor de estudios, Wi-Fi e interfaz: implementados, con prueba parcial en la placa.
- Calibración (sensores, LEDs, linealización): implementada; la interfaz y el almacenamiento se probaron en PC, falta probarla en la placa con el monocromador y el espectrómetro.
- Pendiente: medición de la tensión de batería, apagado del AP por inactividad, portal cautivo con DNS, validación del PWM contra el rizado real con luz real, ajuste de ganancias por sensor según la geometría óptica, y reconstrucción del espectro de transmitancia usando las curvas calibradas.
- La API no tiene autenticación: no exponer el equipo fuera de una red local de confianza.

## Licencia

A definir.

## Barridos desde la web

La pantalla **Barridos** (`#barridos`) hace desde el navegador lo que antes se hacia por consola:
1. *Medir LEDs con los sensores*: R, G y B de 0 a 100 % en pasos programables, un sensor por vez (el equipo pide cambiar el slider y espera la confirmacion). CSV en `GET /api/meas/csv`.
2. *Iluminar y medir con la sonda*: el equipo enciende cada condicion y espera (Siguiente / Atras) mientras se registra a mano en WAVES.
3. Monocromador (sin LED): Calibracion → Sensores.

Condiciones de registro (ganancia, ATIME, ASTEP) se editan en la misma pantalla. Motor: `components/meas_run`; API: `/api/meas/{status,start,next,back,cancel,rows,csv}`. La consola rechaza `meas`/`calsens`/`ledcal` mientras haya un barrido web en curso.
