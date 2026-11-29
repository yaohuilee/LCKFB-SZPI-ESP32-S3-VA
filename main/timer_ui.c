#include "timer_ui.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "timer_clock.h"
#include "ui_layout.h"

LV_FONT_DECLARE(wifi_name_font);

enum {
    STOPWATCH, COUNTDOWN, MODE_COUNT,
    INSET = 8, GAP = 6, TOP_Y = 7, TAB_HEIGHT = 36,
    BODY_WIDTH = BOARD_WIDTH - 2 * INSET,
    BACK_WIDTH = 62,
    TAB_WIDTH = (BODY_WIDTH - BACK_WIDTH - 2 * GAP) / 2,
    ACTION_HEIGHT = 36, ACTION_Y = BOARD_HEIGHT - INSET - ACTION_HEIGHT,
    KEY_WIDTH = (BODY_WIDTH - 2 * GAP) / 3,
    MAX_LAPS = 32, MAX_COUNTDOWN_SECONDS = 99 * 60 + 59,
    US_PER_SECOND = 1000000,
};

static const int64_t stopwatch_limit_us = 100 * 60 * 60 * 1000000LL - 10000;
static unsigned countdown_seconds = 5 * 60;

static struct {
    timer_clock_t clocks[MODE_COUNT];
    unsigned mode, lap_count;
    int64_t last_lap_us;
    lv_timer_t *ticker;
    lv_obj_t *tabs[MODE_COUNT], *time, *status;
    lv_obj_t *settings, *adjust[4], *laps, *lap_rows, *empty_laps;
    lv_obj_t *toggle, *toggle_caption, *lap, *reset;
    void (*alert)(bool enabled);
} view;

static lv_obj_t *surface(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static lv_obj_t *caption(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *key(lv_obj_t *parent, int x, int y, int w, int h, const char *text,
    uint32_t color, lv_event_cb_t callback, intptr_t data)
{
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, w, h);
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17695c), LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x223245), LV_STATE_DISABLED);
    lv_obj_set_style_opa(button, LV_OPA_60, LV_STATE_DISABLED);
    lv_obj_center(caption(button, text, &wifi_name_font, 0xf2f9ff));
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, (void *)data);
    return button;
}

static void set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

static void set_enabled(lv_obj_t *button, bool enabled)
{
    if (enabled) lv_obj_clear_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void format_time(char text[16], uint64_t us, bool fractional)
{
    if (!fractional) us += US_PER_SECOND - 1;
    const unsigned seconds = (unsigned)(us / US_PER_SECOND);
    if (fractional) {
        snprintf(text, 16, "%02u:%02u:%02u.%02u", seconds / 3600 % 100, seconds / 60 % 60, seconds % 60,
            (unsigned)(us / 10000 % 100));
    } else {
        snprintf(text, 16, "%02u:%02u", seconds / 60 % 100, seconds % 60);
    }
}

static void refresh_time(int64_t now)
{
    const bool countdown = view.mode == COUNTDOWN;
    const int64_t elapsed = timer_clock_elapsed(&view.clocks[view.mode], now);
    const int64_t time = countdown ? countdown_seconds * (int64_t)US_PER_SECOND - elapsed : elapsed;
    char text[16];
    format_time(text, time, !countdown);
    set_text(view.time, text);
}

static void refresh_controls(void)
{
    static const char *const status[] = {"待命", "计时中", "已暂停", "已结束"};
    static const char *const actions[] = {"开始", "暂停", "继续", "重新开始"};
    const bool countdown = view.mode == COUNTDOWN;
    const timer_phase_t phase = view.clocks[view.mode].phase;
    set_text(view.status, countdown && phase == TIMER_FINISHED ? "时间到" : status[phase]);
    set_text(view.toggle_caption, actions[phase]);
    set_enabled(view.lap, phase == TIMER_RUNNING);
    const bool adjustable = countdown && (phase == TIMER_READY || phase == TIMER_FINISHED);
    set_enabled(view.adjust[0], adjustable && countdown_seconds > 1);
    set_enabled(view.adjust[1], adjustable && countdown_seconds < MAX_COUNTDOWN_SECONDS);
    set_enabled(view.adjust[2], adjustable && countdown_seconds > 1);
    set_enabled(view.adjust[3], adjustable && countdown_seconds < MAX_COUNTDOWN_SECONDS);
}

static bool finish_if_due(int64_t now)
{
    const bool countdown = view.mode == COUNTDOWN;
    const int64_t limit = countdown ? countdown_seconds * (int64_t)US_PER_SECOND : stopwatch_limit_us;
    if (!timer_clock_finish_at(&view.clocks[view.mode], now, limit)) return false;
    ESP_LOGI("TIMER", "elapsed mode=%s limit_ms=%lld", countdown ? "countdown" : "stopwatch",
        (long long)(limit / 1000));
    if (countdown) view.alert(true);
    refresh_controls();
    return true;
}

static void tick(lv_timer_t *timer)
{
    (void)timer;
    const int64_t now = esp_timer_get_time();
    finish_if_due(now);
    refresh_time(now);
}

static void clear_laps(void)
{
    view.lap_count = 0;
    view.last_lap_us = 0;
    lv_obj_clean(view.lap_rows);
    lv_obj_scroll_to_y(view.lap_rows, 0, LV_ANIM_OFF);
    lv_obj_clear_flag(view.empty_laps, LV_OBJ_FLAG_HIDDEN);
}

static void toggle_clicked(lv_event_t *event)
{
    (void)event;
    const int64_t now = esp_timer_get_time();
    if (!finish_if_due(now)) {
        timer_clock_t *clock = &view.clocks[view.mode];
        const bool running = clock->phase == TIMER_RUNNING;
        if (running) {
            timer_clock_pause(clock, now);
        } else {
            if (clock->phase == TIMER_FINISHED && view.mode == STOPWATCH) clear_laps();
            view.alert(false);
            timer_clock_start(clock, now);
        }
        ESP_LOGI("TIMER", "%s mode=%s elapsed_ms=%lld", running ? "pause" : "start",
            view.mode == COUNTDOWN ? "countdown" : "stopwatch", (long long)(clock->accumulated_us / 1000));
        refresh_controls();
    }
    refresh_time(now);
}

static void reset_clicked(lv_event_t *event)
{
    (void)event;
    view.clocks[view.mode] = (timer_clock_t){0};
    view.alert(false);
    if (view.mode == STOPWATCH) clear_laps();
    ESP_LOGI("TIMER", "reset mode=%s", view.mode == COUNTDOWN ? "countdown" : "stopwatch");
    refresh_controls();
    refresh_time(esp_timer_get_time());
}

static void adjust_clicked(lv_event_t *event)
{
    const timer_phase_t phase = view.clocks[COUNTDOWN].phase;
    if (view.mode != COUNTDOWN || (phase != TIMER_READY && phase != TIMER_FINISHED)) return;
    const int delta = (int)(intptr_t)lv_event_get_user_data(event);
    countdown_seconds = LV_CLAMP(1, (int)countdown_seconds + delta, MAX_COUNTDOWN_SECONDS);
    reset_clicked(NULL);
    ESP_LOGI("TIMER", "set duration_s=%u", countdown_seconds);
}

static void lap_clicked(lv_event_t *event)
{
    (void)event;
    if (view.mode != STOPWATCH) return;
    const int64_t now = esp_timer_get_time();
    if (finish_if_due(now) || view.clocks[STOPWATCH].phase != TIMER_RUNNING) return;
    const int64_t total = timer_clock_elapsed(&view.clocks[STOPWATCH], now);
    const int64_t split = total - view.last_lap_us;
    if (split == 0) return;
    view.last_lap_us = total;
    ++view.lap_count;

    if (lv_obj_get_child_cnt(view.lap_rows) >= MAX_LAPS) lv_obj_del(lv_obj_get_child(view.lap_rows, 0));
    lv_obj_add_flag(view.empty_laps, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *row = surface(view.lap_rows, 0, 0, BODY_WIDTH - UI_SCROLL_GUTTER, 22, 0x172c40);
    char index[12], split_text[16], total_text[16];
    snprintf(index, sizeof(index), "%02u", view.lap_count);
    format_time(split_text, split, true);
    format_time(total_text, total, true);
    lv_obj_align(caption(row, index, &lv_font_montserrat_14, 0xa6c1d1), LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_align(caption(row, split_text, &lv_font_montserrat_14, 0x9eeade), LV_ALIGN_CENTER, -33, 0);
    lv_obj_align(caption(row, total_text, &lv_font_montserrat_14, 0xf2f9ff), LV_ALIGN_RIGHT_MID, -9, 0);
    lv_obj_scroll_to_view(row, LV_ANIM_OFF);
    ESP_LOGI("TIMER", "lap index=%u split_ms=%lld total_ms=%lld", view.lap_count,
        (long long)(split / 1000), (long long)(total / 1000));
}

static void show_mode(void)
{
    const bool countdown = view.mode == COUNTDOWN;
    if (countdown) {
        lv_obj_add_flag(view.laps, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(view.lap, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(view.settings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(view.toggle, BODY_WIDTH - KEY_WIDTH - GAP);
    } else {
        lv_obj_clear_flag(view.laps, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(view.lap, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(view.settings, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(view.toggle, KEY_WIDTH);
    }
    for (unsigned i = 0; i < MODE_COUNT; ++i) {
        if (i == view.mode) lv_obj_add_state(view.tabs[i], LV_STATE_CHECKED);
        else lv_obj_clear_state(view.tabs[i], LV_STATE_CHECKED);
    }
    set_text(lv_obj_get_child(view.reset, 0), countdown ? "重置" : "清零");
    refresh_controls();
    refresh_time(esp_timer_get_time());
}

static void mode_clicked(lv_event_t *event)
{
    const unsigned mode = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (mode == view.mode) return;
    const int64_t now = esp_timer_get_time();
    finish_if_due(now);
    timer_clock_pause(&view.clocks[view.mode], now);
    view.alert(false);
    view.mode = mode;
    show_mode();
    ESP_LOGI("TIMER", "mode=%s", view.mode == COUNTDOWN ? "countdown" : "stopwatch");
}

static void close_view(lv_event_t *event)
{
    (void)event;
    if (view.ticker) lv_timer_del(view.ticker);
    view.alert(false);
    ESP_LOGI("TIMER", "exit stopped duration_s=%u laps=%u", countdown_seconds, view.lap_count);
    memset(&view, 0, sizeof(view));
}

static void make_lap_panel(lv_obj_t *body)
{
    view.laps = surface(body, INSET, 123, BODY_WIDTH, 68, 0x101d2c);
    lv_obj_set_pos(caption(view.laps, "打点", &wifi_name_font, 0xa6c1d1), 8, 0);
    lv_obj_align(caption(view.laps, "分段", &wifi_name_font, 0xa6c1d1), LV_ALIGN_TOP_MID, -36, 0);
    lv_obj_align(caption(view.laps, "累计", &wifi_name_font, 0xa6c1d1), LV_ALIGN_TOP_RIGHT, -37, 0);
    view.lap_rows = surface(view.laps, 0, 22, BODY_WIDTH, 45, 0x101d2c);
    lv_obj_add_flag(view.lap_rows, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(view.lap_rows, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_flex_flow(view.lap_rows, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(view.lap_rows, 1, 0);
    ui_vertical_scroll(view.lap_rows);
    view.empty_laps = caption(view.laps, "没有打点", &wifi_name_font, 0xa6c1d1);
    lv_obj_align(view.empty_laps, LV_ALIGN_BOTTOM_MID, 0, -14);
}

void timer_ui_open(lv_obj_t *screen, lv_event_cb_t back, void (*alert)(bool enabled))
{
    view.mode = COUNTDOWN;
    view.alert = alert;
    lv_obj_t *body = surface(screen, 0, 0, BOARD_WIDTH, BOARD_HEIGHT, 0x101d2c);
    lv_obj_add_event_cb(body, close_view, LV_EVENT_DELETE, NULL);
    key(body, INSET, TOP_Y, BACK_WIDTH, TAB_HEIGHT, "返回", 0x2b4158, back, 0);
    view.tabs[COUNTDOWN] = key(body, INSET + BACK_WIDTH + GAP, TOP_Y, TAB_WIDTH, TAB_HEIGHT,
        "倒计时", 0x273a50, mode_clicked, COUNTDOWN);
    view.tabs[STOPWATCH] = key(body, BOARD_WIDTH - INSET - TAB_WIDTH, TOP_Y, TAB_WIDTH, TAB_HEIGHT,
        "正计时", 0x273a50, mode_clicked, STOPWATCH);

    view.time = caption(body, "", &lv_font_montserrat_44, 0xe9fff9);
    lv_obj_set_width(view.time, BODY_WIDTH);
    lv_obj_align(view.time, LV_ALIGN_TOP_MID, 0, 47);
    lv_obj_set_style_text_align(view.time, LV_TEXT_ALIGN_CENTER, 0);
    view.status = caption(body, "", &wifi_name_font, 0x9fbad0);
    lv_obj_align(view.status, LV_ALIGN_TOP_MID, 0, 102);

    view.settings = surface(body, INSET, 132, BODY_WIDTH, 55, 0x101d2c);
    static const char *const labels[] = {"-1 分", "+1 分", "-1 秒", "+1 秒"};
    static const int steps[] = {-60, 60, -1, 1};
    const int adjust_width = (BODY_WIDTH - 3 * GAP) / 4;
    for (unsigned i = 0; i < 4; ++i) {
        view.adjust[i] = key(view.settings, (int)i * (adjust_width + GAP), 1, adjust_width, 43,
            labels[i], 0x273a50, adjust_clicked, steps[i]);
        lv_obj_add_event_cb(view.adjust[i], adjust_clicked, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)steps[i]);
    }
    make_lap_panel(body);

    view.toggle = key(body, INSET, ACTION_Y, KEY_WIDTH, ACTION_HEIGHT, "开始", 0x17695c, toggle_clicked, 0);
    view.toggle_caption = lv_obj_get_child(view.toggle, 0);
    view.lap = key(body, INSET + KEY_WIDTH + GAP, ACTION_Y, KEY_WIDTH, ACTION_HEIGHT,
        "打点", 0x2b4158, lap_clicked, 0);
    view.reset = key(body, BOARD_WIDTH - INSET - KEY_WIDTH, ACTION_Y, KEY_WIDTH, ACTION_HEIGHT,
        "重置", 0x2b4158, reset_clicked, 0);
    show_mode();
    view.ticker = lv_timer_create(tick, 40, NULL);
    ESP_LOGI("TIMER", "open mode=countdown duration_s=%u", countdown_seconds);
}
