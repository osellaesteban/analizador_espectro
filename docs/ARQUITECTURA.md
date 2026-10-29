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


## 8. Estado de implementación

| Parte | Estado |
|---|---|
| Drivers, mux, `sensor_hub`, `led_ctrl`, `app_settings`, `study_engine`, `wifi_manager`, `json_lite` | Implementados |
| `web_server` (24 rutas del §7 + estáticos embebidos) y `main` (arranque en `boot_task`) | Implementados, **sin probar en la placa** |
| Interfaz `www/` | Implementada (probada con `tools/mock_server.js`) |
| Pendiente | Medición de batería, timeout de inactividad del AP, portal cautivo con DNS, validación del PWM contra el rizado real |

Notas de integración: el nombre del host mDNS se aplica al obtener IP (un cambio de `net.hostname` rige tras reiniciar);
`main` ya no usa `keys.h` ni credenciales fijas (las redes se cargan desde la app y quedan en NVS).
