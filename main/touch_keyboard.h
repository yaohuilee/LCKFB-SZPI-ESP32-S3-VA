#pragma once
#include "lvgl.h"
#include "physical_keyboard.h"

typedef const char *(*touch_keyboard_submit_t)(const char *text, void *context);

typedef struct {
    const char *title;
    const char *hint;
    const lv_font_t *title_font;
    const lv_font_t *message_font;
    unsigned max_length;
    bool password;
    touch_keyboard_submit_t submit;
    void *context;
} touch_keyboard_config_t;

// Returns an overlay owned by parent. A non-NULL submit result is shown as an error.
lv_obj_t *touch_keyboard_open(lv_obj_t *parent, const touch_keyboard_config_t *config);


bool touch_keyboard_feed(const physical_key_t *key);
