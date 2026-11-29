#pragma once

#include "board.h"

enum {
    UI_INSET = 6,
    UI_HEADER_HEIGHT = 38,
    UI_FOOTER_HEIGHT = 10,
    UI_WORK_WIDTH = BOARD_WIDTH - 2 * UI_INSET,
    UI_WORK_HEIGHT = BOARD_HEIGHT - UI_HEADER_HEIGHT - UI_FOOTER_HEIGHT,
    UI_ACTION_HEIGHT = 48,
    UI_CONTROL_GAP = 6,
    UI_SCROLL_GUTTER = 6,
};

void ui_vertical_scroll(lv_obj_t *container);
void ui_gesture_bar(lv_obj_t *screen);
lv_obj_t *ui_page_body(lv_obj_t *screen);
lv_obj_t *ui_page_chrome(lv_obj_t *screen, const char *title, const lv_font_t *title_font,
    lv_event_cb_t back_cb, void *context, const char *status);
