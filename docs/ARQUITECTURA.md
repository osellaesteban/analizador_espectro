# Analizador espectral — Arquitectura de la aplicación

Prototipo a batería: ESP32-C6 + AS7341 + AS7343 (vía TCA9548A) + LED RGB de ánodo común.
Se coloca una probeta, se ilumina con el LED y se mide la luz a 180° (transmisión → absorción)
y a 90° (emisión → fluorescencia), comparando contra el fondo medido sin probeta.
El usuario opera todo desde el navegador del celular, que actúa de hotspot.

## 1. Capas y componentes

```
 Navegador (celular)  ── HTTP/JSON ──►  web_server  ──►  study_engine ──► sensor_hub ──► spectral_sensors ──► hal_i2c (TCA9548A)
   www/ (HTML+JS)                           │               │   │
                                            │               │   └────────► led_ctrl (LEDC PWM)
                                            ├──► app_settings (NVS: config, redes, estudios)
                                            └──► wifi_manager (STA + redes guardadas + AP de respaldo)
```

| Componente | Responsabilidad |
|---|---|
| `hal_i2c`, `spectral_sensors` | Ya existentes: bus, mux y drivers polimórficos AS7341/AS7343. |
| `json_lite` | Parser mínimo de objetos JSON planos (claves → número/texto/bool) y escritor con escape. Sin dependencias (en IDF 6 `cJSON` ya no viene en el core). |
| `app_settings` | Configuración completa en NVS (blob versionado, con valores por defecto y validación/recorte), redes Wi-Fi guardadas, almacenamiento circular de estudios. |
| `led_ctrl` | LED RGB por LEDC, ánodo común (duty invertido), pines y frecuencia configurables, tope de intensidad. |
| `sensor_hub` | Dueño del mux y de los dos sensores. Un mutex serializa el acceso. Asigna los roles (180° / 90°) y expone lectura por sensor. |
| `study_engine` | Tarea con la máquina de estados: calibración de fondo, medición, cancelación. Guarda estudios. |
| `wifi_manager` | Arranque: intenta las redes guardadas; si ninguna conecta, levanta un AP propio. Escaneo, alta/baja de redes, mDNS. |
| `web_server` | API REST y archivos estáticos embebidos (`www/`). |
| `main` | Orquesta el arranque. No contiene lógica de negocio. |

## 2. Flujo de medición

Una **secuencia** es una lista de 1 a 6 pasos de iluminación `{nombre, r, g, b}` (porcentajes de PWM).
Por defecto: `Oscuro (0,0,0)`, `R`, `G`, `B`, `Blanco`. Un paso con r=g=b=0 es la referencia de oscuro.

Para **cada paso**: fijar LED → esperar `settle_ms` → descartar `discard` lecturas → promediar `avg` lecturas
**de ambos sensores** (cada uno con su rol) → guardar. Al terminar el LED queda apagado.

- **Calibración de fondo (blank):** se recorre la secuencia sin probeta (o con el solvente). Queda en NVS junto con
  un hash de la configuración usada. Si cambian sensores o secuencia, el fondo pasa a `stale`.
- **Medición:** exige fondo válido (no `stale`). Se recorre la misma secuencia con la probeta; el estudio guarda
  datos crudos de muestra **y** el fondo vigente, más la configuración, de modo que cada estudio es autocontenido.
- **Cálculo (en el navegador):** con `D` = paso oscuro (si existe), `B` = fondo, `S` = muestra, por canal:
  - Absorbancia (sensor en rol `t180`): `A = -log10((S−D)/(B−D))`, con protección ante ≤ 0.
  - Fluorescencia (sensor en rol `f90`): `F = (S−D) − (B−D)` (señal neta), y relativa `F/(B−D)`.
  - Los crudos se guardan sin normalizar; al comparar entre configuraciones distintas se normaliza por `ganancia·tint`.
- **Lecturas obsoletas:** el AS7343 mide en continuo, por eso tras cambiar el LED se descarta al menos una lectura
  completa (una trama de 18 canales ≈ 3·tint).
- Estado: `idle → blank|measuring → idle` (o `error`). Cancelable. El LED se apaga siempre al salir.

## 3. PWM del LED vs. medición (riesgo a controlar)

- El error por rizado de un LED con PWM integrado durante `tint` es como máximo ≈ `1 / (f_pwm · tint)`.
  Con la configuración por defecto (`tint ≈ 50 ms`) y `f_pwm = 20 kHz` son ≈1000 períodos → ≤ 0,1 %.
- Regla: mantener `f_pwm · tint ≥ 100` (error ≤ 1 %). Con 10 bits de resolución y reloj de 40 MHz la frecuencia máxima
  de LEDC es ≈ 39 kHz; por eso el valor por defecto es 20 kHz (fuera de la banda audible y muy por encima del canal FD).
- Para máxima limpieza, los pasos al 100 % quedan en nivel constante (sin conmutación).
- La API valida `led.freq_hz` entre 1 kHz y 39 kHz y avisa (`warnings`) si `f_pwm · tint < 100`.
- Corriente: un GPIO no debería manejar más de ~10–20 mA; para LEDs más exigentes usar transistor/driver
  (el firmware asume ánodo común: el GPIO sumerge corriente, duty invertido).

## 4. Conectividad

1. Arranque: si hay redes guardadas, se prueban en orden (la última exitosa primero), ~12 s cada una.
2. Si ninguna conecta (o no hay ninguna): **AP propio** `ESPECTRO-XXXX` (WPA2, clave por defecto `espectro123`,
   configurable), IP `192.168.4.1`. En ese modo se opera en modo AP+STA: se puede escanear y guardar redes.
3. Al guardar una red con `connect:true` el equipo la prueba; si conecta, el AP se apaga a los 60 s.
4. En modo STA se anuncia como `espectro.local` (mDNS) además de su IP.

Notas prácticas del hotspot del celular: el ESP32-C6 solo usa **2,4 GHz** (en iPhone activar «Maximizar compatibilidad»);
el celular no puede estar conectado al AP del equipo y ser a la vez su hotspot, por eso el flujo es: conectarse al AP del equipo,
cargar la red del hotspot, activar el hotspot y ver la IP asignada en la lista de dispositivos conectados.

## 5. Persistencia (NVS, partición por defecto de 24 KB)

| Clave | Contenido | Tamaño aprox. |
|---|---|---|
| `cfg` | configuración completa (blob versionado) | < 1 KB |
| `nets` | hasta 5 redes {ssid, pass, último} | ~ 0,5 KB |
| `blank` | fondo + hash de config | ~ 0,7 KB |
| `st_0…st_9` + `st_idx` | estudios en anillo (los 10 más recientes) | ~ 0,8 KB c/u |

Si se necesitan más estudios, ampliar la partición NVS con una tabla de particiones propia (el flash real de la placa es de 4 MB,
aunque `sdkconfig` está en 2 MB).

## 6. Batería

Pendiente / recomendado: `esp_wifi_set_ps(WIFI_PS_MIN_MODEM)` en STA, LED siempre apagado en reposo, `PON=0` en los sensores
entre mediciones, y un timeout de inactividad para apagar el AP. El ADC de la placa puede medir la tensión de batería a través de un divisor (no incluido).

## 7. Contrato de la API (JSON, UTF-8)

Los **pedidos** son objetos planos (claves → número, texto o booleano). Las claves con puntos son literales (`"led.freq_hz"`).
Errores: HTTP 4xx/5xx con `{"ok":false,"error":"codigo","msg":"texto"}`. Sin autenticación (red local).

### Estado y lecturas
- `GET /api/status`
  ```json
  {"fw":"1.0.0","uptime_s":123,"heap":123456,
   "wifi":{"mode":"sta","ssid":"MiCel","ip":"192.168.43.5","rssi":-60,"ap_ssid":"ESPECTRO-AB12"},
   "state":"idle","phase":"","progress":{"step":0,"of":0,"pct":0},"error":"",
   "sensors":[{"id":"as7343","type":"AS7343","role":"t180","ok":true,"channels":14},
              {"id":"as7341","type":"AS7341","role":"f90","ok":true,"channels":10}],
   "led":{"r":0,"g":0,"b":0},
   "blank":{"valid":true,"stale":false,"ts":1760000000000},
   "studies":3}
  ```
  `state`: `idle | blank | measuring | error`. `role`: `t180 | f90 | none`.
- `GET /api/live` → una lectura de ambos sensores con el LED como esté (tarda ≈ 0,3–1 s):
  `{"sensors":[{"id":"as7343","role":"t180","raw":[…14…]},{"id":"as7341","role":"f90","raw":[…10…]}]}`
  Orden de `raw` — AS7341: `F1 F2 F3 F4 F5 F6 F7 F8 CLR NIR`; AS7343: `F1 F2 FZ F3 F4 F5 FY FXL F6 F7 F8 NIR CLR1 CLR2`.
  Responde `409 busy` si hay una calibración/medición en curso.

### LEDs
- `POST /api/led` `{"r":0-100,"g":0-100,"b":0-100}` → `{"ok":true,"led":{"r":..,"g":..,"b":..}}` (409 `busy` durante una medición).

### Calibración y medición
- `POST /api/blank/start` `{"ts":<ms epoch del celular>}` → 202 `{"ok":true}`
- `GET /api/blank` → `{"valid":true,"stale":false,"ts":..,"study":{…formato de estudio sin id…}}` (`{"valid":false}` si no hay)
- `POST /api/measure/start` `{"name":"Muestra 1","note":"","ts":<ms>}` → 202; 409 `no_blank` / `stale_blank` / `busy`
- `POST /api/measure/cancel` → `{"ok":true}`
- `GET /api/measure/result` → último estudio terminado (formato de estudio)
- `GET /api/studies` → `{"studies":[{"id":3,"name":"..","ts":..,"note":"..","steps":5}]}`
- `GET /api/study?id=3` → estudio completo · `DELETE /api/study?id=3` → `{"ok":true}`

Formato de **estudio**:
```json
{"id":3,"name":"Muestra 1","note":"","ts":1760000000000,
 "cfg":{"avg":3,"settle_ms":300,"discard":1,"led_freq_hz":20000,
        "sensors":[{"id":"as7343","type":"AS7343","role":"t180","gain":5,"atime":29,"astep":599,"tint_ms":50.04},
                   {"id":"as7341","type":"AS7341","role":"f90","gain":5,"atime":29,"astep":599,"tint_ms":50.04}]},
 "steps":[{"name":"Oscuro","r":0,"g":0,"b":0,
           "blank":{"as7343":[…],"as7341":[…]},
           "sample":{"as7343":[…],"as7341":[…]}}]}
```

### Configuración
- `GET /api/config` → objeto plano con todas las claves (abajo) más `"warnings":["…"]`.
- `POST /api/config` con cualquier subconjunto de claves → aplica en caliente, guarda en NVS y devuelve la configuración resultante (valores recortados a su rango).
- `POST /api/config/reset` → valores de fábrica.

| Clave | Tipo / rango | Por defecto |
|---|---|---|
| `led.pin_r`, `led.pin_g`, `led.pin_b` | GPIO 0–23 o -1 (se rechazan 6/7 I2C, 12/13 USB, 16/17 UART) | 1, 2, 3 |
| `led.common_anode` | 0/1 | 1 |
| `led.freq_hz` | 1000–39000 | 20000 |
| `led.max_pct` | 1–100 (tope de intensidad) | 100 |
| `sensor.as7341.role`, `sensor.as7343.role` | `none`/`t180`/`f90` | `f90` / `t180` |
| `sensor.as7341.mux`, `sensor.as7343.mux` | 0–7 | 1 / 0 |
| `sensor.as7341.gain` / `sensor.as7343.gain` | 0–10 / 0–12 (0,5× … 512× / 2048×) | 5 / 5 |
| `sensor.as7341.atime`, `sensor.as7343.atime` | 0–255 | 29 |
| `sensor.as7341.astep`, `sensor.as7343.astep` | 0–65534 | 599 |
| `meas.settle_ms` | 0–5000 | 300 |
| `meas.avg` | 1–16 | 3 |
| `meas.discard` | 0–3 | 1 |
| `seq.n` | 1–6 | 5 |
| `seq.<i>.name`, `seq.<i>.r`, `.g`, `.b` | texto ≤ 11 car. / 0–100 | ver §2 |
| `ap.ssid`, `ap.pass` | texto (pass ≥ 8 car.) | `ESPECTRO-XXXX` / `espectro123` |
| `net.hostname` | texto | `espectro` |

Cambios de `led.pin_*`, `led.freq_hz`, `sensor.*.mux` reinician el LED/sensores. Cambios de `sensor.*`, `meas.*` o `seq.*` marcan el fondo como `stale`.

### Conexión
- `GET /api/wifi` → `{"mode":"sta|ap|apsta","connected":true,"ssid":"..","ip":"..","rssi":-60,"ap":{"ssid":"ESPECTRO-AB12","ip":"192.168.4.1","clients":1},"saved":[{"ssid":"MiCel","last":true}]}`
- `GET /api/wifi/scan` → `{"aps":[{"ssid":"..","rssi":-50,"secure":true}]}` (tarda 2–4 s)
- `POST /api/wifi/add` `{"ssid":"..","pass":"..","connect":true}` → 202 si `connect`, si no `{"ok":true}`; máx. 5 redes (reemplaza a igual SSID)
- `POST /api/wifi/delete` `{"ssid":".."}`
- `POST /api/wifi/connect` `{"ssid":".."}` (de las guardadas)
- `POST /api/system/reboot`

### Estáticos
`GET /` → `index.html`; `/app.js`; `/app.css` (embebidos en el binario).


## 8. Calibración (componente `calibration`)

Antes de medir muestras se caracterizan los dos extremos del instrumento. Con las dos calibraciones, el actuador (LED) y los
sensores quedan descritos por magnitudes físicas y no por valores nominales de hoja de datos.

### 8.1 Sensores — monocromador

El monocromador se opera a mano o con su propio software: la app indica la λ, el operador la pone, apunta el haz a un sensor y
pide la captura; luego al otro sensor; luego avanza al siguiente paso (1, 5, 10, 25, 50 o 100 nm; rango 300–1100 nm, por defecto 380–1000).

- El equipo guarda la **tabla cruda** en RAM durante la sesión (sobrevive a que el celular pierda la conexión) y la vuelca a flash al «Guardar».
  Cada punto son 32 B: `{nm, sensor, flags(oscuro/saturado), v[14]}`. Con paso de 1 nm y dos sensores son ≈ 1250 puntos (40 KB).
- La sesión toma una instantánea de la configuración de cada sensor (ganancia, ATIME, ASTEP). Si cambia durante la sesión, las capturas
  se rechazan (`cfg_changed`); las curvas son comparables solo con la misma configuración.
- Punto **oscuro** (haz tapado) por sensor: se resta de todos los canales.
- El navegador deriva por canal: pico (con refinamiento parabólico), **centroide**, **FWHM** (interpolado a media altura), señal máxima y cuentas
  normalizadas (cuentas / (ganancia × tint)); más la curva de respuesta resampleada a una grilla de 5 nm (350–1000 nm) en milésimas. Se puede
  cargar la potencia relativa del monocromador para corregir la respuesta, y el ancho de banda de la rendija para corregir el FWHM.
- El FWHM se marca como poco confiable si la banda queda recortada por el rango medido o si el paso es mayor que la mitad del ancho.
- Con la calibración vigente, `META[id][i].nm` (longitud de onda de cada canal en gráficos e informes) pasa a ser el centroide medido.

### 8.2 LEDs — espectrómetro de referencia

La app enciende cada color con un PWM (`/api/led` con `raw: true`, que ignora la linealización); con el espectrómetro calibrado se mide el LED
donde irá la muestra y se carga el archivo exportado (CSV/TXT, columnas nm y valor; tolera `;`, tabulaciones, coma decimal y encabezados).
Pasos: apagado (fondo del espectrómetro), cada color × niveles de PWM (por defecto 5, 10, 20 … 100 %) y, opcionalmente, blanco R+G+B.

- Por nivel: potencia integrada P (trapecio sobre los datos originales, menos el fondo), pico, centroide y FWHM.
- Por color: curva `f(PWM) = P / P(100 %)`, desvío máximo respecto de la recta, corrimiento del centroide entre niveles y espectro a 100 % en grilla.
- **Tabla de linealización**: `inv[c][k]` = PWM % que da el (10·k) % de la potencia óptica de 100 %, `k = 0..10` (inversa monótona, interpolada).
  El equipo la guarda y la aplica en `led_ctrl_set`: con la linealización activa, los pasos de la secuencia en % son **potencia óptica relativa**
  y no ciclo de trabajo. El tope `led.max_pct` se aplica siempre sobre el PWM final.

### 8.3 Cobertura LED × canal

`C[j][k] = Σ R_k(λ)·E_j(λ) / Σ E_j(λ)` (R normalizada a su pico): qué fracción de la luz de cada LED ve cada canal. Indica con qué pasos de la
secuencia es medible cada longitud de onda (por debajo de ≈ 5 % el canal casi no recibe luz).

### 8.4 Almacenamiento

NVS (24 KB) no alcanza para la tabla cruda, por eso se agrega una partición de datos `calib` (subtipo `0x40`, 192 KB en `0x190000`) en `partitions.csv`.
Las tres primeras particiones son idénticas a `partitions_singleapp_large.csv`: NVS y app no se mueven y **no se pierden redes ni estudios**.

| Región | Offset | Tamaño | Contenido |
|---|---|---|---|
| `CAL_REG_SENSOR_RAW` | 0x00000 | 80 KB | tabla cruda del monocromador (binario) |
| `CAL_REG_SENSOR_DOC` | 0x14000 | 32 KB | resultados de sensores (JSON armado por el navegador) |
| `CAL_REG_LED_DOC` | 0x1C000 | 32 KB | resultados de LEDs (JSON armado por el navegador) |
| `CAL_REG_LED_LUT` | 0x24000 | 4 KB | tabla de linealización (binario, la lee `main` al arrancar) |

Cada región lleva cabecera `{magic, len, crc32}`; la cabecera se escribe al final, así que un corte de energía deja la región inválida y no corrupta.
Si el firmware no encuentra la partición, la API responde `no_partition` y la interfaz lo avisa.

### 8.5 API

| Método y ruta | Descripción |
|---|---|
| `GET /api/cal/status` | `storage`, `session{active,start,end,step,as7343,as7341,avg,ts,count,cfg[]}`, `saved{valid,…}`, `sensor_doc`, `led_doc`, `lut{saved,enabled}`, `max_pct` |
| `POST /api/cal/sensor/start` | `{start,end,step,avg,as7343,as7341,ts}` o `{resume:true}`; apaga el LED; devuelve el estado |
| `POST /api/cal/sensor/capture` | `{sensor:"as7343"\|"as7341", nm, dark}` → `{ok, point:{sensor,nm,dark,sat,v[]}}` |
| `POST /api/cal/sensor/remove` | `{sensor, nm, dark}` |
| `POST /api/cal/sensor/save` / `end` | volcar la tabla a flash / cerrar la sesión en RAM |
| `GET /api/cal/sensor` | tabla completa (sesión o flash), enviada por tramos |
| `GET\|POST /api/cal/doc?kind=sensor\|led` | documento JSON de resultados (≤ 32 KB; el equipo solo lo guarda) |
| `GET\|POST /api/cal/led/lut` | `{enabled, r, g, b}` con 11 valores `"0,19,32,…"` cada uno; sin r/g/b solo cambia `enabled` |
| `POST /api/cal/clear` | `{kind: sensor_raw\|sensor_doc\|led_doc\|lut}` |
| `POST /api/led` | acepta `raw:true` (PWM directo, sin linealización) |
| `GET /api/status` | agrega `cal{sensor,led,lut,session}` |

Errores específicos: `busy` (hay un estudio en curso), `cfg_changed`, `too_big`, `no_mem`, `no_partition`.

### 8.6 Informe periódico por el puerto serie

`main` crea la tarea `status_log` que cada `STATUS_LOG_PERIOD_S` (en `main/inc/app_config.h`, 10 s; 0 la desactiva) imprime con el tag `ESTADO`:
estado de la estación (SSID, IP, RSSI), del AP (SSID, IP, clientes), del estudio, tiempo activo y heap libre.

## 9. Estado de implementación

| Parte | Estado |
|---|---|
| Drivers, mux, `sensor_hub`, `led_ctrl`, `app_settings`, `study_engine`, `wifi_manager`, `json_lite` | Implementados |
| `web_server` (24 rutas del §7 + estáticos embebidos) y `main` (arranque en `boot_task`) | Implementados, **sin probar en la placa** |
| Interfaz `www/` | Implementada (probada con `tools/mock_server.js`) |
| `calibration` (§8), módulo Calibración de la interfaz, `/api/cal/*`, linealización en `led_ctrl`, log serie | Implementados; interfaz y lógica de almacenamiento probadas en PC, **sin probar en la placa** |
| Pendiente | Medición de batería, timeout de inactividad del AP, portal cautivo con DNS, validación del PWM contra el rizado real; usar la calibración para reconstruir el espectro de transmitancia (deconvolución con R_k·E_j) |

Notas de integración: el nombre del host mDNS se aplica al obtener IP (un cambio de `net.hostname` rige tras reiniciar);
`main` ya no usa `keys.h` ni credenciales fijas (las redes se cargan desde la app y quedan en NVS).

## 10. Botón BOOT, aviso de IP y consola serie

- **AP forzado** (`wifi_manager_force_ap`): BOOT (GPIO9) mantenido `BOOT_BTN_HOLD_MS` (3 s, `main/inc/app_config.h`). Corta el intento de conexión en curso, desconecta la STA y levanta el AP. Con el AP forzado se desactivan el reintento periódico y el apagado automático; `wifi_manager_connect()` (app o consola) lo libera.
- **Aviso de IP** (`ip_announce`): cada `IP_BEACON_PERIOD_S` (5 s), si hay STA con IP y `web_server_idle_seconds() >= IP_ANNOUNCE_IDLE_S` (30 s), broadcast UDP `ESPECTRO;ip=..;host=..;ssid=..;url=..` al puerto 48500 y línea `ANUNCIO` por serie cada 15 s. La actividad HTTP se mide estampando el tiempo en el `uri_match_fn` del servidor.
- **Consola** (`console_cli`): `esp_console` REPL sobre la consola de menuconfig. Los barridos (`calsens sweep`, `ledcal sweep`) corren en la tarea del REPL, leen líneas con `fgets(stdin)` y usan las mismas rutinas que la API web (`calsens_*`, `calib_led_*`, `sensor_hub_*`), de modo que la tabla guardada es la misma.

## 11. Casos de uso de medición cruda (consola)

- `meas led`: `meas_log` guarda hasta 700 filas `{sensor, color, pwm[3], flags, v[14]}` de la última corrida más una cabecera (`meas_meta_t`) con ganancia/ATIME/ASTEP/promedios de cada sensor. El CSV repite esas condiciones en cada fila. Se exporta por `meas dump` o `GET /api/meas/csv`. Los conteos son los del sensor sin normalizar.
- La secuencia de iluminación (`plan_build`) es única para `meas led`, `meas probe` y `meas plan`, de modo que la medición con la sonda coincide paso a paso.
- `calsens sweep` recorre por defecto un sensor por vez (sin LED); `GET /api/cal/export?what=as7343|as7341` baja un CSV por sensor con las condiciones en la cabecera.
- `sensor cfg` aplica `sensor.<id>.gain|atime|astep` con `app_settings_apply_json` y `sensor_hub_apply`.

## 12. Barridos guiados desde la web (meas_run)

La pantalla **Barridos** (`#barridos`) hace desde el navegador lo que antes se hacia por consola:
1. *Medir LEDs con los sensores*: R, G y B de 0 a 100 % en pasos programables, un sensor por vez (el equipo pide cambiar el slider y espera la confirmacion). CSV en `GET /api/meas/csv`.
2. *Iluminar y medir con la sonda*: el equipo enciende cada condicion y espera (Siguiente / Atras) mientras se registra a mano en WAVES.
3. Monocromador (sin LED): Calibracion → Sensores.

Condiciones de registro (ganancia, ATIME, ASTEP) se editan en la misma pantalla. Motor: `components/meas_run`; API: `/api/meas/{status,start,next,back,cancel,rows,csv}`. La consola rechaza `meas`/`calsens`/`ledcal` mientras haya un barrido web en curso.
