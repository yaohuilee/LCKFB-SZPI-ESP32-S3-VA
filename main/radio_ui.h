#pragma once

#include "lvgl.h"

void radio_ui_open(lv_obj_t *screen, unsigned volume, void (*apply_volume)(unsigned), lv_event_cb_t go_home);
bool radio_ui_hits_presets(const lv_point_t *point);
void radio_ui_flip(int direction);
