#pragma once

#include "lvgl.h"

void timer_ui_open(lv_obj_t *screen, lv_event_cb_t back, void (*alert)(bool enabled));
