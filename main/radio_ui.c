#include "radio_ui.h"

#include <stdint.h>

#include "radio.h"
#include "board.h"
#include "wifi_manager.h"

LV_FONT_DECLARE(ui_font);

enum {
    INSET = 6, GAP = 8, PANEL_WIDTH = BOARD_WIDTH - INSET * 2,
    COLUMNS = 3, PRESETS = COLUMNS * 2,
    DISPLAY_HEIGHT = 67, POWER_WIDTH = 72, DISPLAY_WIDTH = PANEL_WIDTH - POWER_WIDTH - GAP,
    CONTROL_HEIGHT = 42, CONTROL_Y = BOARD_HEIGHT - INSET - CONTROL_HEIGHT,
    PRESET_Y = INSET + DISPLAY_HEIGHT + GAP,
    PRESET_END = CONTROL_Y - GAP,
    DOT_SIZE = 6, DOT_SPACE = DOT_SIZE + GAP,
    VOLUME_STEP = 5,
};

static struct {
    lv_obj_t *station, *status, *power, *level, *presets, *dots;
    lv_obj_t *keys[PRESETS], *numbers[PRESETS], *names[PRESETS];
    lv_timer_t *timer;
    void (*apply_volume)(unsigned);
    unsigned volume, page, pages;
    radio_state_t state;
    bool connected;
    bool drawn;
} view;

static unsigned selected = 1;

static lv_obj_t *surface(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static lv_obj_t *caption(lv_obj_t *parent, const char *value, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, value);
    return label;
}

static lv_obj_t *key(lv_obj_t *parent, int width, int height)
{
    lv_obj_t *obj = lv_btn_create(parent);
    lv_obj_set_size(obj, width, height);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_radius(obj, 8, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(0x426278), 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x213749), 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x126b61), LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x1b8173), LV_STATE_PRESSED);
    return obj;
}

static lv_obj_t *column_key(lv_obj_t *parent, unsigned column, int y, int height)
{
    const int span = PANEL_WIDTH + GAP;
    const int x = span * column / COLUMNS;
    const int right = span * (column + 1) / COLUMNS - GAP;
    lv_obj_t *obj = key(parent, right - x, height);
    lv_obj_set_pos(obj, x, y);
    return obj;
}

static bool playing(radio_state_t state)
{
    return state == RADIO_BUFFERING || state == RADIO_PLAYING;
}

static void update_presets(void)
{
    for (unsigned i = 0; i < PRESETS; ++i) {
        const unsigned station = view.page * PRESETS + i;
        lv_obj_t *obj = view.keys[i];
        if (station >= radio_station_count()) {
            lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_fmt(view.numbers[i], "%02u", station + 1);
        lv_label_set_text(view.names[i], radio_station_key_name(station));
        if (station == selected) lv_obj_add_state(obj, LV_STATE_CHECKED);
        else lv_obj_clear_state(obj, LV_STATE_CHECKED);
    }
    if (view.dots) {
        for (unsigned i = 0; i < view.pages; ++i) {
            lv_obj_set_style_bg_color(lv_obj_get_child(view.dots, i),
                lv_color_hex(i == view.page ? 0x9debe1 : 0x426278), 0);
        }
    }
}

bool radio_ui_hits_presets(const lv_point_t *point)
{
    return view.presets && lv_obj_hit_test(view.presets, point);
}

void radio_ui_flip(int direction)
{
    const int page = (int)view.page + direction;
    if (!view.presets || page < 0 || page >= (int)view.pages) return;
    view.page = (unsigned)page;
    update_presets();
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    const radio_state_t state = radio_state();
    const bool connected = wifi_is_connected();
    if (view.drawn && state == view.state && connected == view.connected) return;
    view.drawn = true;
    view.state = state;
    view.connected = connected;

    const char *message = "待机";
    if (state == RADIO_BUFFERING) message = "正在连接";
    else if (state == RADIO_PLAYING) message = "正在播放";
    else if (!connected) message = "请连接 Wi-Fi";
    else if (state == RADIO_FAILED) message = "播放失败，请重试";
    lv_label_set_text_fmt(view.station, "%02u  %s", selected + 1, radio_station_name(selected));
    lv_label_set_text(view.status, message);
    if (playing(state)) lv_obj_add_state(view.power, LV_STATE_CHECKED);
    else lv_obj_clear_state(view.power, LV_STATE_CHECKED);
}

static void select_station(lv_event_t *event)
{
    const unsigned station = view.page * PRESETS + (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (station >= radio_station_count()) return;
    selected = station;
    radio_start(selected, view.volume);
    update_presets();
    view.drawn = false;
    refresh(NULL);
}

static void toggle_power(lv_event_t *event)
{
    (void)event;
    if (playing(radio_state())) radio_stop();
    else radio_start(selected, view.volume);
    refresh(NULL);
}

static void update_volume(void)
{
    if (view.volume) lv_label_set_text_fmt(view.level, "%u%%", view.volume);
    else lv_label_set_text(view.level, "静音");
}

static void change_volume(lv_event_t *event)
{
    const int step = (int)(intptr_t)lv_event_get_user_data(event);
    const unsigned volume = (unsigned)LV_CLAMP(0, (int)view.volume + step, 100);
    if (volume == view.volume) return;
    view.volume = volume;
    view.apply_volume(volume);
    radio_set_volume(volume);
    update_volume();
}

static void close_view(lv_event_t *event)
{
    (void)event;
    radio_stop();
    if (view.timer) lv_timer_del(view.timer);
    view.timer = NULL;
    view.presets = NULL;
    view.dots = NULL;
}

void radio_ui_open(lv_obj_t *screen, unsigned volume, void (*apply_volume)(unsigned), lv_event_cb_t go_home)
{
    if (selected >= radio_station_count()) selected = 0;
    view.volume = volume;
    view.apply_volume = apply_volume;
    view.pages = (radio_station_count() + PRESETS - 1) / PRESETS;
    view.page = selected / PRESETS;
    view.drawn = false;
    lv_obj_t *body = surface(screen);
    lv_obj_set_size(body, BOARD_WIDTH, BOARD_HEIGHT);
    lv_obj_add_event_cb(body, close_view, LV_EVENT_DELETE, NULL);

    lv_obj_t *display = surface(body);
    lv_obj_set_pos(display, INSET, INSET);
    lv_obj_set_size(display, DISPLAY_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_style_radius(display, 9, 0);
    lv_obj_set_style_bg_color(display, lv_color_hex(0x102c31), 0);
    lv_obj_set_style_bg_opa(display, LV_OPA_COVER, 0);
    view.station = caption(display, "", &ui_font, 0xc9fae4);
    lv_obj_set_pos(view.station, 12, 20);
    lv_obj_set_width(view.station, DISPLAY_WIDTH - 24);
    lv_label_set_long_mode(view.station, LV_LABEL_LONG_DOT);
    view.status = caption(display, "", &ui_font, 0x9bc4ba);
    lv_obj_set_pos(view.status, 12, 43);
    view.level = caption(display, "", &ui_font, 0xc9fae4);
    lv_obj_align(view.level, LV_ALIGN_BOTTOM_RIGHT, -10, -8);
    update_volume();

    view.power = key(body, POWER_WIDTH, DISPLAY_HEIGHT);
    lv_obj_set_pos(view.power, BOARD_WIDTH - INSET - POWER_WIDTH, INSET);
    lv_obj_align(caption(view.power, LV_SYMBOL_POWER, &lv_font_montserrat_32, 0xdff7ee),
        LV_ALIGN_TOP_MID, 0, 1);
    lv_obj_align(caption(view.power, "电源", &ui_font, 0xf5f8ff), LV_ALIGN_BOTTOM_MID, 0, -3);
    lv_obj_add_event_cb(view.power, toggle_power, LV_EVENT_CLICKED, NULL);

    view.presets = surface(body);
    lv_obj_add_flag(view.presets, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(view.presets, INSET, PRESET_Y);
    const int preset_height = PRESET_END - PRESET_Y - (view.pages > 1 ? DOT_SPACE : 0);
    const int key_height = (preset_height - GAP) / 2;
    lv_obj_set_size(view.presets, PANEL_WIDTH, preset_height);
    for (unsigned i = 0; i < PRESETS; ++i) {
        lv_obj_t *obj = column_key(view.presets, i % COLUMNS, (int)(i / COLUMNS) * (key_height + GAP), key_height);
        view.keys[i] = obj;
        view.numbers[i] = caption(obj, "", &lv_font_montserrat_14, 0xa5c5cf);
        lv_obj_set_pos(view.numbers[i], 8, 4);
        view.names[i] = caption(obj, "", &ui_font, 0xf5f8ff);
        lv_obj_set_width(view.names[i], LV_PCT(90));
        lv_obj_set_style_text_align(view.names[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(view.names[i], LV_LABEL_LONG_DOT);
        lv_obj_align(view.names[i], LV_ALIGN_BOTTOM_MID, 0, -4);
        lv_obj_add_event_cb(obj, select_station, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
    }

    if (view.pages > 1) {
        view.dots = surface(body);
        lv_obj_set_size(view.dots, LV_SIZE_CONTENT, DOT_SIZE);
        lv_obj_align(view.dots, LV_ALIGN_TOP_MID, 0, PRESET_END - DOT_SIZE);
        lv_obj_set_flex_flow(view.dots, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(view.dots, 6, 0);
        for (unsigned i = 0; i < view.pages; ++i) {
            lv_obj_t *dot = surface(view.dots);
            lv_obj_set_size(dot, DOT_SIZE, DOT_SIZE);
            lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        }
    }
    update_presets();

    lv_obj_t *controls = surface(body);
    lv_obj_set_pos(controls, INSET, CONTROL_Y);
    lv_obj_set_size(controls, PANEL_WIDTH, CONTROL_HEIGHT);
    lv_obj_t *home = column_key(controls, 1, 0, CONTROL_HEIGHT);
    lv_obj_set_style_bg_color(home, lv_color_hex(0x2d4d62), 0);
    lv_obj_center(caption(home, "主页", &ui_font, 0xf5f8ff));
    lv_obj_add_event_cb(home, go_home, LV_EVENT_CLICKED, NULL);

    for (unsigned side = 0; side < 2; ++side) {
        lv_obj_t *obj = column_key(controls, side * 2, 0, CONTROL_HEIGHT);
        lv_obj_center(caption(obj, side ? "音量 +" : "音量 -", &ui_font, 0xf5f8ff));
        void *step = (void *)(intptr_t)(side ? VOLUME_STEP : -VOLUME_STEP);
        lv_obj_add_event_cb(obj, change_volume, LV_EVENT_SHORT_CLICKED, step);
        lv_obj_add_event_cb(obj, change_volume, LV_EVENT_LONG_PRESSED, step);
        lv_obj_add_event_cb(obj, change_volume, LV_EVENT_LONG_PRESSED_REPEAT, step);
    }

    refresh(NULL);
    view.timer = lv_timer_create(refresh, 180, NULL);
}
