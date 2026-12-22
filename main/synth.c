#include "synth.h"

#include <math.h>
#include <stdbool.h>

#define SYNTH_LUT_SIZE 256U
#define SYNTH_TWO_PI   6.28318530717958647692f

static int8_t s_luts[THEREMIN_WAVE_COUNT][SYNTH_LUT_SIZE];
static bool s_luts_ready = false;

static void init_luts_once(void)
{
    if (s_luts_ready) {
        return;
    }

    for (uint32_t i = 0; i < SYNTH_LUT_SIZE; i++) {
        /* Senoidal: -127 .. +127 */
        float angle = SYNTH_TWO_PI * (float)i / (float)SYNTH_LUT_SIZE;
        s_luts[THEREMIN_WAVE_SINE][i] = (int8_t)lroundf(sinf(angle) * 127.0f);

        /* Triangular simétrica: -127 -> +127 -> -127 */
        int32_t tri = (i < (SYNTH_LUT_SIZE / 2U))
                          ? (-127 + (int32_t)(i * 2U))
                          : (127 - (int32_t)((i - (SYNTH_LUT_SIZE / 2U)) * 2U));
        s_luts[THEREMIN_WAVE_TRIANGLE][i] = (int8_t)tri;

        /* Diente de sierra ascendente: -127 -> +127 */
        int32_t saw = -127 + (int32_t)((i * 254U) / (SYNTH_LUT_SIZE - 1U));
        s_luts[THEREMIN_WAVE_SAWTOOTH][i] = (int8_t)saw;

        /* Cuadrada con ciclo de trabajo 50% */
        s_luts[THEREMIN_WAVE_SQUARE][i] = (i < (SYNTH_LUT_SIZE / 2U)) ? 127 : -127;
    }

    s_luts_ready = true;
}

static uint32_t freq_to_phase_inc(float freq_hz, uint32_t sample_rate_hz)
{
    if (sample_rate_hz == 0U || freq_hz <= 0.0f) {
        return 0U;
    }

    float max_freq = (float)sample_rate_hz * 0.45f;
    if (freq_hz > max_freq) {
        freq_hz = max_freq;
    }

    double inc = ((double)freq_hz * 4294967296.0) / (double)sample_rate_hz;
    return (uint32_t)inc;
}

static uint16_t volume_to_gain_q8(uint8_t volume_percent)
{
    if (volume_percent > 100U) {
        volume_percent = 100U;
    }
    return (uint16_t)(((uint32_t)volume_percent * 256U + 50U) / 100U);
}

void synth_init(theremin_synth_t *synth,
                uint32_t sample_rate_hz,
                float initial_freq_hz,
                uint8_t initial_volume_percent,
                theremin_wave_t initial_wave)
{
    if (synth == NULL) {
        return;
    }

    init_luts_once();

    uint32_t init_inc = freq_to_phase_inc(initial_freq_hz, sample_rate_hz);
    uint16_t init_gain = volume_to_gain_q8(initial_volume_percent);
    int wave = (int)initial_wave;
    if (wave < 0 || wave >= (int)THEREMIN_WAVE_COUNT) {
        wave = (int)THEREMIN_WAVE_SINE;
    }

    synth->sample_rate_hz = sample_rate_hz;
    synth->phase_acc = 0U;
    synth->current_phase_inc = init_inc;
    synth->current_gain_q8 = init_gain;

    atomic_init(&synth->target_phase_inc, init_inc);
    atomic_init(&synth->target_gain_q8, init_gain);
    atomic_init(&synth->muted, false);
    atomic_init(&synth->waveform, wave);
}

void synth_set_frequency(theremin_synth_t *synth, float freq_hz)
{
    if (synth == NULL) {
        return;
    }
    uint32_t inc = freq_to_phase_inc(freq_hz, synth->sample_rate_hz);
    atomic_store_explicit(&synth->target_phase_inc, inc, memory_order_relaxed);
}

void synth_set_volume(theremin_synth_t *synth, uint8_t volume_percent)
{
    if (synth == NULL) {
        return;
    }
    uint16_t gain = volume_to_gain_q8(volume_percent);
    atomic_store_explicit(&synth->target_gain_q8, gain, memory_order_relaxed);
}

void synth_set_muted(theremin_synth_t *synth, bool muted)
{
    if (synth == NULL) {
        return;
    }
    atomic_store_explicit(&synth->muted, muted, memory_order_relaxed);
}

void synth_set_waveform(theremin_synth_t *synth, theremin_wave_t wave)
{
    if (synth == NULL) {
        return;
    }
    if (wave >= THEREMIN_WAVE_COUNT) {
        return;
    }
    atomic_store_explicit(&synth->waveform, (int)wave, memory_order_relaxed);
}

void synth_render(theremin_synth_t *synth, uint8_t *out_buf, size_t num_samples)
{
    if (synth == NULL || out_buf == NULL || num_samples == 0U) {
        return;
    }

    uint32_t target_inc = atomic_load_explicit(&synth->target_phase_inc, memory_order_relaxed);
    bool muted = atomic_load_explicit(&synth->muted, memory_order_relaxed);
    uint16_t target_gain = muted ? 0U : atomic_load_explicit(&synth->target_gain_q8, memory_order_relaxed);
    int wave = atomic_load_explicit(&synth->waveform, memory_order_relaxed);
    if (wave < 0 || wave >= (int)THEREMIN_WAVE_COUNT) {
        wave = (int)THEREMIN_WAVE_SINE;
    }

    const int8_t *lut = s_luts[wave];
    uint32_t phase = synth->phase_acc;
    uint32_t cur_inc = synth->current_phase_inc;
    uint16_t cur_gain = synth->current_gain_q8;

    for (size_t i = 0; i < num_samples; i++) {
        /* Suavizado de incremento de fase para evitar saltos bruscos (glissando continuo) */
        int32_t diff = (int32_t)(target_inc - cur_inc);
        if (diff > 128 || diff < -128) {
            cur_inc += (uint32_t)(diff / 128);
        } else {
            cur_inc = target_inc;
        }

        /* Rampa de ganancia muestra a muestra (~5.8 ms de 0 a 100% @ 44.1 kHz) para evitar clics */
        if (cur_gain < target_gain) {
            cur_gain++;
        } else if (cur_gain > target_gain) {
            cur_gain--;
        }

        /* Interpolación lineal sobre la LUT de 256 muestras */
        uint8_t idx = (uint8_t)(phase >> 24);
        uint8_t next_idx = (uint8_t)(idx + 1U);
        int32_t frac = (int32_t)((phase >> 16) & 0xFFU);

        int32_t s0 = lut[idx];
        int32_t s1 = lut[next_idx];
        int32_t interp = s0 + (((s1 - s0) * frac) >> 8);
        int32_t scaled = 128 + ((interp * (int32_t)cur_gain) >> 8);

        if (scaled < 0) {
            scaled = 0;
        } else if (scaled > 255) {
            scaled = 255;
        }

        out_buf[i] = (uint8_t)scaled;
        phase += cur_inc;
    }

    synth->phase_acc = phase;
    synth->current_phase_inc = cur_inc;
    synth->current_gain_q8 = cur_gain;
}
