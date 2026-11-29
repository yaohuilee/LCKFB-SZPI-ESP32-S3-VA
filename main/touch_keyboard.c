#include "touch_keyboard.h"
#include "ui_layout.h"

static const char *symbols[] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", LV_SYMBOL_BACKSPACE, "\n",
    "abc", "!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n",
    "-", "_", "+", "=", "[", "]", "{", "}", "\\", "|", "/", "\n",
    "\x60", "~", "'", "\"", ":", ";", ",", ".", "<", ">", "?", "\n",
    LV_SYMBOL_KEYBOARD, LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, "",
};
static const lv_btnmatrix_ctrl_t symbol_keys[] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2,
    2 | LV_BTNMATRIX_CTRL_NO_REPEAT, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
    2 | LV_BTNMATRIX_CTRL_NO_REPEAT, 2, 6, 2, 2 | LV_BTNMATRIX_CTRL_NO_REPEAT,
};

typedef struct {
    lv_obj_t *overlay, *input, *hint;
    touch_keyboard_submit_t submit;
    void *context;
    bool closing;
} keyboard_t;

static keyboard_t *active_keyboard;

static void cleanup(lv_event_t *event)
{
    keyboard_t *keyboard = lv_event_get_user_data(event);
    if (active_keyboard == keyboard) active_keyboard = NULL;
    lv_mem_free(keyboard);
}

static void keyboard_event(lv_event_t *event)
{
    keyboard_t *keyboard = lv_event_get_user_data(event);
    if (keyboard->closing) return;
    if (lv_event_get_code(event) == LV_EVENT_READY) {
        const char *error = keyboard->submit(lv_textarea_get_text(keyboard->input), keyboard->context);
        if (error) {
            lv_label_set_text(keyboard->hint, error);
            lv_obj_set_style_text_color(keyboard->hint, lv_color_hex(0xffb49c), 0);
            return;
        }
    }
    keyboard->closing = true;
    lv_textarea_set_text(keyboard->input, "");
    lv_obj_del_async(keyboard->overlay);
}

lv_obj_t *touch_keyboard_open(lv_obj_t *parent, const touch_keyboard_config_t *config)
{
    if (!config || !config->submit) return NULL;
    keyboard_t *keyboard = lv_mem_alloc(sizeof(*keyboard));
    if (!keyboard) return NULL;

    *keyboard = (keyboard_t){.submit = config->submit, .context = config->context};
    lv_obj_t *overlay = lv_obj_create(parent);
    keyboard->overlay = overlay;
    lv_obj_remove_style_all(overlay);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_size(overlay, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(overlay, lv_color_hex(0x0d1b2a), 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, 0);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(overlay, cleanup, LV_EVENT_DELETE, keyboard);

    ui_page_chrome(overlay, config->title ? config->title : "", config->title_font,
        keyboard_event, keyboard, NULL);
    enum { KEYS_Y = 54 };
    lv_obj_t *body = ui_page_body(overlay);
    keyboard->input = lv_textarea_create(body);
    lv_obj_set_pos(keyboard->input, 0, 0);
    lv_obj_set_size(keyboard->input, UI_WORK_WIDTH, 30);
    lv_obj_set_style_pad_all(keyboard->input, 5, 0);
    lv_obj_set_style_bg_color(keyboard->input, lv_color_hex(0x20354b), 0);
    lv_obj_set_style_text_color(keyboard->input, lv_color_hex(0xf5f8ff), 0);
    lv_obj_set_style_border_color(keyboard->input, lv_color_hex(0x4b8a91), 0);
    lv_obj_set_style_border_width(keyboard->input, 1, 0);
    lv_textarea_set_one_line(keyboard->input, true);
    lv_textarea_set_password_mode(keyboard->input, config->password);
    lv_textarea_set_password_show_time(keyboard->input, 0);
    lv_textarea_set_max_length(keyboard->input, config->max_length);
    lv_obj_add_event_cb(keyboard->input, keyboard_event, LV_EVENT_READY, keyboard);
    lv_obj_add_event_cb(keyboard->input, keyboard_event, LV_EVENT_CANCEL, keyboard);

    keyboard->hint = lv_label_create(body);
    lv_obj_set_pos(keyboard->hint, 0, 32);
    lv_obj_set_size(keyboard->hint, UI_WORK_WIDTH, 21);
    lv_label_set_long_mode(keyboard->hint, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(keyboard->hint, config->message_font ? config->message_font : LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(keyboard->hint, lv_color_hex(0xaec4d9), 0);
    lv_label_set_text(keyboard->hint, config->hint ? config->hint : "");

    lv_obj_t *keys = lv_keyboard_create(body);
    lv_keyboard_set_map(keys, LV_KEYBOARD_MODE_SPECIAL, symbols, symbol_keys);
    lv_obj_set_size(keys, UI_WORK_WIDTH, UI_WORK_HEIGHT - KEYS_Y);
    lv_obj_align(keys, LV_ALIGN_TOP_LEFT, 0, KEYS_Y);
    lv_obj_set_style_pad_all(keys, 4, 0);
    lv_obj_set_style_pad_row(keys, 3, 0);
    lv_obj_set_style_pad_column(keys, 3, 0);
    lv_obj_set_style_bg_color(keys, lv_color_hex(0x18283b), LV_PART_MAIN);
    lv_obj_set_style_bg_color(keys, lv_color_hex(0x304862), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(keys, lv_color_hex(0x13796f), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_text_color(keys, lv_color_hex(0xf5f8ff), LV_PART_ITEMS);
    lv_keyboard_set_textarea(keys, keyboard->input);
    lv_keyboard_set_popovers(keys, false);
    lv_obj_add_event_cb(keys, keyboard_event, LV_EVENT_READY, keyboard);
    lv_obj_add_event_cb(keys, keyboard_event, LV_EVENT_CANCEL, keyboard);
    active_keyboard = keyboard;
    return overlay;
}


bool touch_keyboard_feed(const physical_key_t *key)
{
    keyboard_t *keyboard = active_keyboard;
    if (!keyboard) return false;
    if (keyboard->closing) return true;

    lv_obj_t *input = keyboard->input;
    switch (key->kind) {
    case KEY_CHAR: lv_textarea_add_char(input, key->character); break;
    case KEY_ENTER: lv_event_send(input, LV_EVENT_READY, NULL); break;
    case KEY_ESCAPE: lv_event_send(input, LV_EVENT_CANCEL, NULL); break;
    case KEY_BACKSPACE: lv_textarea_del_char(input); break;
    case KEY_DELETE: lv_textarea_del_char_forward(input); break;
    case KEY_LEFT: lv_textarea_cursor_left(input); break;
    case KEY_RIGHT: lv_textarea_cursor_right(input); break;
    case KEY_HOME: lv_textarea_set_cursor_pos(input, 0); break;
    case KEY_END: lv_textarea_set_cursor_pos(input, LV_TEXTAREA_CURSOR_LAST); break;
    default: break;
    }
    return true;
}
