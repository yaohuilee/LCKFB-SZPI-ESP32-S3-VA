#include "ui_layout.h"

LV_FONT_DECLARE(ui_font);
LV_FONT_DECLARE(wifi_name_font);

lv_obj_t *ui_page_body(lv_obj_t *screen)
{
    lv_obj_t *body = lv_obj_create(screen);
    lv_obj_remove_style_all(body);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(body, UI_INSET, UI_HEADER_HEIGHT);
    lv_obj_set_size(body, UI_WORK_WIDTH, UI_WORK_HEIGHT);
    return body;
}

void ui_vertical_scroll(lv_obj_t *container)
{
    lv_obj_add_flag(container, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(container, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(container, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(container, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(container, 1, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(container, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(container, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(container, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(container, lv_color_hex(0x9fb3cc), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(container, LV_OPA_COVER, LV_PART_SCROLLBAR);
}

void ui_gesture_bar(lv_obj_t *screen)
{
    lv_obj_t *handle = lv_obj_create(screen);
    lv_obj_remove_style_all(handle);
    lv_obj_clear_flag(handle, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(handle, 64, 3);
    lv_obj_align(handle, LV_ALIGN_BOTTOM_MID, 0, -3);
    lv_obj_set_style_radius(handle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(handle, lv_color_hex(0xd8e4f4), 0);
    lv_obj_set_style_bg_opa(handle, LV_OPA_COVER, 0);
}

lv_obj_t *ui_page_chrome(lv_obj_t *screen, const char *title, const lv_font_t *title_font,
    lv_event_cb_t back_cb, void *context, const char *status)
{
    enum { TITLE_X = 67, BACK_HEIGHT = 30, STATUS_WIDTH = BOARD_WIDTH - UI_CLOCK_RIGHT - 2 * UI_INSET };
    const lv_font_t *font = title_font ? title_font : &ui_font;
    const lv_coord_t title_y = ui_header_top(font->line_height);
    lv_obj_t *back = lv_btn_create(screen);
    lv_obj_set_pos(back, UI_INSET, ui_header_top(BACK_HEIGHT));
    lv_obj_set_size(back, 56, BACK_HEIGHT);
    lv_obj_set_style_bg_color(back, lv_color_hex(0x263b53), 0);
    lv_obj_set_style_radius(back, 10, 0);
    lv_obj_set_style_shadow_width(back, 0, 0);
    lv_obj_set_style_pad_all(back, 0, 0);
    lv_obj_add_event_cb(back, back_cb, LV_EVENT_CLICKED, context);

    lv_obj_t *caption = lv_label_create(back);
    lv_obj_set_style_text_font(caption, &ui_font, 0);
    lv_obj_set_style_text_color(caption, lv_color_hex(0xf5f8ff), 0);
    lv_label_set_text(caption, "返回");
    lv_obj_center(caption);

    lv_obj_t *heading = lv_label_create(screen);
    lv_obj_set_width(heading, status ? UI_CLOCK_LEFT - TITLE_X - 2 : STATUS_WIDTH);
    if (status) lv_obj_set_pos(heading, TITLE_X, title_y);
    else {
        lv_obj_align(heading, LV_ALIGN_TOP_RIGHT, -UI_INSET, title_y);
        lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_RIGHT, 0);
    }
    lv_obj_set_style_text_font(heading, font, 0);
    lv_obj_set_style_text_color(heading, lv_color_hex(0xf5f8ff), 0);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    lv_label_set_text(heading, title);

    ui_gesture_bar(screen);

    if (!status) return NULL;
    lv_obj_t *right = lv_label_create(screen);
    lv_obj_set_width(right, STATUS_WIDTH);
    lv_obj_align(right, LV_ALIGN_TOP_RIGHT, -UI_INSET, ui_header_top(wifi_name_font.line_height));
    lv_obj_set_style_text_font(right, &wifi_name_font, 0);
    lv_obj_set_style_text_color(right, lv_color_white(), 0);
    lv_obj_set_style_text_align(right, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_bg_opa(right, LV_OPA_TRANSP, 0);
    lv_label_set_long_mode(right, LV_LABEL_LONG_DOT);
    lv_label_set_text(right, status);
    return right;
}
