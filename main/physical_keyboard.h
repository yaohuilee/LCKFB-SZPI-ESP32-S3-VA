#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    KEY_CHAR, KEY_ENTER, KEY_ESCAPE, KEY_BACKSPACE, KEY_DELETE,
    KEY_TAB, KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END,
} physical_key_kind_t;

typedef struct {
    physical_key_kind_t kind;
    char character;
    bool shift;
} physical_key_t;

bool physical_keyboard_init(void);
void physical_keyboard_reset(void);
void physical_keyboard_report(const uint8_t *report, size_t length);
bool physical_keyboard_read(physical_key_t *key);
