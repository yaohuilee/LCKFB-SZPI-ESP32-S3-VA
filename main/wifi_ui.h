#pragma once
#include "lvgl.h"
#include "physical_keyboard.h"

void wifi_ui_open(lv_obj_t *screen);


bool wifi_ui_has_modal(void);
bool wifi_ui_handle_key(const physical_key_t *key);
