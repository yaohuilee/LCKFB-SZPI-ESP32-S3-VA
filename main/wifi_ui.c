#include "wifi_ui.h"

#include <ctype.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "touch_keyboard.h"
#include "wifi_manager.h"
#include "board.h"
#include "ui_layout.h"

LV_FONT_DECLARE(ui_font);
LV_FONT_DECLARE(wifi_name_font);

static struct {
    lv_obj_t *screen, *body, *status, *network, *list, *keyboard, *confirm;
    lv_obj_t *confirm_buttons;
    lv_timer_t *timer;
    net_snapshot_t snapshot;
    net_ap_t chosen;
    unsigned list_revision, revision;
    bool saved_tab;
} view;

static lv_obj_t *text_at(lv_obj_t *parent, const char *text, const lv_font_t *font, int x, int y)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xf5f8ff), 0);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    return label;
}

static lv_obj_t *small_button(const char *caption, int x, lv_event_cb_t callback)
{
    lv_obj_t *button = lv_btn_create(view.body);
    lv_obj_set_pos(button, x, 23);
    lv_obj_set_size(button, (UI_WORK_WIDTH - UI_CONTROL_GAP) / 2, 32);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x263b53), 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_center(text_at(button, caption, &ui_font, 0, 0));
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, NULL);
    return button;
}

enum { WIFI_LIST_Y = 61, WIFI_JOINED_X = 64 };

static bool is_saved(const net_ap_t *ap)
{
    for (unsigned i = 0; i < view.snapshot.saved_count; ++i) {
        const net_ap_t *saved = &view.snapshot.saved[i];
        if (ap->security == saved->security && strcmp(ap->name, saved->name) == 0) return true;
    }
    return false;
}

static void busy(void)
{
    lv_label_set_text(view.status, "忙，请稍候");
    lv_label_set_text(view.network, "");
}

static const char *submit_pass(const char *password, void *context)
{
    const net_ap_t *ap = context;
    const size_t length = strlen(password);
    const bool use_saved = length == 0 && is_saved(ap);
    if (!use_saved) {
        if (length < 8) return "密码 8-63 位";
        if (length == 64) {
            for (size_t i = 0; i < length; ++i) {
                if (!isxdigit((unsigned char)password[i])) return "64 位用十六进制";
            }
        }
    }
    if (!wifi_request_join(ap, password, use_saved)) return "忙，请稍候";
    lv_label_set_text(view.status, "连接中");
    lv_label_set_text(view.network, "");
    ESP_LOGI("WIFI_UI", "keyboard submitted; stored password=%d", use_saved);
    return NULL;
}

static void keyboard_closed(lv_event_t *event)
{
    (void)event;
    view.keyboard = NULL;
}

static void confirm_closed(lv_event_t *event)
{
    (void)event;
    view.confirm = NULL;
    view.confirm_buttons = NULL;
}

bool wifi_ui_has_modal(void)
{
    return view.keyboard || view.confirm;
}

static void finish_forget(bool confirmed)
{
    if (confirmed && !wifi_request_forget(&view.chosen)) busy();
    lv_obj_del_async(view.confirm);
    view.confirm_buttons = NULL;
}

bool wifi_ui_handle_key(const physical_key_t *key)
{
    if (!view.confirm) return false;
    lv_obj_t *buttons = view.confirm_buttons;
    if (!buttons) return true;

    const uint16_t selected = lv_btnmatrix_get_selected_btn(buttons);
    switch (key->kind) {
    case KEY_ESCAPE: finish_forget(false); break;
    case KEY_ENTER: finish_forget(selected == 0); break;
    case KEY_LEFT: case KEY_UP: lv_btnmatrix_set_selected_btn(buttons, 0); break;
    case KEY_RIGHT: case KEY_DOWN: lv_btnmatrix_set_selected_btn(buttons, 1); break;
    case KEY_TAB: lv_btnmatrix_set_selected_btn(buttons, selected == 0 ? 1 : 0); break;
    default: break;
    }
    return true;
}

static void ask_forget_event(lv_event_t *event)
{
    lv_obj_t *box = lv_event_get_current_target(event);
    const uint16_t id = lv_msgbox_get_active_btn(box);
    if (view.confirm_buttons && id != LV_BTNMATRIX_BTN_NONE) finish_forget(id == 0);
}

static void choose_row(lv_event_t *event)
{
    const unsigned row = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (view.saved_tab) {
        if (row >= view.snapshot.saved_count) return;
        view.chosen = view.snapshot.saved[row];
        static const char *choices[] = {"忘记", "取消", ""};
        if (wifi_ui_has_modal()) return;
        lv_obj_t *shade = lv_obj_create(view.screen);
        view.confirm = shade;
        lv_obj_add_event_cb(shade, confirm_closed, LV_EVENT_DELETE, NULL);
        lv_obj_remove_style_all(shade);
        lv_obj_set_pos(shade, UI_INSET, UI_HEADER_HEIGHT);
        lv_obj_set_size(shade, UI_WORK_WIDTH, UI_WORK_HEIGHT);
        lv_obj_set_style_bg_color(shade, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(shade, LV_OPA_60, 0);
        lv_obj_clear_flag(shade, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *box = lv_msgbox_create(shade, "忘记此网络", view.chosen.name, choices, false);
        lv_obj_set_width(box, 286);
        lv_obj_set_style_bg_color(box, lv_color_hex(0x20354b), 0);
        lv_obj_set_style_text_color(box, lv_color_hex(0xf5f8ff), 0);
        lv_obj_set_style_text_font(box, &ui_font, 0);
        lv_obj_t *network = lv_msgbox_get_text(box);
        lv_obj_set_style_text_font(network, &wifi_name_font, 0);
        lv_obj_set_size(network, 250, 21);
        lv_label_set_long_mode(network, LV_LABEL_LONG_DOT);
        lv_obj_t *keys = lv_msgbox_get_btns(box);
        view.confirm_buttons = keys;
        lv_btnmatrix_set_selected_btn(keys, 1);
        lv_obj_set_style_bg_color(keys, lv_color_hex(0x294761), LV_PART_ITEMS);
        lv_obj_set_style_text_color(keys, lv_color_hex(0xf5f8ff), LV_PART_ITEMS);
        lv_obj_center(box);
        lv_obj_add_event_cb(box, ask_forget_event, LV_EVENT_VALUE_CHANGED, NULL);
        return;
    }
    if (row >= view.snapshot.nearby_count) return;
    view.chosen = view.snapshot.nearby[row];
    if (view.chosen.security == NET_UNSUPPORTED) {
        lv_label_set_text(view.status, "安全类型不支持");
        lv_label_set_text(view.network, "");
        return;
    }
    if (view.chosen.security == NET_OPEN) {
        if (!wifi_request_join(&view.chosen, "", false)) busy();
        else {
            lv_label_set_text(view.status, "连接中");
            lv_label_set_text(view.network, "");
        }
        return;
    }

    if (view.keyboard) return;
    const touch_keyboard_config_t keyboard = {
        .title = view.chosen.name, .title_font = &wifi_name_font,
        .hint = is_saved(&view.chosen) ? "留空用已保存密码" : "请输入密码",
        .message_font = &ui_font, .max_length = 64, .password = true,
        .submit = submit_pass, .context = &view.chosen,
    };
    view.keyboard = touch_keyboard_open(view.screen, &keyboard);
    if (view.keyboard) {
        lv_obj_add_event_cb(view.keyboard, keyboard_closed, LV_EVENT_DELETE, NULL);
        ESP_LOGI("WIFI_UI", "keyboard opened");
    }
}

static void draw_list(void)
{
    lv_obj_clean(view.list);
    lv_obj_scroll_to_y(view.list, 0, LV_ANIM_OFF);
    const net_ap_t *entries = view.saved_tab ? view.snapshot.saved : view.snapshot.nearby;
    const unsigned count = view.saved_tab ? view.snapshot.saved_count : view.snapshot.nearby_count;
    if (count == 0) {
        text_at(view.list, view.saved_tab ? "没有已保存网络" : "没有找到网络", &ui_font, 0, 0);
        return;
    }

    for (unsigned i = 0; i < count; ++i) {
        const net_ap_t *entry = &entries[i];
        lv_obj_t *row = lv_btn_create(view.list);
        lv_obj_set_size(row, lv_pct(100), 30);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x20354b), 0);
        lv_obj_set_style_radius(row, 6, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_add_event_cb(row, choose_row, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *name = text_at(row, entry->name, &wifi_name_font, 8, 5);
        lv_obj_set_size(name, view.saved_tab ? 225 : 187, 20);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 8, 1);
        if (view.saved_tab) {
            lv_obj_align(text_at(row, "忘记", &ui_font, 0, 0), LV_ALIGN_RIGHT_MID, -8, 0);
        } else {
            if (is_saved(entry)) lv_obj_align(text_at(row, LV_SYMBOL_OK, LV_FONT_DEFAULT, 0, 0),
                LV_ALIGN_RIGHT_MID, -84, 0);
            lv_obj_t *rssi = text_at(row, "", LV_FONT_DEFAULT, 0, 0);
            lv_obj_set_size(rssi, 76, 20);
            lv_label_set_long_mode(rssi, LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(rssi, LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_align(rssi, LV_ALIGN_RIGHT_MID, -8, 0);
            lv_label_set_text_fmt(rssi, "%d dBm", entry->rssi);
        }
    }
}

static const char *status_text(void)
{
    switch (view.snapshot.stage) {
    case NET_SCANNING: return "正在扫描";
    case NET_JOINING: return "连接中";
    case NET_ONLINE: return "已连接";
    case NET_IDLE: return "未连接";
    case NET_ERROR: break;
    }
    switch (view.snapshot.error) {
    case NET_SCAN_ERROR: return "扫描失败";
    case NET_AUTH_ERROR: return "密码错误，请重试";
    case NET_DHCP_ERROR: return "获取地址失败";
    case NET_STORE_ERROR: return "保存失败";
    case NET_PROFILES_FULL: return "已满，请先忘记一个网络";
    case NET_INIT_ERROR: return "无线网络不可用";
    default: return "连接失败";
    }
}

static void update(lv_timer_t *timer)
{
    (void)timer;
    wifi_snapshot(&view.snapshot);
    if (view.revision != view.snapshot.revision) {
        view.revision = view.snapshot.revision;
        lv_label_set_text(view.status, status_text());
        lv_label_set_text(view.network, view.snapshot.stage == NET_ONLINE ? view.snapshot.joined : "");
    }
    if (view.list_revision != view.snapshot.list_revision) {
        view.list_revision = view.snapshot.list_revision;
        draw_list();
    }
}

static void scan_clicked(lv_event_t *event)
{
    (void)event;
    view.saved_tab = false;
    draw_list();
    if (!wifi_request_scan()) busy();
    else {
        lv_label_set_text(view.status, "正在扫描");
        lv_label_set_text(view.network, "");
    }
}

static void saved_clicked(lv_event_t *event)
{
    (void)event;
    view.saved_tab = true;
    draw_list();
}

static void wifi_close(lv_event_t *event)
{
    (void)event;
    wifi_cancel_scan();
    if (view.timer) lv_timer_del(view.timer);
    view.timer = NULL;
}

void wifi_ui_open(lv_obj_t *screen)
{
    memset(&view, 0, sizeof(view));
    view.screen = screen;
    view.revision = view.list_revision = UINT32_MAX;
    view.body = ui_page_body(screen);
    lv_obj_add_event_cb(view.body, wifi_close, LV_EVENT_DELETE, NULL);

    view.status = text_at(view.body, "", &ui_font, 1, 0);
    lv_obj_set_size(view.status, UI_WORK_WIDTH - 1, 22);
    lv_label_set_long_mode(view.status, LV_LABEL_LONG_DOT);
    view.network = text_at(view.body, "", &wifi_name_font, WIFI_JOINED_X, 3);
    lv_obj_set_size(view.network, UI_WORK_WIDTH - WIFI_JOINED_X, 21);
    lv_label_set_long_mode(view.network, LV_LABEL_LONG_DOT);
    small_button("扫描附近", 0, scan_clicked);
    small_button("已保存", (UI_WORK_WIDTH + UI_CONTROL_GAP) / 2, saved_clicked);

    view.list = lv_obj_create(view.body);
    lv_obj_remove_style_all(view.list);
    lv_obj_set_pos(view.list, 0, WIFI_LIST_Y);
    lv_obj_set_size(view.list, UI_WORK_WIDTH, UI_WORK_HEIGHT - WIFI_LIST_Y);
    lv_obj_set_style_pad_all(view.list, 2, 0);
    lv_obj_set_style_pad_right(view.list, UI_SCROLL_GUTTER + 2, 0);
    lv_obj_set_style_pad_row(view.list, 3, 0);
    ui_vertical_scroll(view.list);
    lv_obj_set_flex_flow(view.list, LV_FLEX_FLOW_COLUMN);

    update(NULL);
    view.timer = lv_timer_create(update, 180, NULL);
    if (!view.snapshot.nearby_count && view.snapshot.stage != NET_SCANNING &&
            view.snapshot.stage != NET_JOINING && view.snapshot.stage != NET_ERROR) scan_clicked(NULL);
}

