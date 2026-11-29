#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

void voiceprint_ui_open(lv_obj_t *screen, bool enroll, lv_event_cb_t back);
