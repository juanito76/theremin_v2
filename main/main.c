#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "driver/dac_continuous.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_chip_info.h"
#include "esp_err.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#include "synth.h"

#if !SOC_DAC_SUPPORTED
#error "Este firmware requiere un SoC con DAC interno (ESP32 o ESP32-S2)."
#endif

#if CONFIG_THEREMIN_WAVE_SINE_DEFAULT
#define DEFAULT_WAVEFORM THEREMIN_WAVE_SINE
#elif CONFIG_THEREMIN_WAVE_TRIANGLE_DEFAULT
#define DEFAULT_WAVEFORM THEREMIN_WAVE_TRIANGLE
#elif CONFIG_THEREMIN_WAVE_SAWTOOTH_DEFAULT
#define DEFAULT_WAVEFORM THEREMIN_WAVE_SAWTOOTH
#elif CONFIG_THEREMIN_WAVE_SQUARE_DEFAULT
#define DEFAULT_WAVEFORM THEREMIN_WAVE_SQUARE
#else
#define DEFAULT_WAVEFORM THEREMIN_WAVE_SINE
#endif

#define DAC_DMA_DESC_NUM    4
#define DAC_DMA_BUF_SIZE    512
#define AUDIO_TASK_STACK    4096
#define AUDIO_TASK_PRIO     (configMAX_PRIORITIES - 2)
#define ADC_EMA_ALPHA       0.25f
#define ADC_MAX_RAW         4095.0f
#define LOG_INTERVAL_MS     500

static const char *TAG = "theremin_v2";
static theremin_synth_t s_synth;

static bool IRAM_ATTR dac_on_convert_done_cb(dac_continuous_handle_t handle,
                                             const dac_event_data_t *event,
                                             void *user_data)
{
    (void)handle;
    QueueHandle_t que = (QueueHandle_t)user_data;
    BaseType_t need_yield = pdFALSE;

    /* Si la cola está llena, descartar el evento más antiguo para no bloquear la ISR */
    if (xQueueIsQueueFullFromISR(que)) {
        dac_event_data_t dummy;
        xQueueReceiveFromISR(que, &dummy, &need_yield);
    }
    xQueueSendFromISR(que, event, &need_yield);
    return need_yield == pdTRUE;
}

static void audio_task(void *arg)
{
    (void)arg;

    QueueHandle_t evt_que = xQueueCreate(DAC_DMA_DESC_NUM, sizeof(dac_event_data_t));
    if (evt_que == NULL) {
        ESP_LOGE(TAG, "No se pudo crear la cola de eventos del DAC");
        vTaskDelete(NULL);
        return;
    }

    dac_continuous_handle_t dac_handle = NULL;
    dac_continuous_config_t dac_cfg = {
        .chan_mask = DAC_CHANNEL_MASK_CH0, /* GPIO25 en ESP32 */
        .desc_num = DAC_DMA_DESC_NUM,
        .buf_size = DAC_DMA_BUF_SIZE,
        .freq_hz = (uint32_t)CONFIG_THEREMIN_SAMPLE_RATE,
        .offset = 0,
        .clk_src = DAC_DIGI_CLK_SRC_DEFAULT,
        .chan_mode = DAC_CHANNEL_MODE_SIMUL,
    };

    ESP_ERROR_CHECK(dac_continuous_new_channels(&dac_cfg, &dac_handle));

    dac_event_callbacks_t cbs = {
        .on_convert_done = dac_on_convert_done_cb,
    };
    ESP_ERROR_CHECK(dac_continuous_register_event_callback(dac_handle, &cbs, evt_que));
    ESP_ERROR_CHECK(dac_continuous_enable(dac_handle));
    ESP_ERROR_CHECK(dac_continuous_start_async_writing(dac_handle));

    ESP_LOGI(TAG, "DAC continuo iniciado: CH0 (GPIO25), %" PRIu32 " Hz, DMA %dx%d B",
             (uint32_t)CONFIG_THEREMIN_SAMPLE_RATE, DAC_DMA_DESC_NUM, DAC_DMA_BUF_SIZE);

    /* Buffer deslizante para preservar el resto no consumido entre bloques DMA */
    static uint8_t synth_buf[DAC_DMA_BUF_SIZE];
    size_t offset = 0;
    size_t pending = 0;

    while (1) {
        dac_event_data_t evt_data;
        if (xQueueReceive(evt_que, &evt_data, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        if (pending < DAC_DMA_BUF_SIZE) {
            if (offset > 0 && pending > 0) {
                memmove(synth_buf, synth_buf + offset, pending);
            }
            offset = 0;
            synth_render(&s_synth, synth_buf + pending, DAC_DMA_BUF_SIZE - pending);
            pending = DAC_DMA_BUF_SIZE;
        }

        size_t loaded = 0;
        esp_err_t err = dac_continuous_write_asynchronously(
            dac_handle,
            evt_data.buf,
            evt_data.buf_size,
            synth_buf + offset,
            pending,
            &loaded
        );
        if (err == ESP_OK) {
            offset += loaded;
            pending -= loaded;
        } else {
            ESP_LOGW(TAG, "Error en escritura asíncrona DAC: %s", esp_err_to_name(err));
        }
    }
}

static bool adc_calibration_init(adc_unit_t unit,
                                 adc_atten_t atten,
                                 adc_bitwidth_t bitwidth,
                                 adc_cali_handle_t *out_handle)
{
    adc_cali_handle_t handle = NULL;
    esp_err_t ret = ESP_FAIL;
    bool calibrated = false;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    if (!calibrated) {
        adc_cali_curve_fitting_config_t cali_cfg = {
            .unit_id = unit,
            .atten = atten,
            .bitwidth = bitwidth,
        };
        ret = adc_cali_create_scheme_curve_fitting(&cali_cfg, &handle);
        if (ret == ESP_OK) {
            calibrated = true;
            ESP_LOGI(TAG, "Calibración ADC habilitada (Curve Fitting)");
        }
    }
#endif

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (!calibrated) {
        adc_cali_line_fitting_config_t cali_cfg = {
            .unit_id = unit,
            .atten = atten,
            .bitwidth = bitwidth,
            .default_vref = 0,
        };
        ret = adc_cali_create_scheme_line_fitting(&cali_cfg, &handle);
        if (ret == ESP_OK) {
            calibrated = true;
            ESP_LOGI(TAG, "Calibración ADC habilitada (Line Fitting)");
        }
    }
#endif

    if (!calibrated) {
        ESP_LOGW(TAG, "Calibración eFuse no disponible; se usará solo el valor crudo del ADC");
    }

    *out_handle = handle;
    return calibrated;
}

static float map_adc_to_freq(float raw_filtered)
{
    float norm = raw_filtered / ADC_MAX_RAW;
    if (norm < 0.0f) {
        norm = 0.0f;
    } else if (norm > 1.0f) {
        norm = 1.0f;
    }

    float f_min = (float)CONFIG_THEREMIN_FREQ_MIN_HZ;
    float f_max = (float)CONFIG_THEREMIN_FREQ_MAX_HZ;
    if (f_max <= f_min) {
        return f_min;
    }

    /* Mapeo exponencial: respuesta perceptual lineal en octavas/semitonos */
    return f_min * powf(f_max / f_min, norm);
}

void app_main(void)
{
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    ESP_LOGI(TAG, "Theremin v2 (ESP-IDF 6.x) | ESP32 %d cores, rev v%d.%d",
             chip_info.cores,
             chip_info.revision / 100,
             chip_info.revision % 100);
    ESP_LOGI(TAG, "Rango: %" PRIu32 " - %" PRIu32 " Hz | Vol: %" PRIu32 "%% | ADC1 CH%d",
             (uint32_t)CONFIG_THEREMIN_FREQ_MIN_HZ,
             (uint32_t)CONFIG_THEREMIN_FREQ_MAX_HZ,
             (uint32_t)CONFIG_THEREMIN_VOLUME_PERCENT,
             CONFIG_THEREMIN_PITCH_ADC_CHANNEL);

    synth_init(&s_synth,
               (uint32_t)CONFIG_THEREMIN_SAMPLE_RATE,
               (float)CONFIG_THEREMIN_FREQ_MIN_HZ,
               (uint8_t)CONFIG_THEREMIN_VOLUME_PERCENT,
               DEFAULT_WAVEFORM);

    BaseType_t task_ok = xTaskCreate(audio_task,
                                     "audio_task",
                                     AUDIO_TASK_STACK,
                                     NULL,
                                     AUDIO_TASK_PRIO,
                                     NULL);
    if (task_ok != pdPASS) {
        ESP_LOGE(TAG, "Error al crear audio_task");
        return;
    }

    const adc_unit_t adc_unit = ADC_UNIT_1;
    const adc_channel_t adc_channel = (adc_channel_t)CONFIG_THEREMIN_PITCH_ADC_CHANNEL;
    const adc_atten_t adc_atten = ADC_ATTEN_DB_12;
    const adc_bitwidth_t adc_bitwidth = ADC_BITWIDTH_DEFAULT;

    adc_oneshot_unit_handle_t adc_handle = NULL;
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = adc_unit,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &adc_handle));

    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = adc_bitwidth,
        .atten = adc_atten,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, adc_channel, &chan_cfg));

    adc_cali_handle_t cali_handle = NULL;
    bool has_cali = adc_calibration_init(adc_unit, adc_atten, adc_bitwidth, &cali_handle);

    bool ema_initialized = false;
    float adc_ema = 0.0f;
    uint32_t elapsed_ms = 0;

    while (1) {
        uint32_t acc = 0;
        uint32_t valid_samples = 0;

        for (int i = 0; i < CONFIG_THEREMIN_ADC_OVERSAMPLE; i++) {
            int raw = 0;
            esp_err_t err = adc_oneshot_read(adc_handle, adc_channel, &raw);
            if (err == ESP_OK) {
                acc += (uint32_t)raw;
                valid_samples++;
            } else if (err != ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG, "Error en lectura ADC: %s", esp_err_to_name(err));
            }
        }

        if (valid_samples > 0U) {
            float avg_raw = (float)acc / (float)valid_samples;
            if (!ema_initialized) {
                adc_ema = avg_raw;
                ema_initialized = true;
            } else {
                adc_ema = (ADC_EMA_ALPHA * avg_raw) + ((1.0f - ADC_EMA_ALPHA) * adc_ema);
            }

            float freq_hz = map_adc_to_freq(adc_ema);
            synth_set_frequency(&s_synth, freq_hz);

            elapsed_ms += (uint32_t)CONFIG_THEREMIN_POLL_PERIOD_MS;
            if (elapsed_ms >= LOG_INTERVAL_MS) {
                elapsed_ms = 0;
                if (has_cali) {
                    int voltage_mv = 0;
                    if (adc_cali_raw_to_voltage(cali_handle, (int)lroundf(adc_ema), &voltage_mv) == ESP_OK) {
                        ESP_LOGI(TAG, "ADC raw: %.1f (%d mV) -> %.1f Hz", adc_ema, voltage_mv, freq_hz);
                    } else {
                        ESP_LOGI(TAG, "ADC raw: %.1f -> %.1f Hz", adc_ema, freq_hz);
                    }
                } else {
                    ESP_LOGI(TAG, "ADC raw: %.1f -> %.1f Hz", adc_ema, freq_hz);
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(CONFIG_THEREMIN_POLL_PERIOD_MS));
    }
}
