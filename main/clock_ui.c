#include "clock_ui.h"

#include <string.h>

#include "network_time.h"
#include "ui_layout.h"
#include "wifi_manager.h"

LV_FONT_DECLARE(wifi_name_font);

static struct {
    lv_obj_t *sources[2], *status, *sync;
    lv_timer_t *timer;
} view;

static lv_obj_t *header_clock;
static struct {
    lv_obj_t *digits, *seconds, *date;
    lv_timer_t *timer;
    char hours_minutes[6];
} clock_page;

static void redraw_clock(lv_timer_t *timer)
{
    lv_obj_t *label = timer->user_data;
    char text[6];
    network_time_format(text, sizeof(text));
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

void clock_ui_mount(void)
{
    enum { CLOCK_PADDING_Y = 2 };
    const lv_font_t *font = &lv_font_montserrat_14;
    lv_obj_t *label = lv_label_create(lv_layer_top());
    header_clock = label;
    lv_obj_set_size(label, UI_CLOCK_WIDTH, LV_SIZE_CONTENT);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, ui_header_top(font->line_height + 2 * CLOCK_PADDING_Y));
    lv_obj_clear_flag(label, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xf0f6ff), 0);
    lv_obj_set_style_pad_ver(label, CLOCK_PADDING_Y, 0);
    lv_obj_set_style_radius(label, 5, 0);
    lv_obj_set_style_bg_color(label, lv_color_hex(0x0d1b2a), 0);
    lv_obj_set_style_bg_opa(label, LV_OPA_80, 0);
    lv_label_set_text(label, "--:--");
    lv_timer_t *timer = lv_timer_create(redraw_clock, 500, label);
    if (timer) redraw_clock(timer);
}

void clock_ui_show_header(bool visible)
{
    if (visible) lv_obj_clear_flag(header_clock, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(header_clock, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *caption(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, &wifi_name_font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *key(lv_obj_t *parent, int x, int y, int w, int h, lv_event_cb_t callback, intptr_t data)
{
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, w, h);
    lv_obj_set_style_radius(button, 9, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x263b53), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17695c), LV_STATE_CHECKED);
    lv_obj_set_style_opa(button, LV_OPA_60, LV_STATE_DISABLED);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, (void *)data);
    return button;
}

static void draw_clock_digits(lv_event_t *event)
{
    // Top, upper-right, lower-right, bottom, lower-left, upper-left, middle.
    static const lv_area_t segments[] = {
        {8, 0, 43, 7}, {44, 8, 51, 43}, {44, 49, 51, 84}, {8, 85, 43, 92},
        {0, 49, 7, 84}, {0, 8, 7, 43}, {8, 43, 43, 50},
    };
    static const uint8_t masks[] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
    static const int positions[] = {0, 59, 138, 197};
    static const unsigned offsets[] = {0, 1, 3, 4};
    lv_area_t origin;
    lv_obj_get_coords(lv_event_get_target(event), &origin);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = lv_color_hex(0xe9fff9);
    fill.radius = 3;
    for (unsigned digit = 0; digit < 4; ++digit) {
        const char c = clock_page.hours_minutes[offsets[digit]];
        const uint8_t mask = c >= '0' && c <= '9' ? masks[c - '0'] : 0x40;
        for (unsigned i = 0; i < sizeof(segments) / sizeof(segments[0]); ++i) {
            if (!(mask & (1U << i))) continue;
            lv_area_t area = segments[i];
            lv_area_move(&area, origin.x1 + positions[digit], origin.y1);
            lv_draw_rect(ctx, &fill, &area);
        }
    }
    fill.bg_color = lv_color_hex(0x80d9c8);
    fill.radius = LV_RADIUS_CIRCLE;
    lv_area_t dot = {120, 29, 128, 37};
    lv_area_move(&dot, origin.x1, origin.y1);
    lv_draw_rect(ctx, &fill, &dot);
    lv_area_move(&dot, 0, 27);
    lv_draw_rect(ctx, &fill, &dot);
}

static void set_caption(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

static void refresh_full_clock(lv_timer_t *timer)
{
    (void)timer;
    static const char *const weekdays[] = {"星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"};
    struct tm local;
    char digits[6] = "--:--", seconds[3] = "--", date[64] = "等待网络对时";
    if (network_time_local(&local)) {
        strftime(digits, sizeof(digits), "%H:%M", &local);
        strftime(seconds, sizeof(seconds), "%S", &local);
        lv_snprintf(date, sizeof(date), "%04d 年 %02d 月 %02d 日   %s", local.tm_year + 1900,
            local.tm_mon + 1, local.tm_mday, weekdays[local.tm_wday]);
    }
    if (strcmp(clock_page.hours_minutes, digits)) {
        memcpy(clock_page.hours_minutes, digits, sizeof(digits));
        lv_obj_invalidate(clock_page.digits);
    }
    set_caption(clock_page.seconds, seconds);
    set_caption(clock_page.date, date);
}

static void close_full_clock(lv_event_t *event)
{
    (void)event;
    if (clock_page.timer) lv_timer_del(clock_page.timer);
    clock_page.timer = NULL;
}

void clock_ui_open(lv_obj_t *screen)
{
    enum { DIGITS_Y = 44, DIGITS_HEIGHT = 93 };
    lv_obj_t *body = lv_obj_create(screen);
    lv_obj_remove_style_all(body);
    lv_obj_clear_flag(body, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(body, BOARD_WIDTH, BOARD_HEIGHT);
    lv_obj_set_style_bg_color(body, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(body, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(body, close_full_clock, LV_EVENT_DELETE, NULL);

    clock_page.digits = lv_obj_create(body);
    lv_obj_remove_style_all(clock_page.digits);
    lv_obj_clear_flag(clock_page.digits, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(clock_page.digits, 12, DIGITS_Y);
    lv_obj_set_size(clock_page.digits, 249, DIGITS_HEIGHT);
    lv_obj_add_event_cb(clock_page.digits, draw_clock_digits, LV_EVENT_DRAW_MAIN, NULL);

    clock_page.seconds = caption(body, "--", 0x80d9c8);
    lv_obj_set_style_text_font(clock_page.seconds, &lv_font_montserrat_32, 0);
    lv_obj_set_width(clock_page.seconds, 46);
    lv_obj_set_style_text_align(clock_page.seconds, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(clock_page.seconds, 263, DIGITS_Y + DIGITS_HEIGHT - lv_font_montserrat_32.line_height);

    clock_page.date = caption(body, "", 0xb4c8d7);
    lv_obj_align(clock_page.date, LV_ALIGN_TOP_MID, 0, DIGITS_Y + DIGITS_HEIGHT + 25);
    ui_gesture_bar(body);
    refresh_full_clock(NULL);
    clock_page.timer = lv_timer_create(refresh_full_clock, 250, NULL);
}

static void choose(lv_event_t *event)
{
    if (!network_time_select((clock_source_t)(intptr_t)lv_event_get_user_data(event))) {
        lv_label_set_text(view.status, "请求失败，请重试");
    }
}

static void sync_now(lv_event_t *event)
{
    (void)event;
    if (!network_time_sync()) lv_label_set_text(view.status, "请求失败，请重试");
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    static const char *const messages[] = {
        "等待 Wi-Fi 连接", "正在对时", "已对时", "正在重试时间服务器", "对时设置失败",
    };
    const clock_source_t primary = network_time_source();
    for (unsigned i = 0; i < 2; ++i) {
        if (i == primary) lv_obj_add_state(view.sources[i], LV_STATE_CHECKED);
        else lv_obj_clear_state(view.sources[i], LV_STATE_CHECKED);
    }
    const clock_status_t state = network_time_status();
    if (strcmp(lv_label_get_text(view.status), messages[state])) lv_label_set_text(view.status, messages[state]);
    if (wifi_is_connected() && state != CLOCK_SYNCING) lv_obj_clear_state(view.sync, LV_STATE_DISABLED);
    else lv_obj_add_state(view.sync, LV_STATE_DISABLED);
}

static void close_page(lv_event_t *event)
{
    (void)event;
    if (view.timer) lv_timer_del(view.timer);
    view.timer = NULL;
}

void clock_ui_settings(lv_obj_t *screen)
{
    static const char *const names[] = {"阿里云", "腾讯云"};
    lv_obj_t *body = ui_page_body(screen);
    lv_obj_add_event_cb(body, close_page, LV_EVENT_DELETE, NULL);
    lv_obj_set_pos(caption(body, "首选服务器", 0xf0f6ff), 3, 8);

    enum { SOURCE_WIDTH = (UI_WORK_WIDTH - UI_CONTROL_GAP) / 2 };
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_t *source = key(body, (int)i * (SOURCE_WIDTH + UI_CONTROL_GAP), 37, SOURCE_WIDTH, 55, choose, i);
        view.sources[i] = source;
        lv_obj_align(caption(source, names[i], 0xf0f6ff), LV_ALIGN_TOP_MID, 0, 4);
        lv_obj_align(caption(source, network_time_server(i), 0xaec4d9), LV_ALIGN_BOTTOM_MID, 0, -4);
    }
    view.status = caption(body, "", 0xaec4d9);
    lv_obj_align(view.status, LV_ALIGN_TOP_MID, 0, 110);
    view.sync = key(body, 0, 144, UI_WORK_WIDTH, 43, sync_now, 0);
    lv_obj_set_style_bg_color(view.sync, lv_color_hex(0x17695c), 0);
    lv_obj_center(caption(view.sync, "立即对时", 0xf0f6ff));
    refresh(NULL);
    view.timer = lv_timer_create(refresh, 300, NULL);
}
