#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "board.h"
#include "bt_manager.h"
#include "bt_mouse.h"
#include "bt_ui.h"
#include "clock_ui.h"
#include "face_tool.h"
#include "level_ui.h"
#include "timer_ui.h"
#include "voiceprint.h"
#include "voice_ui.h"
#include "touch_keyboard.h"
#include "preferences.h"
#include "radio.h"
#include "radio_ui.h"
#include "reminders.h"
#include "system_status_ui.h"
#ifdef SZPI_LOCAL_FC
#include "fc_game.h"
#include "freertos/idf_additions.h"
#endif
#include "wifi_manager.h"
#include "wifi_ui.h"
#include "ui_layout.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"

LV_FONT_DECLARE(ui_font);
LV_FONT_DECLARE(wifi_name_font);

typedef enum {
    HOME, TIMER, CAMERA, SETTINGS, BRIGHTNESS, SOUND, NETWORK, BLUETOOTH, RADIO, LEVEL, VOICE,
    FACE_MENU, FACE_CAPTURE_PAGE, FACE_RECOGNITION_PAGE, NETWORK_TIME, CLOCK_PAGE,
    VOICEPRINT_MENU, VOICEPRINT_ENROLL_PAGE, VOICEPRINT_RECOGNIZE_PAGE, REMINDERS, SYSTEM_STATUS,
#ifdef SZPI_LOCAL_FC
    CONTRA, MARIO,
#endif
} page_t;
typedef enum { EDGE_LEFT, EDGE_RIGHT, EDGE_BOTTOM, EDGE_NONE } edge_t;
typedef enum { OPEN_TOOL, BUTTON_BACK, EDGE_BACK, EDGE_HOME } route_t;

enum {
    EDGE_BAND = 18,
    SWIPE_MIN = 24,
    FRAME_BYTES = BOARD_WIDTH * BOARD_HEIGHT * sizeof(uint16_t),
    FPS_WINDOW_US = 1000000,
    FPS_HISTORY = 64,
};

static const char *const page_names[] = {
    "HOME", "TIMER", "CAMERA", "SETTINGS", "BRIGHTNESS", "SOUND", "NETWORK", "BLUETOOTH", "RADIO", "LEVEL",
    "VOICE", "FACE_MENU", "FACE_CAPTURE", "FACE_RECOGNITION", "NETWORK_TIME", "CLOCK",
    "VOICEPRINT_MENU", "VOICEPRINT_ENROLL", "VOICEPRINT_RECOGNIZE", "REMINDERS", "SYSTEM_STATUS",
#ifdef SZPI_LOCAL_FC
    "CONTRA", "MARIO",
#endif
};
static const char *const edge_names[] = {"LEFT", "RIGHT", "BOTTOM"};
static const char *const route_names[] = {"OPEN_TOOL", "BUTTON_BACK", "EDGE_BACK", "EDGE_HOME"};

static page_t current_page = HOME;
static preferences_t preferences;
static atomic_uint playback_volume;
static TaskHandle_t audio_task;
static atomic_uint audio_request;
static unsigned audio_generation;
static lv_timer_t *work_ui_timer;
static lv_timer_t *menu_status_timer;
static lv_obj_t *menu_wifi_icon;
static int menu_signal_level = -1;
static lv_timer_t *settings_save_timer;
static lv_obj_t *level_control;
static lv_obj_t *level_value;
static lv_obj_t *root;
static lv_group_t *key_focus;
static lv_obj_t *camera_view;
static lv_obj_t *camera_status;
typedef struct {
    int64_t timestamps[FPS_HISTORY];
    int64_t next_log;
    unsigned next, count;
    unsigned submitted, presented;
    unsigned width, height;
    bool ready;
} camera_timing_t;
static camera_timing_t camera_timing;
static uint8_t *camera_pixels;
static lv_img_dsc_t camera_image = {
    .header = {.cf = LV_IMG_CF_TRUE_COLOR, .w = BOARD_WIDTH, .h = BOARD_HEIGHT},
    .data_size = FRAME_BYTES,
};
static TaskHandle_t camera_task;
static atomic_uint camera_request;
static atomic_uint camera_mode;
static atomic_uint valid_camera_frames, submitted_camera_frames, presented_camera_frames, ui_ticks;
static unsigned camera_generation;

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    lv_obj_set_pos(obj, x, y);
    return obj;
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color,
    lv_event_cb_t callback, void *data)
{
    lv_obj_t *obj = lv_btn_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_radius(obj, 10, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, data);
    return obj;
}

static void show_page(page_t page, route_t route);

static void route_home(void *arg)
{
    const route_t route = (route_t)(intptr_t)arg;
    if (current_page == NETWORK && route != EDGE_HOME && wifi_ui_has_modal()) {
        const physical_key_t escape = {.kind = KEY_ESCAPE};
        if (!touch_keyboard_feed(&escape)) wifi_ui_handle_key(&escape);
        return;
    }
    const bool settings_child = current_page == BRIGHTNESS || current_page == SOUND ||
        current_page == NETWORK || current_page == BLUETOOTH || current_page == NETWORK_TIME ||
        current_page == SYSTEM_STATUS;
    page_t destination = HOME;
    if (route != EDGE_HOME) {
        if (settings_child) destination = SETTINGS;
        if (current_page == FACE_CAPTURE_PAGE || current_page == FACE_RECOGNITION_PAGE) destination = FACE_MENU;
        if (current_page == VOICEPRINT_ENROLL_PAGE || current_page == VOICEPRINT_RECOGNIZE_PAGE)
            destination = VOICEPRINT_MENU;
    }
    show_page(destination, route);
}

static void back_clicked(lv_event_t *event)
{
    (void)event;
    lv_async_call(route_home, (void *)(intptr_t)BUTTON_BACK);
}

static void open_tool(lv_event_t *event)
{
    show_page((page_t)(intptr_t)lv_event_get_user_data(event), OPEN_TOOL);
}

static lv_indev_t *touch_input;
static void (*read_touch)(lv_indev_drv_t *, lv_indev_data_t *);

static edge_t start_edge(lv_point_t point)
{
    if (point.y >= BOARD_HEIGHT - EDGE_BAND) return EDGE_BOTTOM;
    if (point.x < EDGE_BAND) return EDGE_LEFT;
    if (point.x >= BOARD_WIDTH - EDGE_BAND) return EDGE_RIGHT;
    return EDGE_NONE;
}

static void read_touch_with_navigation(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    static struct {
        bool pressed, claimed, radio_presets;
        edge_t edge;
        page_t page;
        lv_point_t start, last;
    } touch;

    read_touch(driver, data);
    if (data->state == LV_INDEV_STATE_PRESSED) {
        const bool drag_guard = current_page == RADIO || current_page == LEVEL;
        const bool full_panel = drag_guard || current_page == VOICE || current_page == TIMER ||
            current_page == FACE_CAPTURE_PAGE || current_page == FACE_RECOGNITION_PAGE;
        lv_point_t point = {
            .x = LV_CLAMP(0, data->point.x, BOARD_WIDTH - 1),
            .y = LV_CLAMP(0, data->point.y, BOARD_HEIGHT - 1),
        };
        if (!touch.pressed) {
            touch.pressed = true;
            touch.claimed = false;
            touch.start = point;
            touch.page = current_page;
            touch.edge = current_page == HOME || full_panel ? EDGE_NONE : start_edge(point);
            if (touch.edge != EDGE_BOTTOM && (current_page == CLOCK_PAGE ||
                    (level_control && lv_obj_hit_test(level_control, &point)))) {
                touch.edge = EDGE_NONE;
            }
            touch.radio_presets = current_page == RADIO && radio_ui_hits_presets(&point);
        }
        touch.last = point;
        if ((touch.edge == EDGE_NONE && !drag_guard) || touch.claimed || touch.page != current_page) return;

        const int dx = point.x - touch.start.x;
        const int dy = point.y - touch.start.y;
        const int inward = touch.edge == EDGE_LEFT ? dx : touch.edge == EDGE_RIGHT ? -dx : -dy;
        const int across = LV_ABS(touch.edge == EDGE_BOTTOM ? dx : dy);
        const bool moved = drag_guard ? LV_MAX(LV_ABS(dx), LV_ABS(dy)) >= SWIPE_MIN :
            inward >= SWIPE_MIN && inward > across;
        if (moved) {
            // Cancel the widget's pending click only after movement claims the gesture.
            touch.claimed = true;
            lv_indev_wait_release(touch_input);
        }
        return;
    }
    if (!touch.pressed) return;
    touch.pressed = false;
    if (touch.page != current_page) return;

    const int dx = touch.last.x - touch.start.x;
    if (touch.radio_presets && touch.claimed) {
        const int dy = touch.last.y - touch.start.y;
        if (LV_ABS(dx) >= SWIPE_MIN && LV_ABS(dx) > LV_ABS(dy)) radio_ui_flip(dx < 0 ? 1 : -1);
        return;
    }
    if (touch.edge == EDGE_NONE) return;
    const int dy = touch.last.y - touch.start.y;
    const int inward = touch.edge == EDGE_LEFT ? dx : touch.edge == EDGE_RIGHT ? -dx : -dy;
    if (touch.claimed || LV_ABS(dx) >= SWIPE_MIN || LV_ABS(dy) >= SWIPE_MIN) {
        ESP_LOGI("GESTURE", "page=%s edge=%s result=%s start=(%d,%d) end=(%d,%d) dx=%+d dy=%+d inward=%d",
            page_names[current_page], edge_names[touch.edge], touch.claimed ? "PASS" : "REJECT",
            touch.start.x, touch.start.y, touch.last.x, touch.last.y, dx, dy, inward);
    }
    if (touch.claimed) {
        const route_t route = touch.edge == EDGE_BOTTOM ? EDGE_HOME : EDGE_BACK;
        lv_async_call(route_home, (void *)(intptr_t)route);
    }
}

static void header(const char *title)
{
    ui_page_chrome(root, title, &ui_font, back_clicked, NULL, NULL);
}

static void request_tone(bool preview)
{
    if (++audio_generation > UINT32_MAX / 2) audio_generation = 1;
    const unsigned request = (audio_generation << 1) | preview;
    atomic_store(&audio_request, request);
    xTaskNotify(audio_task, request, eSetValueWithOverwrite);
}

static bool tone_requested(void *context)
{
    return atomic_load(&audio_request) == *(const uint32_t *)context;
}

static void timer_alert(bool enabled)
{
    if (enabled) request_tone(false);
    else atomic_store(&audio_request, 0);
}

static void prune_camera_fps(int64_t now)
{
    while (camera_timing.count) {
        const unsigned oldest = (camera_timing.next + FPS_HISTORY - camera_timing.count) % FPS_HISTORY;
        if (now - camera_timing.timestamps[oldest] < FPS_WINDOW_US) break;
        --camera_timing.count;
    }
}

static void update_camera_hud(void)
{
    if (current_page != CAMERA || !camera_timing.ready || !camera_timing.presented) return;

    const int64_t now = esp_timer_get_time();
    prune_camera_fps(now);
    char text[32];
    snprintf(text, sizeof(text), "%u×%u  %u FPS", camera_timing.width, camera_timing.height, camera_timing.count);
    if (strcmp(lv_label_get_text(camera_status), text) != 0) lv_label_set_text(camera_status, text);

    if (now >= camera_timing.next_log) {
        ESP_LOGI("CAMERA", "displayed fps=%u window_ms=1000 resolution=%ux%u",
            camera_timing.count, camera_timing.width, camera_timing.height);
        camera_timing.next_log = now + FPS_WINDOW_US;
    }
}

static void work_ui_tick(lv_timer_t *timer)
{
    (void)timer;
    if (current_page == CAMERA) update_camera_hud();
}

static lv_obj_t *launcher_shape(lv_obj_t *parent, int x, int y, int w, int h, int radius)
{
    lv_obj_t *shape = lv_obj_create(parent);
    lv_obj_remove_style_all(shape);
    lv_obj_clear_flag(shape, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(shape, x, y);
    lv_obj_set_size(shape, w, h);
    lv_obj_set_style_radius(shape, radius, 0);
    return shape;
}

static void launcher_fill(lv_obj_t *shape, uint32_t color)
{
    lv_obj_set_style_bg_color(shape, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(shape, LV_OPA_COVER, 0);
}

static void draw_menu_signal(lv_event_t *event)
{
    lv_draw_ctx_t *draw = lv_event_get_draw_ctx(event);
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    const lv_point_t center = {.x = bounds.x1 + 10, .y = bounds.y1 + 13};
    const lv_color_t on = lv_color_hex(0xd8e4f4);
    const lv_color_t off = lv_color_hex(0x46586d);

    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.width = 2;
    arc.rounded = 1;
    for (int i = 0; i < 3; ++i) {
        arc.color = menu_signal_level >= i + 2 ? on : off;
        lv_draw_arc(draw, &arc, &center, 4 + 4 * i, 225, 315);
    }

    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.bg_color = menu_signal_level > 0 ? on : off;
    dot.radius = LV_RADIUS_CIRCLE;
    const lv_area_t point = {center.x - 1, center.y - 1, center.x + 1, center.y + 1};
    lv_draw_rect(draw, &dot, &point);
}

static unsigned sound_icon_waves(void)
{
    return (preferences.volume + 24) / 25;
}

static void draw_sound_tile(lv_event_t *event)
{
    lv_draw_ctx_t *draw = lv_event_get_draw_ctx(event);
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    const int x = bounds.x1, y = bounds.y1;
    const unsigned waves = sound_icon_waves();
    const lv_color_t white = lv_color_hex(0xf8fbff);

    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = white;
    const lv_area_t speaker = {x + 11, y + 23, x + 16, y + 32};
    lv_draw_rect(draw, &fill, &speaker);
    const lv_point_t cone[] = {{x + 16, y + 23}, {x + 24, y + 18}, {x + 24, y + 37}, {x + 16, y + 32}};
    lv_draw_polygon(draw, &fill, cone, 4);

    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.color = white;
    arc.width = 2;
    arc.rounded = 1;
    const lv_point_t center = {x + 25, y + 28};
    for (unsigned i = 0; i < 4; ++i) {
        arc.opa = i < waves ? LV_OPA_COVER : LV_OPA_40;
        lv_draw_arc(draw, &arc, &center, 5 + 4 * i, 318, 42);
    }

    if (waves == 0) {
        const lv_color_t red = lv_color_hex(0xff646d);
        lv_draw_rect_dsc_t ring;
        lv_draw_rect_dsc_init(&ring);
        ring.radius = LV_RADIUS_CIRCLE;
        ring.bg_opa = LV_OPA_TRANSP;
        ring.border_color = red;
        ring.border_opa = LV_OPA_60;
        ring.border_width = 4;
        const lv_area_t circle = {x + 10, y + 10, x + 45, y + 45};
        lv_draw_rect(draw, &ring, &circle);

        lv_draw_line_dsc_t slash;
        lv_draw_line_dsc_init(&slash);
        slash.color = red;
        slash.opa = ring.border_opa;
        slash.width = ring.border_width;
        slash.round_start = slash.round_end = 1;
        const lv_point_t from = {x + 17, y + 17}, to = {x + 38, y + 38};
        lv_draw_line(draw, &slash, &from, &to);
    }
}

static void refresh_menu_status(lv_timer_t *timer)
{
    (void)timer;
    int rssi = 0;
    int level = 0;
    if (wifi_signal_dbm(&rssi)) level = 1 + (rssi >= -75) + (rssi >= -67) + (rssi >= -55);
    if (level != menu_signal_level) {
        menu_signal_level = level;
        lv_obj_invalidate(menu_wifi_icon);
        if (level) ESP_LOGI("WIFI_UI", "menu signal bars=%d rssi=%d dBm", level, rssi);
        else ESP_LOGI("WIFI_UI", "menu signal disconnected");
    }
}

static void menu_heading(const char *title, const lv_font_t *font)
{
    enum {
        TITLE_X = 14, ICON_H = 16, WIFI_W = 21, STATUS_GAP = 7,
        WIFI_X = BOARD_WIDTH - UI_INSET - 4 - WIFI_W,
    };
    lv_obj_t *heading = label(root, title, TITLE_X, ui_header_top(font->line_height), font, 0xf5f8ff);
    lv_obj_set_width(heading, UI_CLOCK_LEFT - STATUS_GAP - TITLE_X);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    menu_wifi_icon = launcher_shape(root, WIFI_X, ui_header_top(ICON_H), WIFI_W, ICON_H, 0);
    lv_obj_add_event_cb(menu_wifi_icon, draw_menu_signal, LV_EVENT_DRAW_MAIN, NULL);
    refresh_menu_status(NULL);
    lv_timer_reset(menu_status_timer);
    lv_timer_resume(menu_status_timer);
}

static void launcher_camera_icon(lv_obj_t *tile)
{
    const lv_color_t white = lv_color_hex(0xf8fbff);
    lv_obj_t *body = launcher_shape(tile, 12, 19, 32, 22, 6);
    lv_obj_set_style_border_color(body, white, 0);
    lv_obj_set_style_border_width(body, 3, 0);
    launcher_fill(launcher_shape(tile, 19, 15, 10, 5, 2), 0xf8fbff);
    lv_obj_t *lens = launcher_shape(tile, 22, 24, 12, 12, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(lens, white, 0);
    lv_obj_set_style_border_width(lens, 2, 0);
}

static void launcher_level_icon(lv_obj_t *tile)
{
    lv_obj_t *ring = launcher_shape(tile, 12, 12, 32, 32, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(ring, lv_color_hex(0xf8fbff), 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    launcher_fill(launcher_shape(tile, 23, 23, 10, 10, LV_RADIUS_CIRCLE), 0xf8fbff);
}

static void launcher_clock_icon(lv_obj_t *tile)
{
    lv_obj_t *ring = launcher_shape(tile, 12, 12, 32, 32, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_color(ring, lv_color_hex(0xf8fbff), 0);
    lv_obj_set_style_border_width(ring, 3, 0);
    launcher_fill(launcher_shape(tile, 26, 18, 3, 12, 1), 0xf8fbff);
    launcher_fill(launcher_shape(tile, 27, 27, 10, 3, 1), 0xf8fbff);
}

typedef struct {
    page_t page;
    const char *name, *symbol;
    uint32_t color;
} grid_entry_t;

static void make_menu_grid(const grid_entry_t *entries, size_t count)
{
    enum {
        COLUMNS = 3, GAP = 5, CELL_H = 88, ROW_STEP = 95, TOP = UI_HEADER_HEIGHT + 4,
        TILE = 56, TILE_TOP = 1, TITLE_GAP = 9,
    };
    const int grid_width = BOARD_WIDTH - 2 * UI_INSET;
    const int width = (grid_width - (COLUMNS - 1) * GAP) / COLUMNS;

    lv_obj_t *grid = launcher_shape(root, UI_INSET, TOP, grid_width + UI_SCROLL_GUTTER,
        BOARD_HEIGHT - TOP - UI_FOOTER_HEIGHT, 0);
    lv_obj_add_flag(grid, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(grid, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    ui_vertical_scroll(grid);

    for (size_t i = 0; i < count; ++i) {
        const grid_entry_t *entry = &entries[i];
        const int x = (int)(i % COLUMNS) * (width + GAP);
        const int y = (int)(i / COLUMNS) * ROW_STEP;
        lv_obj_t *cell = button(grid, x, y, width, CELL_H, 0x304866,
            entry->page == HOME ? back_clicked : open_tool, (void *)(intptr_t)entry->page);
        lv_obj_set_style_bg_opa(cell, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(cell, LV_OPA_50, LV_STATE_PRESSED);
        lv_obj_set_style_radius(cell, 14, 0);

        lv_obj_t *tile = launcher_shape(cell, (width - TILE) / 2, TILE_TOP, TILE, TILE, 17);
        launcher_fill(tile, entry->color);
        lv_obj_set_style_border_width(tile, 1, 0);
        lv_obj_set_style_border_color(tile, lv_color_hex(0xffffff), 0);
        lv_obj_set_style_border_opa(tile, LV_OPA_30, 0);

        if (entry->page == SOUND) {
            lv_obj_add_event_cb(tile, draw_sound_tile, LV_EVENT_DRAW_MAIN, NULL);
        } else if (entry->page == LEVEL) {
            launcher_level_icon(tile);
        } else if (entry->page == CLOCK_PAGE) {
            launcher_clock_icon(tile);
        } else if (entry->symbol) {
            lv_obj_t *icon = label(tile, entry->symbol, 0, 0, &lv_font_montserrat_32, 0xf8fbff);
            lv_obj_center(icon);
        } else {
            launcher_camera_icon(tile);
        }

        const lv_font_t *font = entry->page >= FACE_MENU ? &wifi_name_font : &ui_font;
        lv_obj_t *name = label(cell, entry->name, 0, 0, font, 0xf5f8ff);
#ifdef SZPI_LOCAL_FC
        if (entry->page == MARIO) lv_obj_set_style_text_letter_space(name, -2, 0);
#endif
        lv_obj_set_width(name, width);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(name, LV_ALIGN_TOP_MID, 0, TILE_TOP + TILE + TITLE_GAP);
    }
}

static void make_home(void)
{
    static const grid_entry_t apps[] = {
        {TIMER, "计时器", LV_SYMBOL_BELL, 0x117d70},
        {CAMERA, "相机预览", NULL, 0x3469bd},
        {SETTINGS, "系统设置", LV_SYMBOL_SETTINGS, 0x70559c},
        {RADIO, "收音机", LV_SYMBOL_AUDIO, 0x237780},
        {LEVEL, "水平仪", NULL, 0x3b775a},
        {VOICE, "小智 AI", LV_SYMBOL_CALL, 0x8b5177},
        {FACE_MENU, "人脸识别", LV_SYMBOL_EYE_OPEN, 0x915f42},
        {CLOCK_PAGE, "时钟", NULL, 0x425e9c},
        {VOICEPRINT_MENU, "声纹识别", LV_SYMBOL_VOLUME_MAX, 0x674b88},
        {REMINDERS, "语音提醒", LV_SYMBOL_BELL, 0x765221},
#ifdef SZPI_LOCAL_FC
        {CONTRA, "魂斗罗", LV_SYMBOL_PLAY, 0x915044},
        {MARIO, "超级马力欧兄弟", LV_SYMBOL_PLAY, 0x2d7850},
#endif
    };
    menu_heading("掌上工具", &ui_font);
    make_menu_grid(apps, sizeof(apps) / sizeof(apps[0]));
}

static void make_face_menu(void)
{
    static const grid_entry_t actions[] = {
        {HOME, "返回", LV_SYMBOL_LEFT, 0x3b506d},
        {FACE_CAPTURE_PAGE, "采集人脸", NULL, 0x17695c},
        {FACE_RECOGNITION_PAGE, "人脸识别", LV_SYMBOL_EYE_OPEN, 0x915f42},
    };
    menu_heading("人脸识别", &wifi_name_font);
    make_menu_grid(actions, sizeof(actions) / sizeof(actions[0]));
    ui_gesture_bar(root);
}

static void make_voiceprint_menu(void)
{
    static const grid_entry_t actions[] = {
        {HOME, "返回", LV_SYMBOL_LEFT, 0x3b506d},
        {VOICEPRINT_ENROLL_PAGE, "声纹录入", LV_SYMBOL_EDIT, 0x17695c},
        {VOICEPRINT_RECOGNIZE_PAGE, "声纹识别", LV_SYMBOL_VOLUME_MAX, 0x674b88},
    };
    menu_heading("声纹识别", &wifi_name_font);
    make_menu_grid(actions, sizeof(actions) / sizeof(actions[0]));
    ui_gesture_bar(root);
}

static void save_preferences(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    const esp_err_t err = preferences_save(&preferences);
    if (err == ESP_OK) {
        ESP_LOGI("SETTINGS", "saved brightness=%u volume=%u", preferences.brightness, preferences.volume);
    } else {
        ESP_LOGW("SETTINGS", "save failed: %s", esp_err_to_name(err));
    }
}

static void update_level(void)
{
    if (!level_control || !level_value) return;
    if (current_page == BRIGHTNESS) {
        lv_slider_set_value(level_control, (int)preferences.brightness, LV_ANIM_OFF);
        lv_label_set_text_fmt(level_value, "%u%%", preferences.brightness);
    } else {
        lv_slider_set_value(level_control, (int)preferences.volume, LV_ANIM_OFF);
        if (preferences.volume) lv_label_set_text_fmt(level_value, "%u%%", preferences.volume);
        else lv_label_set_text(level_value, "0%");
    }
}

static void change_preferences(unsigned brightness, unsigned volume)
{
    if (brightness != preferences.brightness) {
        const esp_err_t err = board_set_brightness(brightness);
        if (err == ESP_OK) {
            preferences.brightness = brightness;
        } else {
            ESP_LOGE("SETTINGS", "brightness failed: %s", esp_err_to_name(err));
        }
    }
    preferences.volume = volume;
    atomic_store(&playback_volume, volume);
    update_level();
    lv_timer_reset(settings_save_timer);
    lv_timer_resume(settings_save_timer);
}

static void radio_apply_volume(unsigned volume)
{
    change_preferences(preferences.brightness, volume);
}

static void settings_changed(lv_event_t *event)
{
    const unsigned value = (unsigned)lv_slider_get_value(lv_event_get_target(event));
    if (current_page == BRIGHTNESS) change_preferences(value, preferences.volume);
    else change_preferences(preferences.brightness, value);
}

static void settings_reset(lv_event_t *event)
{
    (void)event;
    if (current_page == BRIGHTNESS) change_preferences(DEFAULT_BRIGHTNESS, preferences.volume);
    else change_preferences(preferences.brightness, DEFAULT_VOLUME);
}

static void settings_preview(lv_event_t *event)
{
    (void)event;
    request_tone(true);
}

static lv_obj_t *settings_slider(lv_obj_t *body, int minimum)
{
    enum { KNOB_CLEARANCE = 13 };
    lv_obj_t *slider = lv_slider_create(body);
    lv_obj_set_pos(slider, KNOB_CLEARANCE, 94);
    lv_obj_set_size(slider, UI_WORK_WIDTH - 2 * KNOB_CLEARANCE, 12);
    lv_obj_set_ext_click_area(slider, 12);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x29405a), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x159f90), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0xb9f7ee), LV_PART_KNOB);
    lv_slider_set_range(slider, minimum, 100);
    lv_obj_add_event_cb(slider, settings_changed, LV_EVENT_VALUE_CHANGED, NULL);
    return slider;
}

static void make_level_page(void)
{
    const bool brightness = current_page == BRIGHTNESS;
    header(brightness ? "屏幕亮度" : "声音");
    lv_obj_t *body = ui_page_body(root);
    enum { ACTION_Y = UI_WORK_HEIGHT - UI_ACTION_HEIGHT, HALF = (UI_WORK_WIDTH - UI_CONTROL_GAP) / 2 };
    level_value = label(body, "", 0, 0, &lv_font_montserrat_44, 0xb9f7ee);
    lv_obj_align(level_value, LV_ALIGN_TOP_MID, 0, 19);
    level_control = settings_slider(body, brightness ? MIN_BRIGHTNESS : 0);
    update_level();

    if (!brightness) {
        lv_obj_t *preview = button(body, 0, ACTION_Y, HALF, UI_ACTION_HEIGHT, 0x13796f, settings_preview, NULL);
        lv_obj_center(label(preview, "试听", 0, 0, &ui_font, 0xffffff));
    }
    lv_obj_t *reset = button(body, brightness ? 0 : HALF + UI_CONTROL_GAP, ACTION_Y,
        brightness ? UI_WORK_WIDTH : HALF, UI_ACTION_HEIGHT, 0x263b53, settings_reset, NULL);
    lv_obj_center(label(reset, "恢复默认", 0, 0, &ui_font, 0xf5f8ff));
    ESP_LOGI("SETTINGS", "open section=%s brightness=%u volume=%u",
        page_names[current_page], preferences.brightness, preferences.volume);
}

static void make_settings(void)
{
    static const grid_entry_t settings[] = {
        {HOME, "返回", LV_SYMBOL_LEFT, 0x3b506d},
        {BRIGHTNESS, "屏幕亮度", LV_SYMBOL_EYE_OPEN, 0xa26b2d},
        {SOUND, "声音", NULL, 0x9a4d70},
        {NETWORK, "Wi-Fi", LV_SYMBOL_WIFI, 0x36774a},
        {BLUETOOTH, "蓝牙", LV_SYMBOL_BLUETOOTH, 0x4055a3},
        {NETWORK_TIME, "网络对时", LV_SYMBOL_REFRESH, 0x3469bd},
        {SYSTEM_STATUS, "系统状态", LV_SYMBOL_LIST, 0x35647f},
    };
    menu_heading("系统设置", &ui_font);
    make_menu_grid(settings, sizeof(settings) / sizeof(settings[0]));
    ui_gesture_bar(root);
    ESP_LOGI("SETTINGS", "menu opened layout=grid columns=3 first=back sound_volume=%u sound_waves=%u",
        preferences.volume, sound_icon_waves());
}

static void audio_worker(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t tone = 0;
        xTaskNotifyWait(0, UINT32_MAX, &tone, portMAX_DELAY);
        const unsigned volume = atomic_load(&playback_volume);
        const char *source = tone & 1 ? "preview" : "timer";
        const esp_err_t err = audio_play_tone(volume, tone_requested, &tone);
        if (err == ESP_OK) {
            ESP_LOGI("AUDIO", "tone source=%s volume=%u %s", source, volume, volume ? "sent" : "muted");
        } else if (err == ESP_ERR_INVALID_STATE) {
            ESP_LOGI("AUDIO", "tone stopped source=%s", source);
        } else {
            ESP_LOGE("AUDIO", "tone source=%s volume=%u error=%s", source, volume, esp_err_to_name(err));
        }
    }
}

static void start_camera(unsigned mode)
{
    if (++camera_generation == 0) ++camera_generation;
    atomic_store(&camera_mode, mode);
    atomic_store(&camera_request, camera_generation);
    xTaskNotifyGive(camera_task);
}

static bool camera_active(unsigned session)
{
    return atomic_load(&camera_request) == session;
}

static void make_camera(void)
{
    camera_timing = (camera_timing_t){0};
    camera_pixels = heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (camera_pixels) {
        camera_view = lv_img_create(root);
        camera_image.data = camera_pixels;
        lv_img_set_src(camera_view, &camera_image);
    }
    camera_status = ui_page_chrome(root, "GC2145", &wifi_name_font, back_clicked, NULL,
        camera_pixels ? "读取相机" : "相机不可用");

    if (camera_pixels) {
        start_camera(0);
    } else {
        ESP_LOGE("CAMERA", "preview buffer unavailable");
    }
}

static void show_page(page_t page, route_t route)
{
    const page_t previous = current_page;
    if (previous == page) return;

    if (previous == SOUND) atomic_store(&audio_request, 0);
    // The camera worker only reads the UI pointers while holding the LVGL lock.
    atomic_store(&camera_request, 0);
    lv_timer_pause(work_ui_timer);
    lv_timer_pause(menu_status_timer);
    menu_wifi_icon = NULL;
    lv_obj_clean(root);
    if (camera_pixels) {
        lv_img_cache_invalidate_src(&camera_image);
        heap_caps_free(camera_pixels);
        camera_pixels = NULL;
        camera_image.data = NULL;
    }
    camera_view = NULL;
    camera_status = NULL;
    level_control = NULL;
    level_value = NULL;
    current_page = page;
    clock_ui_show_header(page != CLOCK_PAGE
#ifdef SZPI_LOCAL_FC
        && page != CONTRA && page != MARIO
#endif
    );

    if (page == HOME) make_home();
    if (page == TIMER) timer_ui_open(root, back_clicked, timer_alert);
    if (page == CLOCK_PAGE) clock_ui_open(root);
    if (page == REMINDERS) reminders_ui_open(root, back_clicked);
#ifdef SZPI_LOCAL_FC
    if (page == CONTRA || page == MARIO)
        fc_game_open(root, page == CONTRA ? FC_GAME_CONTRA : FC_GAME_MARIO, back_clicked, preferences.volume);
#endif
    if (page == CAMERA) make_camera();
    if (page == RADIO) radio_ui_open(root, preferences.volume, radio_apply_volume, back_clicked);
    if (page == LEVEL) level_ui_open(root, back_clicked);
    if (page == VOICE) voice_ui_open(root, &preferences, change_preferences, back_clicked);
    if (page == FACE_MENU) make_face_menu();
    if (page == VOICEPRINT_MENU) make_voiceprint_menu();
    if (page == VOICEPRINT_ENROLL_PAGE || page == VOICEPRINT_RECOGNIZE_PAGE)
        voiceprint_ui_open(root, page == VOICEPRINT_ENROLL_PAGE, back_clicked);
    if (page == FACE_CAPTURE_PAGE || page == FACE_RECOGNITION_PAGE) {
        const face_mode_t mode = page == FACE_CAPTURE_PAGE ? FACE_ENROLL : FACE_RECOGNIZE;
        if (face_ui_open(root, mode, back_clicked)) start_camera(mode);
    }
    if (page == SETTINGS) make_settings();
    if (page == BRIGHTNESS || page == SOUND) make_level_page();
    if (page == NETWORK) {
        header("Wi-Fi 设置");
        wifi_ui_open(root);
    }
    if (page == BLUETOOTH) {
        header("蓝牙设置");
        bt_ui_open(root);
    }
    if (page == SYSTEM_STATUS) system_status_ui_open(root, &preferences, back_clicked);
    if (page == NETWORK_TIME) {
        ui_page_chrome(root, "网络对时", &wifi_name_font, back_clicked, NULL, NULL);
        clock_ui_settings(root);
    }
    if (page == CAMERA) {
        lv_timer_reset(work_ui_timer);
        lv_timer_resume(work_ui_timer);
    }
    multi_heap_info_t dma;
    heap_caps_get_info(&dma, MALLOC_CAP_DMA);
    ESP_LOGI("NAV", "%s -> %s via %s dma_free=%u dma_largest=%u", page_names[previous], page_names[page],
        route_names[route], (unsigned)dma.total_free_bytes, (unsigned)dma.largest_free_block);
}

static void camera_worker(void *arg)
{
    (void)arg;
    unsigned previous_session = 0;
    for (;;) {
        const unsigned session = atomic_load(&camera_request);
        if (session == 0 || session == previous_session) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        previous_session = session;
        const unsigned mode = atomic_load(&camera_mode);
        if (!camera_active(session)) continue;
        if (mode) {
            face_run_camera(session, (face_mode_t)mode, camera_active);
            continue;
        }
        multi_heap_info_t dma;
        heap_caps_get_info(&dma, MALLOC_CAP_DMA);
        ESP_LOGI("CAMERA", "start request session=%u dma_free=%u dma_largest=%u",
            session, (unsigned)dma.total_free_bytes, (unsigned)dma.largest_free_block);
        esp_err_t result = board_camera_start();
        if (result != ESP_OK) {
            ESP_LOGE("CAMERA", "start failed session=%u error=%s", session, esp_err_to_name(result));
            if (lvgl_port_lock(100)) {
                if (atomic_load(&camera_request) == session) {
                    camera_timing.ready = false;
                    lv_label_set_text(camera_status, "相机不可用");
                }
                lvgl_port_unlock();
            }
            continue;
        }

        ESP_LOGI("CAMERA", "start session=%u PID=0x%04x", session, GC2145_PID);
        unsigned displayed = 0;
        unsigned failures = 0;
        while (atomic_load(&camera_request) == session) {
            camera_fb_t *frame = esp_camera_fb_get();
            if (!frame || frame->len != FRAME_BYTES || frame->width != BOARD_WIDTH || frame->height != BOARD_HEIGHT) {
                if (frame) esp_camera_fb_return(frame);
                if (++failures == 3) {
                    ESP_LOGE("CAMERA", "preview stopped after invalid frames session=%u", session);
                    if (lvgl_port_lock(100)) {
                        if (atomic_load(&camera_request) == session) {
                            camera_timing.ready = false;
                            lv_label_set_text(camera_status, "相机不可用");
                        }
                        lvgl_port_unlock();
                    }
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(30));
                continue;
            }
            failures = 0;
            atomic_fetch_add_explicit(&valid_camera_frames, 1, memory_order_relaxed);
            if (lvgl_port_lock(20)) {
                if (atomic_load(&camera_request) == session) {
                    memcpy(camera_pixels, frame->buf, FRAME_BYTES);
                    ++camera_timing.submitted;
                    atomic_fetch_add_explicit(&submitted_camera_frames, 1, memory_order_relaxed);
                    camera_timing.width = (unsigned)frame->width;
                    camera_timing.height = (unsigned)frame->height;
                    camera_timing.ready = true;
                    lv_obj_invalidate(camera_view);
                    ++displayed;
                    if (displayed == 1) {
                        ESP_LOGI("CAMERA", "first frame session=%u size=%ux%u bytes=%u RGB565",
                            session, (unsigned)frame->width, (unsigned)frame->height, (unsigned)frame->len);
                    } else if (displayed % 60 == 0) {
                        ESP_LOGI("CAMERA", "preview session=%u frames=%u", session, displayed);
                    }
                }
                lvgl_port_unlock();
            }
            esp_camera_fb_return(frame);
            vTaskDelay(pdMS_TO_TICKS(60));
        }
        board_camera_stop();
        heap_caps_get_info(&dma, MALLOC_CAP_DMA);
        ESP_LOGI("CAMERA", "stop session=%u frames=%u dma_free=%u dma_largest=%u",
            session, displayed, (unsigned)dma.total_free_bytes, (unsigned)dma.largest_free_block);
    }
}

static void display_refreshed(lv_disp_drv_t *driver, uint32_t elapsed_ms, uint32_t pixels)
{
    (void)driver;
    static bool first_refresh = true;
    if (pixels == 0) return;
    if (first_refresh) {
        first_refresh = false;
        ESP_LOGI("BOARD", "LVGL first refresh pixels=%lu elapsed_ms=%lu",
            (unsigned long)pixels, (unsigned long)elapsed_ms);
    }
    if (current_page != CAMERA || !camera_timing.ready ||
        camera_timing.submitted == camera_timing.presented) return;

    // The final draw buffer can still be in DMA when LVGL calls monitor_cb.
    if (board_display_wait_idle() != ESP_OK) return;
    camera_timing.presented = camera_timing.submitted;
    atomic_fetch_add_explicit(&presented_camera_frames, 1, memory_order_relaxed);
    const int64_t now = esp_timer_get_time();
    prune_camera_fps(now);
    camera_timing.timestamps[camera_timing.next] = now;
    camera_timing.next = (camera_timing.next + 1) % FPS_HISTORY;
    if (camera_timing.count < FPS_HISTORY) ++camera_timing.count;
    if (!camera_timing.next_log) camera_timing.next_log = now + FPS_WINDOW_US;
}

static void poll_physical_keyboard(lv_timer_t *timer)
{
    (void)timer;
    atomic_fetch_add_explicit(&ui_ticks, 1, memory_order_relaxed);
    physical_key_t key;
    while (physical_keyboard_read(&key)) {
        if (touch_keyboard_feed(&key)) continue;
        if (current_page == NETWORK && wifi_ui_handle_key(&key)) continue;
        lv_obj_t *focused = lv_group_get_focused(key_focus);
        if (key.kind == KEY_ESCAPE) {
            if (current_page != HOME) back_clicked(NULL);
            break;
        }
#ifdef SZPI_LOCAL_FC
        if (current_page == CONTRA || current_page == MARIO) continue;
#endif
        if ((key.kind == KEY_LEFT || key.kind == KEY_RIGHT) &&
            focused && lv_obj_check_type(focused, &lv_slider_class)) {
            lv_group_send_data(key_focus, key.kind == KEY_LEFT ? LV_KEY_LEFT : LV_KEY_RIGHT);
        } else if (key.kind == KEY_UP || key.kind == KEY_LEFT || (key.kind == KEY_TAB && key.shift)) {
            lv_group_focus_prev(key_focus);
        } else if (key.kind == KEY_DOWN || key.kind == KEY_RIGHT || key.kind == KEY_TAB) {
            lv_group_focus_next(key_focus);
        } else if (key.kind == KEY_ENTER && focused && lv_obj_check_type(focused, &lv_btn_class) &&
                   !lv_obj_has_state(focused, LV_STATE_DISABLED)) {
            if (current_page == RADIO) lv_event_send(focused, LV_EVENT_SHORT_CLICKED, NULL);
            lv_event_send(focused, LV_EVENT_CLICKED, NULL);
            break;
        } else {
            continue;
        }
        focused = lv_group_get_focused(key_focus);
        if (focused) {
            lv_obj_set_style_outline_width(focused, 2, LV_STATE_FOCUS_KEY);
            lv_obj_set_style_outline_color(focused, lv_color_hex(0x8ee9d6), LV_STATE_FOCUS_KEY);
            lv_obj_set_style_outline_pad(focused, -2, LV_STATE_FOCUS_KEY);
            lv_obj_add_state(focused, LV_STATE_FOCUS_KEY);
            lv_obj_scroll_to_view(focused, LV_ANIM_OFF);
        }
    }
}

static void camera_health(void *context)
{
    (void)context;
    static unsigned previous_session, captured, submitted, presented, ticks;
    const unsigned session = atomic_load(&camera_request);
    const unsigned next_captured = atomic_load_explicit(&valid_camera_frames, memory_order_relaxed);
    const unsigned next_submitted = atomic_load_explicit(&submitted_camera_frames, memory_order_relaxed);
    const unsigned next_presented = atomic_load_explicit(&presented_camera_frames, memory_order_relaxed);
    const unsigned next_ticks = atomic_load_explicit(&ui_ticks, memory_order_relaxed);
    if (session && session == previous_session && atomic_load(&camera_mode) == 0) {
        ESP_LOGI("CAMERA", "health session=%u captured=%u submitted=%u presented=%u ui_ticks=%u lcd_pending=%u",
            session, next_captured - captured, next_submitted - submitted, next_presented - presented,
            next_ticks - ticks, (unsigned)board_display_transfer_pending());
    }
    previous_session = session;
    captured = next_captured;
    submitted = next_submitted;
    presented = next_presented;
    ticks = next_ticks;
}

static unsigned reminder_volume(void)
{
    return atomic_load(&playback_volume);
}

void app_main(void)
{
#ifdef SZPI_LOCAL_FC
    // Prefer PSRAM for ordinary allocations above 256 bytes; DMA requests keep their explicit caps.
    heap_caps_malloc_extmem_enable(256);
#endif
    const esp_err_t pref_result = preferences_load(&preferences);
    if (pref_result != ESP_OK) ESP_LOGW("SETTINGS", "load failed: %s", esp_err_to_name(pref_result));
    atomic_store(&playback_volume, preferences.volume);
    ESP_LOGI("SETTINGS", "loaded brightness=%u volume=%u", preferences.brightness, preferences.volume);
    ESP_ERROR_CHECK(board_display_init(preferences.brightness));
    wifi_manager_start();
    bt_manager_start();
    ESP_ERROR_CHECK(audio_output_init());
    radio_init();
#ifdef SZPI_LOCAL_FC
    // These workers use DMA through their drivers. Their task stacks do not need internal RAM.
    const UBaseType_t stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    ESP_ERROR_CHECK(xTaskCreateWithCaps(audio_worker, "audio_tone", 4096, NULL, 4, &audio_task, stack_caps)
        == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreateWithCaps(camera_worker, "camera_preview", 6144, NULL, 4, &camera_task, stack_caps)
        == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
#else
    ESP_ERROR_CHECK(xTaskCreate(audio_worker, "audio_tone", 4096, NULL, 4, &audio_task)
        == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(camera_worker, "camera_preview", 6144, NULL, 4, &camera_task)
        == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
#endif

    lvgl_port_lock(0);
    root = lv_scr_act();
    touch_input = board_touch_input();
    read_touch = touch_input->driver->read_cb;
    touch_input->driver->read_cb = read_touch_with_navigation;
    if (!bt_mouse_init()) ESP_LOGE("BT_MOUSE", "LVGL pointer registration failed");
    lv_obj_set_style_bg_color(root, lv_color_hex(0x0d1b2a), 0);
    lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    key_focus = lv_group_create();
    lv_group_set_default(key_focus);
    menu_status_timer = lv_timer_create(refresh_menu_status, 1500, NULL);
    make_home();
    clock_ui_mount();
    reminders_init(reminder_volume);
    lv_timer_create(poll_physical_keyboard, 25, NULL);
    lv_disp_t *display = lv_disp_get_default();
    display->driver->monitor_cb = display_refreshed;
    lv_obj_invalidate(root);
    lv_refr_now(display);
    work_ui_timer = lv_timer_create(work_ui_tick, 100, NULL);
    lv_timer_pause(work_ui_timer);
    settings_save_timer = lv_timer_create(save_preferences, 400, NULL);
    lv_timer_pause(settings_save_timer);
    lvgl_port_unlock();
    const esp_timer_create_args_t health_config = {.callback = camera_health, .name = "camera_health"};
    esp_timer_handle_t health_timer;
    if (esp_timer_create(&health_config, &health_timer) == ESP_OK)
        ESP_ERROR_CHECK(esp_timer_start_periodic(health_timer, 5000000));
    ESP_LOGI("NAV", "ready page=HOME layout=320x240 launcher=grid solid_icons=yes edge_band=%dpx inward_min=%dpx", EDGE_BAND, SWIPE_MIN);
}

