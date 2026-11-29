#pragma once

#include "lvgl.h"
#include "preferences.h"

void system_status_ui_open(lv_obj_t *screen, const preferences_t *preferences, lv_event_cb_t back);
