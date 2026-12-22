#ifndef THEREMIN_APP_CONFIG_H
#define THEREMIN_APP_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "synth.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool muted;
    uint8_t volume_percent;
    theremin_wave_t waveform;
    uint16_t freq_min_hz;
    uint16_t freq_max_hz;
    bool exp_mapping;
    uint16_t adc_min;
    uint16_t adc_max;
    bool invert_pitch;
    float ema_alpha;
    uint8_t adc_oversample;
    uint8_t poll_period_ms;
} theremin_config_t;

typedef struct {
    int adc_raw;
    float adc_ema;
    int adc_mv;
    bool adc_calibrated;
    float adc_norm;
    float freq_hz;
} theremin_telemetry_t;

esp_err_t app_config_init(void);
void app_config_get(theremin_config_t *out);
void app_config_set(const theremin_config_t *in);
esp_err_t app_config_save_nvs(void);
void app_config_reset_defaults(theremin_config_t *out);

void app_telemetry_update(const theremin_telemetry_t *in);
void app_telemetry_get(theremin_telemetry_t *out);

#ifdef __cplusplus
}
#endif

#endif /* THEREMIN_APP_CONFIG_H */
