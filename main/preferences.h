#pragma once

#include "esp_err.h"

enum {
    MIN_BRIGHTNESS = 20,
    DEFAULT_BRIGHTNESS = 100,
    DEFAULT_VOLUME = 45,
};

typedef struct {
    unsigned brightness;
    unsigned volume;
} preferences_t;

esp_err_t preferences_load(preferences_t *values);
esp_err_t preferences_save(const preferences_t *values);

