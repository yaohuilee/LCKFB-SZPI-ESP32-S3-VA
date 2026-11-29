#include "reminders.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "network_time.h"
#include "touch_keyboard.h"
#include "ui_layout.h"

LV_FONT_DECLARE(wifi_name_font);

typedef enum { FIELD_START, FIELD_END, FIELD_STEP, FIELD_PINYIN } input_field_t;
static const char *const modes[] = {"单次", "每天", "时段循环"};
static struct {
    lv_obj_t *screen, *body, *rows, *status, *clock, *list_text[REMINDER_LIMIT];
    lv_event_cb_t back;
    lv_timer_t *timer;
    reminder_t draft;
    unsigned slot;
    bool editing, tracking_preview;
} view;

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, int width)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_width(obj, width);
    lv_obj_set_style_text_font(obj, &wifi_name_font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(0xf5f8ff), 0);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_DOT);
    lv_label_set_text(obj, text);
    return obj;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, int x, int y, int width, int height,
    uint32_t color, lv_event_cb_t callback, void *context)
{
    lv_obj_t *obj = lv_btn_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, width, height);
    lv_obj_set_style_radius(obj, 8, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, context);
    lv_obj_t *caption = label(obj, text, 8, 0, width - 16);
    lv_obj_align(caption, LV_ALIGN_LEFT_MID, 8, 0);
    return caption;
}

static void set_text(lv_obj_t *obj, const char *text)
{
    if (strcmp(lv_label_get_text(obj), text)) lv_label_set_text(obj, text);
}

static void update_status(lv_timer_t *timer)
{
    (void)timer;
    if (view.editing) {
        if (view.tracking_preview) set_text(view.status, reminders_preview_status());
        return;
    }
    char now[12], top[75];
    network_time_format(now, sizeof(now));
    const char *status = !reminders_available() ? "提醒服务不可用" :
        reminders_clock_ready() ? "离开页面仍会提醒" : "等待网络对时";
    snprintf(top, sizeof(top), "当前 %s   %s", now, status);
    set_text(view.clock, top);
    for (unsigned i = 0; i < REMINDER_LIMIT; ++i) {
        const reminder_t *item = reminders_get(i);
        char text[95];
        struct tm once;
        if (item->enabled && item->mode == REMINDER_ONCE && network_time_local_at(item->once_minute * 60, &once)) {
            snprintf(text, sizeof(text), "%u   %02d/%02d %02u:%02u   %s", i + 1, once.tm_mon + 1, once.tm_mday,
                item->start / 60, item->start % 60, reminders_phrase(item->phrase));
        } else {
            snprintf(text, sizeof(text), "%u   %02u:%02u   %s   %s   %s", i + 1, item->start / 60,
                item->start % 60, modes[item->mode], item->enabled ? "开启" : "关闭", reminders_phrase(item->phrase));
        }
        set_text(view.list_text[i], text);
    }
}

static void show_list(void);
static void make_fields(void);

static void edit_clicked(lv_event_t *event)
{
    view.slot = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    view.draft = *reminders_get(view.slot);
    view.editing = true;
    lv_obj_clean(view.body);
    view.rows = lv_obj_create(view.body);
    lv_obj_remove_style_all(view.rows);
    lv_obj_set_size(view.rows, UI_WORK_WIDTH, UI_WORK_HEIGHT - 60);
    lv_obj_set_style_pad_right(view.rows, UI_SCROLL_GUTTER, 0);
    ui_vertical_scroll(view.rows);
    make_fields();
}

static void toggle_enabled(lv_event_t *event)
{
    (void)event;
    view.draft.enabled = !view.draft.enabled;
    make_fields();
}

static void next_mode(lv_event_t *event)
{
    (void)event;
    view.draft.mode = (view.draft.mode + 1) % REMINDER_MODE_COUNT;
    make_fields();
}

static void next_phrase(lv_event_t *event)
{
    (void)event;
    view.draft.phrase = (view.draft.phrase + 1) % reminders_phrase_count();
    make_fields();
}

static bool parse_digits(const char *text, unsigned *result)
{
    if (!*text || strlen(text) > 4) return false;
    *result = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') return false;
        *result = *result * 10 + (*text - '0');
    }
    return true;
}

static const char *submit_field(const char *text, void *context)
{
    const input_field_t field = (input_field_t)(uintptr_t)context;
    unsigned value;
    if (field == FIELD_PINYIN) {
        if (!reminders_valid_pinyin(text)) return "格式示例 ni3 hao3，音节用空格隔开";
        snprintf(view.draft.pinyin, sizeof(view.draft.pinyin), "%s", text);
    } else if (!parse_digits(text, &value)) {
        return "请输入数字";
    } else if (field == FIELD_STEP) {
        if (!value || value > DAY_MINUTES) return "请输入 1 至 1440 分钟";
        view.draft.step = value;
    } else {
        if (strlen(text) != 4 || value / 100 > 23 || value % 100 > 59) return "请输入四位时间，如 0730";
        if (field == FIELD_START) view.draft.start = value / 100 * 60 + value % 100;
        else view.draft.end = value / 100 * 60 + value % 100;
    }
    make_fields();
    return NULL;
}

static void edit_field(lv_event_t *event)
{
    const input_field_t field = (input_field_t)(uintptr_t)lv_event_get_user_data(event);
    const touch_keyboard_config_t config = {
        .title = field == FIELD_PINYIN ? "输入拼音" : field == FIELD_STEP ? "间隔分钟" : "输入时间",
        .hint = field == FIELD_PINYIN ? "如 ni3 hao3，数字表示声调" :
            field == FIELD_STEP ? "请输入 1 至 1440 分钟" : "24 小时制，如 0730",
        .title_font = &wifi_name_font, .message_font = &wifi_name_font,
        .max_length = field == FIELD_PINYIN ? REMINDER_TEXT_BYTES - 1 : 4,
        .submit = submit_field, .context = (void *)(uintptr_t)field,
    };
    if (!touch_keyboard_open(view.screen, &config)) set_text(view.status, "键盘不可用");
}

static void preview(lv_event_t *event)
{
    (void)event;
    const esp_err_t result = reminders_preview(&view.draft);
    view.tracking_preview = result == ESP_OK;
    set_text(view.status, result == ESP_OK ? reminders_preview_status() : result == ESP_ERR_INVALID_ARG ? "请先输入拼音" :
        result == ESP_ERR_INVALID_STATE ? "语音包不可用" : "扬声器正忙");
}

static void save(lv_event_t *event)
{
    (void)event;
    view.tracking_preview = false;
    if (view.draft.mode == REMINDER_INTERVAL && view.draft.start == view.draft.end) {
        set_text(view.status, "开始和结束时间不能相同");
        return;
    }
    if (view.draft.enabled && view.draft.mode == REMINDER_ONCE && !reminders_clock_ready()) {
        set_text(view.status, "请先完成网络对时");
        return;
    }
    const esp_err_t result = reminders_save(view.slot, &view.draft);
    if (result == ESP_OK) show_list();
    else set_text(view.status, result == ESP_ERR_INVALID_ARG ? "请检查拼音或时间" : "保存失败");
}

static void make_fields(void)
{
    const lv_coord_t scroll = lv_obj_get_scroll_y(view.rows);
    lv_obj_clean(view.rows);
    const int width = UI_WORK_WIDTH - UI_SCROLL_GUTTER;
    enum { STEP = 35, HEIGHT = 31 };
    int y = 0;
    char text[135];
    snprintf(text, sizeof(text), "提醒 %u   %s", view.slot + 1, view.draft.enabled ? "已开启" : "已关闭");
    button(view.rows, text, 0, y, width / 2 - 3, HEIGHT, 0x304862, toggle_enabled, NULL);
    snprintf(text, sizeof(text), "重复   %s", modes[view.draft.mode]);
    button(view.rows, text, width / 2 + 3, y, width / 2 - 3, HEIGHT, 0x304862, next_mode, NULL);
    y += STEP;

    snprintf(text, sizeof(text), "%s   %02u:%02u", view.draft.mode == REMINDER_INTERVAL ? "开始" : "时间",
        view.draft.start / 60, view.draft.start % 60);
    button(view.rows, text, 0, y, view.draft.mode == REMINDER_INTERVAL ? width / 2 - 3 : width,
        HEIGHT, 0x304862, edit_field, (void *)FIELD_START);
    if (view.draft.mode == REMINDER_INTERVAL) {
        snprintf(text, sizeof(text), "结束   %02u:%02u", view.draft.end / 60, view.draft.end % 60);
        button(view.rows, text, width / 2 + 3, y, width / 2 - 3, HEIGHT, 0x304862, edit_field, (void *)FIELD_END);
        y += STEP;
        snprintf(text, sizeof(text), "每 %u 分钟提醒", view.draft.step);
        button(view.rows, text, 0, y, width, HEIGHT, 0x304862, edit_field, (void *)FIELD_STEP);
    }
    y += STEP;
    snprintf(text, sizeof(text), "内容   %s", reminders_phrase(view.draft.phrase));
    button(view.rows, text, 0, y, width, HEIGHT, 0x304862, next_phrase, NULL);
    if (view.draft.phrase + 1U == reminders_phrase_count()) {
        y += STEP;
        button(view.rows, view.draft.pinyin[0] ? view.draft.pinyin : "输入拼音", 0, y, width, HEIGHT,
            0x304862, edit_field, (void *)FIELD_PINYIN);
    }
    lv_obj_update_layout(view.rows);
    lv_obj_scroll_to_y(view.rows, scroll, LV_ANIM_OFF);
    if (!view.status) {
        view.status = label(view.body, "", 2, UI_WORK_HEIGHT - 56, UI_WORK_WIDTH - 4);
        const int half = (UI_WORK_WIDTH - UI_CONTROL_GAP) / 2;
        button(view.body, "试听", 0, UI_WORK_HEIGHT - 33, half, 32, 0x304862, preview, NULL);
        button(view.body, "保存", half + UI_CONTROL_GAP, UI_WORK_HEIGHT - 33, half, 32, 0x17695c, save, NULL);
    }
}

static void show_list(void)
{
    view.editing = false;
    lv_obj_clean(view.body);
    view.rows = view.status = NULL;
    view.tracking_preview = false;
    view.clock = label(view.body, "", 4, 4, UI_WORK_WIDTH - 8);
    for (unsigned i = 0; i < REMINDER_LIMIT; ++i) {
        view.list_text[i] = button(view.body, "", 0, 30 + 39 * i, UI_WORK_WIDTH, 35,
            0x304862, edit_clicked, (void *)(uintptr_t)i);
    }
    update_status(NULL);
}

static void back(lv_event_t *event)
{
    if (view.editing) show_list();
    else view.back(event);
}

static void close_view(lv_event_t *event)
{
    (void)event;
    if (view.timer) lv_timer_del(view.timer);
    memset(&view, 0, sizeof(view));
}

void reminders_ui_open(lv_obj_t *screen, lv_event_cb_t exit)
{
    view.screen = screen;
    view.back = exit;
    ui_page_chrome(screen, "语音提醒", &wifi_name_font, back, NULL, NULL);
    view.body = ui_page_body(screen);
    lv_obj_add_event_cb(view.body, close_view, LV_EVENT_DELETE, NULL);
    show_list();
    view.timer = lv_timer_create(update_status, 250, NULL);
}
