# Theremin v2 (ESP32 · ESP-IDF 6.x)

Reescritura desde cero del prototipo `theremin_v1` adaptada a **ESP-IDF 6.x** (CMake, drivers modulares `esp_driver_dac` / `esp_adc` / `esp_hw_support`, y compatibilidad con Picolibc).

Genera audio continuo de baja latencia mediante **síntesis digital directa (DDS)** enviada al DAC interno del ESP32 por **DMA**, modulando el tono de forma exponencial (lineal en octavas) a partir de una entrada analógica leída por ADC.

---

## Mejoras principales respecto a `theremin_v1`

- **Audio por DMA sin *jitter*:** sustituye la ISR con `timer` + `sin()` en punto flotante por `dac_continuous` en modo asíncrono a frecuencia fija (44.1 kHz por defecto).
- **Motor DDS limpio (`main/synth.c`):** acumulador de fase de 32 bits, 4 tablas precalculadas de 256 muestras (senoidal, triangular, diente de sierra, cuadrada), interpolación lineal entera y suavizado por muestra de frecuencia y volumen para evitar clics.
- **Concurrencia segura (*lock-free*):** los parámetros compartidos entre `app_main` y `audio_task` usan `<stdatomic.h>`.
- **Drivers modernos de ESP-IDF 6.x:** `driver/dac_continuous.h`, `esp_adc/adc_oneshot.h`, `esp_adc/adc_cali.h` y `esp_adc/adc_cali_scheme.h` (con `ADC_ATTEN_DB_12`).
- **Configuración mediante Kconfig:** todos los parámetros clave (frecuencia de muestreo, rango musical, volumen, onda inicial, canal ADC, oversampling) se ajustan desde `idf.py menuconfig`.
- **Filtrado y mapeo musical:** oversampling en cada lectura + filtro paso bajo EMA + mapeo exponencial `f_min * (f_max / f_min)^norm`.

---

## Hardware y Pinout

> **Requisito de chip:** este firmware requiere un SoC con **DAC interno** (**ESP32** clásico o **ESP32-S2**). Chips sin DAC interno (ESP32-S3, C3, C6, etc.) fallarán en compilación gracias a la comprobación `#if !SOC_DAC_SUPPORTED`.

| Señal | GPIO (ESP32) | Periférico / Config | Función |
| --- | --- | --- | --- |
| Entrada analógica (sensor de tono) | `GPIO34` *(configurable)* | `ADC1_CHANNEL_6`, `ADC_BITWIDTH_DEFAULT`, `ADC_ATTEN_DB_12` | Control continuo de frecuencia |
| Salida de audio | `GPIO25` | `DAC_CHANNEL_MASK_CH0` (8 bits, DMA) | Salida de audio analógica (centrada en `128`) |
| Consola / logs | `UART0` | TX/RX por defecto | Diagnóstico y lecturas periódicas |

---

## Estructura del proyecto

```text
theremin_v2/
├── main/
│   ├── CMakeLists.txt     # Registro del componente y dependencias modulares IDF 6.x
│   ├── Kconfig.projbuild  # Menú "Theremin v2 Configuration"
│   ├── main.c             # Lectura ADC, calibración opcional y streaming DAC por DMA
│   ├── synth.c            # Motor DDS (LUTs, interpolación lineal, suavizado)
│   └── synth.h            # API pública del sintetizador
├── .gitignore             # Exclusiones estándar para ESP-IDF (CMake)
├── CMakeLists.txt         # Proyecto raíz CMake
├── README.md              # Documentación del proyecto
└── sdkconfig.defaults     # Valores base (ESP32, 240 MHz, FreeRTOS 1000 Hz)
```

---

## Arquitectura

1. **`audio_task` (prioridad alta):** inicializa `dac_continuous` (`4` descriptores DMA × `512` bytes), registra el callback `IRAM_ATTR` `on_convert_done` y rellena los bloques DMA usando un buffer deslizante que preserva el resto no consumido entre llamadas a `dac_continuous_write_asynchronously()`, evitando discontinuidades de fase.
2. **Motor DDS (`synth.c`):** genera muestras de 8 bits sin signo (`0..255`, DC en `128`) mediante un acumulador de fase de 32 bits, interpolación lineal entre muestras consecutivas de una tabla de 256 entradas (`int8_t`), y rampas suaves de incremento de fase y ganancia.
3. **Bucle de control (`app_main`):** lee `ADC1` con *oversampling*, aplica un filtro exponencial (EMA, `α = 0.25`), mapea el valor normalizado de forma exponencial entre `THEREMIN_FREQ_MIN_HZ` y `THEREMIN_FREQ_MAX_HZ` y actualiza `synth_set_frequency()`. Si el eFuse dispone de calibración, muestra también el voltaje estimado en mV cada `500 ms`.

---

## Opciones de configuración (`menuconfig`)

Ejecuta `idf.py menuconfig` y entra en **`Theremin v2 Configuration`**:

| Opción | Valor por defecto | Rango | Descripción |
| --- | :---: | :---: | --- |
| `THEREMIN_SAMPLE_RATE` | `44100` | `8000–48000` Hz | Frecuencia de muestreo del DAC DMA |
| `THEREMIN_FREQ_MIN_HZ` | `220` | `50–2000` Hz | Tono mínimo (A3) |
| `THEREMIN_FREQ_MAX_HZ` | `1760` | `100–6000` Hz | Tono máximo (A6) |
| `THEREMIN_VOLUME_PERCENT` | `65` | `0–100` % | Volumen inicial |
| `THEREMIN_DEFAULT_WAVEFORM` | Senoidal | 4 ondas | Forma de onda al arrancar |
| `THEREMIN_PITCH_ADC_CHANNEL` | `6` (`GPIO34`) | `0–7` | Canal de `ADC1` |
| `THEREMIN_POLL_PERIOD_MS` | `20` | `5–100` ms | Periodo de lectura del ADC |
| `THEREMIN_ADC_OVERSAMPLE` | `16` | `1–64` | Muestras promediadas por lectura |

---

## Compilación y flasheo (ESP-IDF 6.x)

Con el entorno de **ESP-IDF 6.x** activado (`export.ps1` / `export.sh`):

```bash
cd C:\temp\esp32\theremin_v2

# Configurar el target ESP32
idf.py set-target esp32

# (Opcional) Ajustar parámetros de audio y pinout
idf.py menuconfig

# Compilar
idf.py build

# Flashear y abrir el monitor serie (sustituye COMx por tu puerto)
idf.py -p COMx flash monitor
```
