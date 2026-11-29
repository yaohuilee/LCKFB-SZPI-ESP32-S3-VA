#pragma once

#include <stddef.h>
#include <stdint.h>

enum {
    VOICEPRINT_RATE = 24000,
    VOICEPRINT_BLOCK = VOICEPRINT_RATE / 50,
    VOICEPRINT_BLOCKS = 180,
    VOICEPRINT_FRAMES = 32,
    VOICEPRINT_COEFFS = 12,
    VOICEPRINT_SAMPLES = 3,
};

typedef struct {
    int8_t frames[VOICEPRINT_FRAMES][VOICEPRINT_COEFFS];
} voiceprint_feature_t;

typedef enum {
    VOICEPRINT_FEATURE_OK, VOICEPRINT_TOO_QUIET, VOICEPRINT_TOO_LOUD,
} voiceprint_quality_t;

float voiceprint_block_level(const int16_t *pcm);
voiceprint_quality_t voiceprint_extract(const int16_t *pcm, float noise, voiceprint_feature_t *feature,
    unsigned *speech_ms, float *peak);
float voiceprint_distance(const voiceprint_feature_t *a, const voiceprint_feature_t *b);

enum { VOICEPRINT_ENROLL_LIMIT = 13, VOICEPRINT_MATCH_LIMIT = 12 };
