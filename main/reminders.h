#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "reminder_schedule.h"

void reminders_init(unsigned (*read_volume)(void));
const reminder_t *reminders_get(unsigned slot);
const char *reminders_phrase(unsigned index);
unsigned reminders_phrase_count(void);
bool reminders_valid_pinyin(const char *text);
bool reminders_clock_ready(void);
bool reminders_available(void);
esp_err_t reminders_save(unsigned slot, const reminder_t *item);
esp_err_t reminders_preview(const reminder_t *item);
const char *reminders_preview_status(void);
void reminders_ui_open(lv_obj_t *screen, lv_event_cb_t back);
