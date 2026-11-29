#include "voiceprint_features.h"

#include <math.h>
#include <stdlib.h>

enum { FFT_SIZE = 512, MEL_BANDS = 26, MIN_SPEECH_BLOCKS = 22, WARP_BAND = 6 };

static const float pi = 3.14159265358979323846f;

float voiceprint_block_level(const int16_t *pcm)
{
    double energy = 0;
    int sum = 0;
    for (size_t i = 0; i < VOICEPRINT_BLOCK; ++i) {
        const int sample = pcm[i];
        energy += sample * sample;
        sum += sample;
    }
    const float mean = (float)sum / VOICEPRINT_BLOCK;
    return sqrtf(fmaxf(0, (float)(energy / VOICEPRINT_BLOCK) - mean * mean));
}

static void fft(float *real, float *imag)
{
    for (unsigned i = 1, j = 0; i < FFT_SIZE; ++i) {
        unsigned bit = FFT_SIZE / 2;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            const float sample = real[i];
            real[i] = real[j];
            real[j] = sample;
        }
    }
    for (unsigned width = 2; width <= FFT_SIZE; width *= 2) {
        const float step_r = cosf(-2 * pi / width);
        const float step_i = sinf(-2 * pi / width);
        const unsigned half = width / 2;
        for (unsigned start = 0; start < FFT_SIZE; start += width) {
            float wr = 1, wi = 0;
            for (unsigned j = start; j < start + half; ++j) {
                const unsigned k = j + half;
                const float r = wr * real[k] - wi * imag[k];
                const float im = wr * imag[k] + wi * real[k];
                real[k] = real[j] - r;
                imag[k] = imag[j] - im;
                real[j] += r;
                imag[j] += im;
                const float next = wr * step_r - wi * step_i;
                wi = wr * step_i + wi * step_r;
                wr = next;
            }
        }
    }
}

static void mel_bins(unsigned *bins)
{
    const float start = log1pf(100.0f / 700);
    const float end = log1pf(7800.0f / 700);
    for (unsigned i = 0; i < MEL_BANDS + 2; ++i) {
        const float hz = 700 * expm1f(start + (end - start) * i / (MEL_BANDS + 1));
        unsigned bin = (unsigned)lroundf(hz * FFT_SIZE / VOICEPRINT_RATE);
        if (i && bin <= bins[i - 1]) bin = bins[i - 1] + 1;
        bins[i] = bin;
    }
}

static void frame_feature(const int16_t *pcm, const unsigned *bins,
    const float *window, int8_t *feature)
{
    float real[FFT_SIZE], imag[FFT_SIZE] = {0};
    for (unsigned i = 0; i < FFT_SIZE; ++i) {
        const float previous = i ? pcm[i - 1] : pcm[0];
        real[i] = (pcm[i] - 0.94f * previous) * window[i] / 32768;
    }
    fft(real, imag);
    for (unsigned i = bins[0]; i <= bins[MEL_BANDS + 1]; ++i) {
        real[i] = real[i] * real[i] + imag[i] * imag[i];
    }
    float bands[MEL_BANDS], max_band = 0;
    for (unsigned i = 0; i < MEL_BANDS; ++i) {
        float energy = 0;
        const unsigned left = bins[i], center = bins[i + 1], right = bins[i + 2];
        for (unsigned j = left + 1; j < center; ++j) energy += real[j] * (j - left) / (center - left);
        for (unsigned j = center; j < right; ++j) energy += real[j] * (right - j) / (right - center);
        bands[i] = energy;
        max_band = fmaxf(max_band, energy);
    }
    const float floor = fmaxf(max_band * 0.0001f, 1e-9f);
    for (unsigned i = 0; i < MEL_BANDS; ++i) bands[i] = logf(fmaxf(bands[i], floor));
    // Omit C0 so the cepstrum is largely independent of microphone level.
    for (unsigned j = 0; j < VOICEPRINT_COEFFS; ++j) {
        float sum = 0;
        for (unsigned i = 0; i < MEL_BANDS; ++i) {
            sum += bands[i] * cosf(pi * (j + 1) * (i + 0.5f) / MEL_BANDS);
        }
        const float value = sum * (32.0f / MEL_BANDS);
        feature[j] = (int8_t)lroundf(fmaxf(-127, fminf(value, 127)));
    }
}

voiceprint_quality_t voiceprint_extract(const int16_t *pcm, float noise, voiceprint_feature_t *feature,
    unsigned *speech_ms, float *peak)
{
    float levels[VOICEPRINT_BLOCKS];
    *peak = 0;
    for (unsigned i = 0; i < VOICEPRINT_BLOCKS; ++i) {
        levels[i] = voiceprint_block_level(pcm + i * VOICEPRINT_BLOCK);
        *peak = fmaxf(*peak, levels[i]);
    }
    unsigned voiced = 0, first = VOICEPRINT_BLOCKS, last = 0;
    const float gate = fmaxf(70, fmaxf(noise * 2.2f, *peak * 0.055f));
    unsigned clipped = 0;
    for (unsigned i = 0; i < VOICEPRINT_BLOCKS; ++i) {
        if (levels[i] < gate) continue;
        if (first == VOICEPRINT_BLOCKS) first = i;
        last = i;
        ++voiced;
        for (unsigned j = 0; j < VOICEPRINT_BLOCK; ++j) {
            if (abs(pcm[i * VOICEPRINT_BLOCK + j]) >= 32750) ++clipped;
        }
    }
    *speech_ms = voiced * 20;
    if (voiced < MIN_SPEECH_BLOCKS) return VOICEPRINT_TOO_QUIET;
    if (clipped > voiced * VOICEPRINT_BLOCK / 25) return VOICEPRINT_TOO_LOUD;

    // Retain internal pauses while removing quiet lead-in and tail.
    unsigned bins[MEL_BANDS + 2];
    float window[FFT_SIZE];
    mel_bins(bins);
    for (unsigned i = 0; i < FFT_SIZE; ++i) window[i] = 0.5f - 0.5f * cosf(2 * pi * i / (FFT_SIZE - 1));
    const unsigned start = first * VOICEPRINT_BLOCK;
    const unsigned end = (last + 1) * VOICEPRINT_BLOCK - FFT_SIZE;
    for (unsigned i = 0; i < VOICEPRINT_FRAMES; ++i) {
        const unsigned offset = start + (end - start) * i / (VOICEPRINT_FRAMES - 1);
        frame_feature(pcm + offset, bins, window, feature->frames[i]);
    }
    return VOICEPRINT_FEATURE_OK;
}

static float frame_distance(const int8_t *a, const int8_t *b)
{
    unsigned sum = 0;
    for (unsigned i = 0; i < VOICEPRINT_COEFFS; ++i) sum += abs(a[i] - b[i]);
    return (float)sum / VOICEPRINT_COEFFS;
}

float voiceprint_distance(const voiceprint_feature_t *a, const voiceprint_feature_t *b)
{
    // Fixed-endpoint DTW with a narrow band and a penalty for non-diagonal steps.
    float rows[2][VOICEPRINT_FRAMES + 1];
    float *previous = rows[0], *current = rows[1];
    previous[0] = 0;
    for (unsigned j = 1; j <= VOICEPRINT_FRAMES; ++j) previous[j] = INFINITY;
    for (int i = 1; i <= VOICEPRINT_FRAMES; ++i) {
        for (unsigned j = 0; j <= VOICEPRINT_FRAMES; ++j) current[j] = INFINITY;
        for (int j = 1; j <= VOICEPRINT_FRAMES; ++j) {
            if (abs(i - j) > WARP_BAND) continue;
            const float cost = frame_distance(a->frames[i - 1], b->frames[j - 1]);
            current[j] = fminf(previous[j - 1] + 2 * cost,
                fminf(previous[j], current[j - 1]) + cost + 1);
        }
        float *swap = previous;
        previous = current;
        current = swap;
    }
    return previous[VOICEPRINT_FRAMES] / (2 * VOICEPRINT_FRAMES);
}
