#pragma once

#include "lvgl.h"
#include "preferences.h"

void voice_ui_open(lv_obj_t *screen, const preferences_t *preferences,
    void (*apply_preferences)(unsigned brightness, unsigned volume), lv_event_cb_t go_home);
