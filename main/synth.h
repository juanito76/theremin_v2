#ifndef THEREMIN_SYNTH_H
#define THEREMIN_SYNTH_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    THEREMIN_WAVE_SINE = 0,
    THEREMIN_WAVE_TRIANGLE,
    THEREMIN_WAVE_SAWTOOTH,
    THEREMIN_WAVE_SQUARE,
    THEREMIN_WAVE_COUNT
} theremin_wave_t;

typedef struct {
    uint32_t sample_rate_hz;
    uint32_t phase_acc;
    uint32_t current_phase_inc;
    uint16_t current_gain_q8;
    _Atomic uint32_t target_phase_inc;
    _Atomic uint16_t target_gain_q8;
    _Atomic bool muted;
    _Atomic int waveform;
} theremin_synth_t;

void synth_init(theremin_synth_t *synth,
                uint32_t sample_rate_hz,
                float initial_freq_hz,
                uint8_t initial_volume_percent,
                theremin_wave_t initial_wave);

void synth_set_frequency(theremin_synth_t *synth, float freq_hz);
void synth_set_volume(theremin_synth_t *synth, uint8_t volume_percent);
void synth_set_muted(theremin_synth_t *synth, bool muted);
void synth_set_waveform(theremin_synth_t *synth, theremin_wave_t wave);

void synth_render(theremin_synth_t *synth, uint8_t *out_buf, size_t num_samples);

#ifdef __cplusplus
}
#endif

#endif /* THEREMIN_SYNTH_H */
