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

#include "app_config.h"
#include "dns_server.h"
#include "synth.h"
#include "web_server.h"
#include "wifi_ap.h"

#if !SOC_DAC_SUPPORTED
#error "Este firmware requiere un SoC con DAC interno (ESP32 o ESP32-S2)."
#endif

#define DAC_DMA_DESC_NUM    8
#define DAC_DMA_BUF_SIZE    512
#define AUDIO_TASK_STACK    4096
#define AUDIO_TASK_PRIO     (configMAX_PRIORITIES - 2)
#define AUDIO_TASK_CORE     1
#define LOG_INTERVAL_MS     1000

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

    ESP_LOGI(TAG, "DAC continuo iniciado en Core %d: CH0 (GPIO25), %" PRIu32 " Hz, DMA %dx%d B",
             AUDIO_TASK_CORE, (uint32_t)CONFIG_THEREMIN_SAMPLE_RATE, DAC_DMA_DESC_NUM, DAC_DMA_BUF_SIZE);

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

static float normalize_adc(float raw_filtered, const theremin_config_t *cfg)
{
    float lo = (float)cfg->adc_min;
    float hi = (float)cfg->adc_max;
    float norm = 0.0f;

    if (hi > lo) {
        norm = (raw_filtered - lo) / (hi - lo);
    } else if (lo > hi) {
        norm = (lo - raw_filtered) / (lo - hi);
    }

    if (norm < 0.0f) {
        norm = 0.0f;
    } else if (norm > 1.0f) {
        norm = 1.0f;
    }

    if (cfg->invert_pitch) {
        norm = 1.0f - norm;
    }
    return norm;
}

static float map_norm_to_freq(float norm, const theremin_config_t *cfg)
{
    float f_min = (float)cfg->freq_min_hz;
    float f_max = (float)cfg->freq_max_hz;
    if (f_max <= f_min) {
        return f_min;
    }

    if (cfg->exp_mapping) {
        /* Mapeo exponencial: respuesta perceptual lineal en octavas/semitonos */
        return f_min * powf(f_max / f_min, norm);
    }

    return f_min + ((f_max - f_min) * norm);
}

void app_main(void)
{
    ESP_ERROR_CHECK(app_config_init());

    theremin_config_t cfg;
    app_config_get(&cfg);

    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);
    ESP_LOGI(TAG, "Theremin v2 (ESP-IDF 6.x) | ESP32 %d cores, rev v%d.%d",
             chip_info.cores,
             chip_info.revision / 100,
             chip_info.revision % 100);
    ESP_LOGI(TAG, "Rango: %" PRIu16 " - %" PRIu16 " Hz | Vol: %" PRIu8 "%% | Onda: %d | Mute: %s | ADC1 CH%d",
             cfg.freq_min_hz,
             cfg.freq_max_hz,
             cfg.volume_percent,
             (int)cfg.waveform,
             cfg.muted ? "ON" : "OFF",
             CONFIG_THEREMIN_PITCH_ADC_CHANNEL);

    synth_init(&s_synth,
               (uint32_t)CONFIG_THEREMIN_SAMPLE_RATE,
               (float)cfg.freq_min_hz,
               cfg.volume_percent,
               cfg.waveform);
    synth_set_muted(&s_synth, cfg.muted);

    /* Aislamos el audio en Core 1 para evitar interferencias de Wi-Fi/LwIP/HTTP (Core 0) */
    BaseType_t task_ok = xTaskCreatePinnedToCore(audio_task,
                                                 "audio_task",
                                                 AUDIO_TASK_STACK,
                                                 NULL,
                                                 AUDIO_TASK_PRIO,
                                                 NULL,
                                                 AUDIO_TASK_CORE);
    if (task_ok != pdPASS) {
        ESP_LOGE(TAG, "Error al crear audio_task");
        return;
    }

    ESP_ERROR_CHECK(wifi_ap_init());
    ESP_ERROR_CHECK(dns_server_start(wifi_ap_get_ip_addr()));
    ESP_ERROR_CHECK(web_server_start(&s_synth));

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
        app_config_get(&cfg);

        uint32_t acc = 0;
        uint32_t valid_samples = 0;
        int last_raw = 0;

        for (uint8_t i = 0; i < cfg.adc_oversample; i++) {
            int raw = 0;
            esp_err_t err = adc_oneshot_read(adc_handle, adc_channel, &raw);
            if (err == ESP_OK) {
                last_raw = raw;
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
                adc_ema = (cfg.ema_alpha * avg_raw) + ((1.0f - cfg.ema_alpha) * adc_ema);
            }

            float norm = normalize_adc(adc_ema, &cfg);
            float freq_hz = map_norm_to_freq(norm, &cfg);
            synth_set_frequency(&s_synth, freq_hz);

            int voltage_mv = -1;
            bool mv_ok = false;
            if (has_cali) {
                if (adc_cali_raw_to_voltage(cali_handle, (int)lroundf(adc_ema), &voltage_mv) == ESP_OK) {
                    mv_ok = true;
                }
            }

            theremin_telemetry_t telem = {
                .adc_raw = last_raw,
                .adc_ema = adc_ema,
                .adc_mv = mv_ok ? voltage_mv : -1,
                .adc_calibrated = mv_ok,
                .adc_norm = norm,
                .freq_hz = freq_hz,
            };
            app_telemetry_update(&telem);

            elapsed_ms += (uint32_t)cfg.poll_period_ms;
            if (elapsed_ms >= LOG_INTERVAL_MS) {
                elapsed_ms = 0;
                if (mv_ok) {
                    ESP_LOGI(TAG, "LDR raw=%d ema=%.1f (%d mV, %d%%) -> %.1f Hz | Wi-Fi cli=%d",
                             last_raw, adc_ema, voltage_mv, (int)lroundf(norm * 100.0f),
                             freq_hz, wifi_ap_get_client_count());
                } else {
                    ESP_LOGI(TAG, "LDR raw=%d ema=%.1f (%d%%) -> %.1f Hz | Wi-Fi cli=%d",
                             last_raw, adc_ema, (int)lroundf(norm * 100.0f),
                             freq_hz, wifi_ap_get_client_count());
                }
            }
        }

        vTaskDelay(pdMS_TO_TICKS(cfg.poll_period_ms));
    }
}
