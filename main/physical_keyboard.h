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

#ifdef SZPI_LOCAL_FC
enum {
    PAD_JUMP = 1U << 0, PAD_FIRE = 1U << 1, PAD_SELECT = 1U << 2, PAD_START = 1U << 3,
    PAD_UP = 1U << 4, PAD_DOWN = 1U << 5, PAD_LEFT = 1U << 6, PAD_RIGHT = 1U << 7,
};
uint8_t physical_keyboard_pad_state(void);
#endif
