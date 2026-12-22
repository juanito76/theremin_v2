# Theremin v2 (ESP32 · ESP-IDF 6.x)

Reescritura desde cero del prototipo `theremin_v1` adaptada a **ESP-IDF 6.x** (CMake, componentes modulares y compatibilidad con Picolibc).

Genera audio continuo de baja latencia mediante **síntesis digital directa (DDS)** por **DAC DMA**, controlado por una **LDR** conectada a **`ADC1`**, e incluye un **punto de acceso Wi-Fi WPA2 con portal cautivo** y una **interfaz web en tiempo real** autocontenida (100 % offline) con persistencia en **NVS**.

---

## Características principales

- **Audio por DMA sin *jitter*:** `dac_continuous` en modo asíncrono (`44.1 kHz` por defecto, `8 × 512 B` DMA) con buffer deslizante sin discontinuidades de fase.
- **Motor DDS (`main/synth.c`):** acumulador de fase de 32 bits, 4 tablas de 256 muestras (senoidal, triangular, diente de sierra, cuadrada), interpolación lineal entera, parámetros *lock-free* (`<stdatomic.h>`) y suavizado por muestra de frecuencia, volumen y *mute*.
- **Sin conflicto Wi-Fi + ADC:** la LDR usa **`ADC1`** (`GPIO34`), por lo que no entra en conflicto con el Wi-Fi (la restricción del ESP32 solo afecta a `ADC2`).
- **Aislamiento de núcleos:**
  - **Core 1:** `audio_task` (prioridad alta) dedicada en exclusiva a alimentar el DAC por DMA.
  - **Core 0:** pila Wi-Fi, servidor DNS de portal cautivo y servidor HTTP (`esp_http_server`).
- **Bajo ruido RF:** potencia TX del SoftAP limitada por defecto a `11 dBm` (`44` cuartos de dBm) para reducir picos en el raíl de `3.3 V`.
- **Wi-Fi SoftAP WPA2 + Portal Cautivo:** red propia (`Theremin-ESP32`, contraseña configurable en `menuconfig`) con servidor DNS en `UDP/53` y redirección HTTP `302` automática a `http://192.168.4.1/`.
- **Panel web offline (`main/web/index.html`):**
  - Lectura en directo de la LDR (`raw`, `ema`, `mV` calibrados, `%` normalizado), frecuencia (`Hz`) y nota musical + desviación en *cents*.
  - Gráfica `<canvas>` en tiempo real con límites `adc_min` / `adc_max`.
  - Control instantáneo en RAM (sin cortes por escritura en Flash) de: *mute*, volumen, forma de onda, rango de frecuencias, curva exponencial/lineal, inversión de sentido, filtro EMA, *oversampling* y periodo de lectura.
  - Calibración de la LDR en un clic (**Capturar mínimo** / **Capturar máximo**).
  - Botones explícitos **Guardar en Flash (NVS)** y **Restaurar defaults**.

---

## Hardware y Pinout

> **Requisito de chip:** requiere un SoC con **DAC interno** (**ESP32** clásico o **ESP32-S2**). Chips sin DAC interno (ESP32-S3, C3, C6, etc.) se rechazan en compilación mediante `#if !SOC_DAC_SUPPORTED`.

| Señal | GPIO (ESP32) | Periférico / Config | Función |
| --- | --- | --- | --- |
| Sensor de tono (LDR) | `GPIO34` *(configurable)* | `ADC1_CHANNEL_6`, `ADC_BITWIDTH_DEFAULT`, `ADC_ATTEN_DB_12` | Control continuo de frecuencia (sin conflicto con Wi-Fi) |
| Salida de audio | `GPIO25` | `DAC_CHANNEL_MASK_CH0` (8 bits, DMA) | Salida analógica centrada en `128` |
| Consola / logs | `UART0` | TX/RX por defecto | Diagnóstico y telemetría periódica |

*Sugerencia hardware:* añadir un condensador cerámico de `100 nF` entre el nodo de la LDR (`GPIO34`) y `GND` ayuda a filtrar aún más el ruido de alta frecuencia.

---

## Estructura del proyecto

```text
theremin_v2/
├── main/
│   ├── CMakeLists.txt     # Registro del componente, dependencias IDF 6.x y EMBED_TXTFILES
│   ├── idf_component.yml  # Dependencia gestionada espressif/cjson (IDF 6.x)
│   ├── Kconfig.projbuild  # Menú "Theremin v2 Configuration" (audio, ADC y Wi-Fi AP)
│   ├── main.c             # Orquestación, audio_task (Core 1) y bucle ADC/LDR
│   ├── synth.h / synth.c  # Motor DDS (LUTs, interpolación, suavizado, mute)
│   ├── app_config.h / .c  # Configuración thread-safe + persistencia en NVS
│   ├── wifi_ap.h / .c     # SoftAP WPA2 con potencia TX configurable
│   ├── dns_server.h / .c  # Servidor DNS mínimo (UDP/53) para portal cautivo
│   ├── web_server.h / .c  # Servidor HTTP + API REST JSON + redirección 302
│   └── web/
│       └── index.html     # Interfaz web autocontenida (embebida en firmware)
├── .gitignore             # Exclusiones estándar ESP-IDF (CMake)
├── CMakeLists.txt         # Proyecto raíz CMake
├── README.md              # Documentación del proyecto
└── sdkconfig.defaults     # Valores base (ESP32, 240 MHz, FreeRTOS 1000 Hz, HTTPD)
```

---

## API REST

| Método | Ruta | Descripción |
| :---: | --- | --- |
| `GET` | `/` | Sirve la interfaz web embebida (`index.html`). |
| `GET` | `/api/status` | Telemetría en vivo: `adc_raw`, `adc_ema`, `adc_mv`, `adc_calibrated`, `adc_norm`, `freq_hz`, `wifi_clients`. |
| `GET` | `/api/config` | Devuelve la configuración activa en RAM. |
| `POST` | `/api/config` | Actualiza parcialmente los parámetros en RAM (sin cortes de audio) y devuelve la configuración validada. |
| `POST` | `/api/config/save` | Guarda la configuración actual en NVS (Flash). |
| `POST` | `/api/config/reset` | Restaura los valores por defecto en RAM y borra la entrada guardada en NVS. |

Las peticiones desconocidas fuera de `/api/*` responden con `302 Found` hacia `http://192.168.4.1/` para disparar el portal cautivo en Android, iOS y Windows.

---

## Configuración (`menuconfig`)

Ejecuta `idf.py menuconfig` → **`Theremin v2 Configuration`**:

### Audio y sensor
| Opción | Por defecto | Rango | Descripción |
| --- | :---: | :---: | --- |
| `THEREMIN_SAMPLE_RATE` | `44100` | `8000–48000` Hz | Frecuencia de muestreo del DAC DMA |
| `THEREMIN_FREQ_MIN_HZ` | `220` | `50–2000` Hz | Frecuencia mínima inicial (A3) |
| `THEREMIN_FREQ_MAX_HZ` | `1760` | `100–6000` Hz | Frecuencia máxima inicial (A6) |
| `THEREMIN_VOLUME_PERCENT` | `65` | `0–100` % | Volumen inicial |
| `THEREMIN_DEFAULT_WAVEFORM` | Senoidal | 4 ondas | Forma de onda inicial |
| `THEREMIN_PITCH_ADC_CHANNEL` | `6` (`GPIO34`) | `0–7` | Canal de `ADC1` para la LDR |
| `THEREMIN_POLL_PERIOD_MS` | `20` | `5–100` ms | Periodo de lectura del ADC |
| `THEREMIN_ADC_OVERSAMPLE` | `16` | `1–64` | Muestras promediadas por lectura |

### Wi-Fi SoftAP y Portal Cautivo
| Opción | Por defecto | Descripción |
| --- | :---: | --- |
| `THEREMIN_WIFI_SSID` | `Theremin-ESP32` | Nombre de la red Wi-Fi |
| `THEREMIN_WIFI_PASSWORD` | `theremin1234` | Contraseña WPA2-PSK (8–63 caracteres) |
| `THEREMIN_WIFI_CHANNEL` | `1` | Canal 2.4 GHz (`1–13`) |
| `THEREMIN_WIFI_MAX_CONN` | `4` | Máximo de clientes simultáneos (`1–4`) |
| `THEREMIN_WIFI_TX_POWER_QDBM` | `44` (`11 dBm`) | Potencia máxima TX en cuartos de dBm (`8–78`) |

---

## Compilación, flasheo y uso

Con el entorno de **ESP-IDF 6.x** activado:

```bash
cd C:\temp\esp32\theremin_v2

idf.py set-target esp32
idf.py menuconfig          # opcional: cambia SSID/contraseña Wi-Fi, canal ADC, etc.
idf.py build
idf.py -p COMx flash monitor
```

1. Conéctate desde tu móvil o PC a la red **`Theremin-ESP32`** (contraseña por defecto: **`theremin1234`**).
2. El portal cautivo abrirá automáticamente el panel; si no se abre, visita **`http://192.168.4.1/`**.
3. Ajusta y calibra la LDR (**Capturar mínimo** tapando la LDR y **Capturar máximo** con luz ambiente) y pulsa **Guardar en Flash (NVS)**.
