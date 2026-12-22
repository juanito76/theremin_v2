#include "app_config.h"

#include <math.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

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

#define NVS_NAMESPACE    "theremin"
#define NVS_KEY_CFG      "cfg"
#define NVS_CFG_MAGIC    0x54485232UL /* "THR2" */
#define NVS_CFG_VERSION  1UL

typedef struct {
    uint32_t magic;
    uint32_t version;
    theremin_config_t cfg;
} nvs_cfg_blob_t;

static const char *TAG = "app_config";
static SemaphoreHandle_t s_mutex = NULL;
static theremin_config_t s_cfg;
static theremin_telemetry_t s_telem;

static void load_defaults(theremin_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->muted = false;
    cfg->volume_percent = (uint8_t)CONFIG_THEREMIN_VOLUME_PERCENT;
    cfg->waveform = DEFAULT_WAVEFORM;
    cfg->freq_min_hz = (uint16_t)CONFIG_THEREMIN_FREQ_MIN_HZ;
    cfg->freq_max_hz = (uint16_t)CONFIG_THEREMIN_FREQ_MAX_HZ;
    cfg->exp_mapping = true;
    cfg->adc_min = 0U;
    cfg->adc_max = 4095U;
    cfg->invert_pitch = false;
    cfg->ema_alpha = 0.25f;
    cfg->adc_oversample = (uint8_t)CONFIG_THEREMIN_ADC_OVERSAMPLE;
    cfg->poll_period_ms = (uint8_t)CONFIG_THEREMIN_POLL_PERIOD_MS;
}

static void sanitize_config(theremin_config_t *cfg)
{
    if (cfg->volume_percent > 100U) {
        cfg->volume_percent = 100U;
    }

    if ((int)cfg->waveform < 0 || cfg->waveform >= THEREMIN_WAVE_COUNT) {
        cfg->waveform = THEREMIN_WAVE_SINE;
    }

    if (cfg->freq_min_hz < 50U) {
        cfg->freq_min_hz = 50U;
    } else if (cfg->freq_min_hz > 5950U) {
        cfg->freq_min_hz = 5950U;
    }

    if (cfg->freq_max_hz < (uint16_t)(cfg->freq_min_hz + 10U)) {
        cfg->freq_max_hz = (uint16_t)(cfg->freq_min_hz + 10U);
    } else if (cfg->freq_max_hz > 6000U) {
        cfg->freq_max_hz = 6000U;
    }

    if (cfg->adc_min > 4095U) {
        cfg->adc_min = 4095U;
    }
    if (cfg->adc_max > 4095U) {
        cfg->adc_max = 4095U;
    }
    if (cfg->adc_min == cfg->adc_max) {
        if (cfg->adc_max < 4095U) {
            cfg->adc_max++;
        } else {
            cfg->adc_min--;
        }
    }

    if (!isfinite(cfg->ema_alpha)) {
        cfg->ema_alpha = 0.25f;
    } else if (cfg->ema_alpha < 0.02f) {
        cfg->ema_alpha = 0.02f;
    } else if (cfg->ema_alpha > 1.0f) {
        cfg->ema_alpha = 1.0f;
    }

    if (cfg->adc_oversample < 1U) {
        cfg->adc_oversample = 1U;
    } else if (cfg->adc_oversample > 64U) {
        cfg->adc_oversample = 64U;
    }

    if (cfg->poll_period_ms < 5U) {
        cfg->poll_period_ms = 5U;
    } else if (cfg->poll_period_ms > 100U) {
        cfg->poll_period_ms = 100U;
    }
}

static void try_load_nvs(theremin_config_t *cfg)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "Sin configuración previa en NVS; usando valores por defecto");
        return;
    }

    nvs_cfg_blob_t blob;
    size_t required = sizeof(blob);
    err = nvs_get_blob(handle, NVS_KEY_CFG, &blob, &required);
    nvs_close(handle);

    if (err == ESP_OK && required == sizeof(blob) &&
        blob.magic == NVS_CFG_MAGIC && blob.version == NVS_CFG_VERSION) {
        *cfg = blob.cfg;
        sanitize_config(cfg);
        ESP_LOGI(TAG, "Configuración cargada desde NVS");
    } else {
        ESP_LOGI(TAG, "Blob NVS ausente o incompatible; usando valores por defecto");
    }
}

esp_err_t app_config_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "Reinicializando partición NVS (%s)", esp_err_to_name(err));
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Error inicializando NVS: %s", esp_err_to_name(err));
        return err;
    }

    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    load_defaults(&s_cfg);
    sanitize_config(&s_cfg);
    try_load_nvs(&s_cfg);

    memset(&s_telem, 0, sizeof(s_telem));
    s_telem.adc_mv = -1;
    s_telem.adc_calibrated = false;

    return ESP_OK;
}

void app_config_get(theremin_config_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_cfg;
    xSemaphoreGive(s_mutex);
}

void app_config_set(const theremin_config_t *in)
{
    if (in == NULL) {
        return;
    }
    theremin_config_t clean = *in;
    sanitize_config(&clean);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_cfg = clean;
    xSemaphoreGive(s_mutex);
}

esp_err_t app_config_save_nvs(void)
{
    nvs_cfg_blob_t blob = {
        .magic = NVS_CFG_MAGIC,
        .version = NVS_CFG_VERSION,
    };

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    blob.cfg = s_cfg;
    xSemaphoreGive(s_mutex);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open falló: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_blob(handle, NVS_KEY_CFG, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Configuración guardada en NVS");
    } else {
        ESP_LOGE(TAG, "Error guardando configuración en NVS: %s", esp_err_to_name(err));
    }
    return err;
}

void app_config_reset_defaults(theremin_config_t *out)
{
    theremin_config_t def;
    load_defaults(&def);
    sanitize_config(&def);

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_cfg = def;
    xSemaphoreGive(s_mutex);

    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        esp_err_t err = nvs_erase_key(handle, NVS_KEY_CFG);
        if (err == ESP_OK) {
            nvs_commit(handle);
        }
        nvs_close(handle);
    }

    ESP_LOGI(TAG, "Configuración restaurada a valores por defecto");
    if (out != NULL) {
        *out = def;
    }
}

void app_telemetry_update(const theremin_telemetry_t *in)
{
    if (in == NULL) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_telem = *in;
    xSemaphoreGive(s_mutex);
}

void app_telemetry_get(theremin_telemetry_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out = s_telem;
    xSemaphoreGive(s_mutex);
}
