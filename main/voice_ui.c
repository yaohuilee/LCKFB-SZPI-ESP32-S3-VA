#include "voice_ui.h"

#include <string.h>

#include "device_tools.h"
#include "ui_layout.h"
#include "voice.h"
#include "wifi_manager.h"

LV_FONT_DECLARE(ui_font);
LV_FONT_DECLARE(wifi_name_font);

enum {
    INSET = 10,
    HEADER_HEIGHT = 40,
    BUTTON_HEIGHT = 36,
    MESSAGE_GAP = 6,
    BUBBLE_PAD_X = 10,
    BUBBLE_WIDTH = BOARD_WIDTH - 68,
    FACE_HEIGHT = 28,
};

static struct {
    lv_obj_t *status, *button, *action, *eyes[2], *history;
    lv_timer_t *timer;
    const preferences_t *preferences;
    void (*apply)(unsigned, unsigned);
    uint32_t session, message_cursor;
    UiDialogue state;
    bool connected, worker_ready, page_active, face_drawn;
} view;
static uint32_t generation;
static bool worker_created;

static lv_obj_t *label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static lv_obj_t *surface(lv_obj_t *parent, int x, int y, int width, int height, uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, width, height);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static void append_message(const UiVoiceMessage *message)
{
    lv_obj_t *row = lv_obj_create(view.history);
    lv_obj_remove_style_all(row);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, message->assistant ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_END,
        LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);

    lv_point_t size;
    lv_txt_get_size(&size, message->text, &wifi_name_font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_EXPAND);
    lv_obj_t *bubble = label(row, message->text, &wifi_name_font, 0xf7faff);
    lv_obj_set_width(bubble, LV_MIN(size.x + 2 * BUBBLE_PAD_X, BUBBLE_WIDTH));
    lv_label_set_long_mode(bubble, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_pad_hor(bubble, BUBBLE_PAD_X, 0);
    lv_obj_set_style_pad_ver(bubble, 6, 0);
    lv_obj_set_style_text_line_space(bubble, 3, 0);
    lv_obj_set_style_radius(bubble, 10, 0);
    lv_obj_set_style_bg_color(bubble, lv_color_hex(message->assistant ? 0x202f43 : 0x19574f), 0);
    lv_obj_set_style_bg_opa(bubble, LV_OPA_COVER, 0);
}

static void show_face(UiDialogue state)
{
    const bool open = state == AI_LISTEN || state == AI_REPLY;
    const int height = open ? 16 : state == AI_THINK ? 6 : 11;
    const bool unavailable = state == AI_ERROR || state == AI_OFFLINE ||
        state == AI_INTERRUPTED || state == AI_REPLY_TIMEOUT;
    const uint32_t color = state == AI_REPLY ? 0xffcf94 : unavailable ? 0x90a8ba : 0x89e5d6;
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_set_height(view.eyes[i], height);
        lv_obj_set_y(view.eyes[i], (FACE_HEIGHT - height) / 2);
        lv_obj_set_style_bg_color(view.eyes[i], lv_color_hex(color), 0);
    }
}

static void update_history(void)
{
    UiVoiceMessage message;
    if (!voice_read_message(&view.message_cursor, &message)) return;
    lv_obj_t *list = view.history;
    lv_obj_update_layout(list);
    const bool follow = lv_obj_get_scroll_bottom(list) <= 12 && !lv_obj_is_scrolling(list);
    int scroll = lv_obj_get_scroll_y(list);
    bool removed = false;
    do {
        if (lv_obj_get_child_cnt(list) >= UI_VOICE_HISTORY_SIZE) {
            lv_obj_t *first = lv_obj_get_child(list, 0);
            lv_obj_update_layout(list);
            scroll -= lv_obj_get_height(first) + MESSAGE_GAP;
            lv_obj_del(first);
            removed = true;
        }
        append_message(&message);
    } while (voice_read_message(&view.message_cursor, &message));
    lv_obj_update_layout(list);
    if (follow) scroll = lv_obj_get_scroll_y(list) + lv_obj_get_scroll_bottom(list);
    if (follow || removed) lv_obj_scroll_to_y(list, LV_MAX(0, scroll), LV_ANIM_OFF);
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    static const char *const statuses[] = {
        "待命", "正在连接", "等待绑定", "正在聆听", "正在思考", "正在回复", "请连接 Wi-Fi", "连接失败，请重试",
        "对话中断，请重试", "回复超时，请重试",
    };
    static const char *const actions[] = {
        "开始对话", "取消", "取消", "结束说话", "取消", "打断回复", "开始对话", "重试",
        "重试", "重试",
    };
    const bool connected = wifi_is_connected();
    if (connected != view.page_active && view.worker_ready) {
        view.page_active = connected;
        voice_page(connected);
        if (!connected) view.session = 0;
    }
    view.connected = connected;
    char code[UI_VOICE_CODE_SIZE] = {0};
    UiDialogue state = connected ? (view.worker_ready ? AI_IDLE : AI_ERROR) : AI_OFFLINE;
    if (view.session && connected && !voice_status(view.session, &state, code)) state = AI_CONNECTING;
    if (!view.face_drawn || state != view.state) {
        view.face_drawn = true;
        show_face(state);
        lv_obj_set_style_text_font(view.status, state == AI_REPLY_TIMEOUT ? &wifi_name_font : &ui_font, 0);
        view.state = state;
    }
    if (state == AI_BINDING && code[0]) {
        char message[64];
        lv_snprintf(message, sizeof(message), "绑定码 %s  xiaozhi.me", code);
        if (strcmp(lv_label_get_text(view.status), message)) lv_label_set_text(view.status, message);
    } else if (strcmp(lv_label_get_text(view.status), statuses[state])) {
        lv_label_set_text(view.status, statuses[state]);
    }
    if (strcmp(lv_label_get_text(view.action), actions[state])) lv_label_set_text(view.action, actions[state]);
    if (state == AI_OFFLINE || !view.worker_ready) lv_obj_add_state(view.button, LV_STATE_DISABLED);
    else lv_obj_clear_state(view.button, LV_STATE_DISABLED);

    update_history();
    voice_device_tools_update(view.session, view.preferences->brightness, view.preferences->volume, view.apply);
    voice_volume(view.preferences->volume);
}

static void talk(lv_event_t *event)
{
    (void)event;
    if (!view.connected || !view.worker_ready) return;
    if (view.state == AI_IDLE || view.state == AI_ERROR ||
        view.state == AI_INTERRUPTED || view.state == AI_REPLY_TIMEOUT) {
        if (++generation == 0) ++generation;
        view.session = generation;
        voice_volume(view.preferences->volume);
        voice_command(view.session, UI_VOICE_START);
    } else if (view.state == AI_LISTEN) {
        voice_command(view.session, UI_VOICE_FINISH);
    } else if (view.state == AI_REPLY) {
        voice_command(view.session, UI_VOICE_INTERRUPT);
    } else {
        voice_command(view.session, UI_VOICE_CANCEL);
        view.session = 0;
    }
    refresh(NULL);
}

static void close_voice(lv_event_t *event)
{
    (void)event;
    if (view.page_active) voice_page(false);
    if (view.timer) lv_timer_del(view.timer);
    view.timer = NULL;
}

void voice_ui_open(lv_obj_t *screen, const preferences_t *preferences,
    void (*apply_preferences)(unsigned, unsigned), lv_event_cb_t go_home)
{
    if (!worker_created) worker_created = voice_init() == ESP_OK;
    view = (typeof(view)){.worker_ready = worker_created, .preferences = preferences,
        .apply = apply_preferences, .message_cursor = voice_message_cursor()};
    lv_obj_t *body = surface(screen, 0, 0, BOARD_WIDTH, BOARD_HEIGHT, 0x101827, 0);
    lv_obj_add_event_cb(body, close_voice, LV_EVENT_DELETE, NULL);
    lv_obj_t *header = surface(body, INSET, INSET, BOARD_WIDTH - 2 * INSET, HEADER_HEIGHT, 0x101827, 0);
    lv_obj_t *face = surface(header, 0, 1, 43, FACE_HEIGHT, 0x17343d, 9);
    view.eyes[0] = surface(face, 11, 0, 6, 11, 0x89e5d6, LV_RADIUS_CIRCLE);
    view.eyes[1] = surface(face, 26, 0, 6, 11, 0x89e5d6, LV_RADIUS_CIRCLE);
    view.status = label(header, "", &ui_font, 0xcbe4e6);
    lv_obj_set_width(view.status, BOARD_WIDTH - 2 * INSET - 53);
    lv_obj_align(view.status, LV_ALIGN_TOP_LEFT, 53, 17);
    lv_label_set_long_mode(view.status, LV_LABEL_LONG_DOT);

    const int history_y = INSET + HEADER_HEIGHT + 8;
    const int buttons_y = BOARD_HEIGHT - INSET - BUTTON_HEIGHT;
    view.history = surface(body, INSET, history_y, BOARD_WIDTH - 2 * INSET + UI_SCROLL_GUTTER,
        buttons_y - history_y - 8, 0x101827, 0);
    lv_obj_set_style_pad_right(view.history, UI_SCROLL_GUTTER, 0);
    lv_obj_set_style_pad_row(view.history, MESSAGE_GAP, 0);
    lv_obj_set_flex_flow(view.history, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(view.history, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(view.history, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    ui_vertical_scroll(view.history);

    lv_obj_t *home = lv_btn_create(body);
    lv_obj_set_pos(home, INSET, buttons_y);
    lv_obj_set_size(home, 84, BUTTON_HEIGHT);
    lv_obj_set_style_radius(home, 9, 0);
    lv_obj_set_style_shadow_width(home, 0, 0);
    lv_obj_set_style_bg_color(home, lv_color_hex(0x263448), 0);
    lv_obj_center(label(home, "主页", &ui_font, 0xffffff));
    lv_obj_add_event_cb(home, go_home, LV_EVENT_CLICKED, NULL);
    view.button = lv_btn_create(body);
    const int action_x = INSET + 84 + 8;
    lv_obj_set_pos(view.button, action_x, buttons_y);
    lv_obj_set_size(view.button, BOARD_WIDTH - action_x - INSET, BUTTON_HEIGHT);
    lv_obj_set_style_radius(view.button, 9, 0);
    lv_obj_set_style_shadow_width(view.button, 0, 0);
    lv_obj_set_style_bg_color(view.button, lv_color_hex(0x186b61), 0);
    lv_obj_set_style_bg_color(view.button, lv_color_hex(0x263b53), LV_STATE_DISABLED);
    view.action = label(view.button, "", &ui_font, 0xffffff);
    lv_obj_center(view.action);
    lv_obj_add_event_cb(view.button, talk, LV_EVENT_CLICKED, NULL);
    refresh(NULL);
    view.timer = lv_timer_create(refresh, 120, NULL);
}
