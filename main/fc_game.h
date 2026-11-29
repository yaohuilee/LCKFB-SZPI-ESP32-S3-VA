#pragma once

#include "lvgl.h"

typedef enum { FC_GAME_CONTRA, FC_GAME_MARIO } fc_game_t;

void fc_game_open(lv_obj_t *screen, fc_game_t cartridge, lv_event_cb_t back, unsigned volume);
