#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { REMINDER_LIMIT = 4, REMINDER_TEXT_BYTES = 100, DAY_MINUTES = 1440 };
typedef enum { REMINDER_ONCE, REMINDER_DAILY, REMINDER_INTERVAL, REMINDER_MODE_COUNT } reminder_mode_t;

typedef struct {
    uint8_t enabled, mode, phrase;
    uint16_t start, end, step;
    int64_t once_minute;
    char pinyin[REMINDER_TEXT_BYTES];
} reminder_t;

int64_t reminder_next_once(int64_t now, unsigned local_minute, unsigned start);
bool reminder_is_due(const reminder_t *item, int64_t now, unsigned local_minute);
