#include "bt_ui.h"
#include "bt_manager.h"
#include "ui_layout.h"

#include <inttypes.h>
#include <stdint.h>
#include <string.h>

LV_FONT_DECLARE(ui_font);
LV_FONT_DECLARE(wifi_name_font);

static struct {
    lv_obj_t *status, *detail, *scan, *action, *forget, *list;
    lv_timer_t *timer;
    bt_view_t data;
    unsigned revision;
    int selected;
} view;

static lv_obj_t *caption(lv_obj_t *parent, const char *text, const lv_font_t *font)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_color(obj, lv_color_hex(0xf5f8ff), 0);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_label_set_text(obj, text);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_DOT);
    return obj;
}

static lv_obj_t *control(lv_obj_t *parent, const char *title, lv_event_cb_t cb, void *arg)
{
    lv_obj_t *obj = lv_btn_create(parent);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x20354b), 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_center(caption(obj, title, &ui_font));
    lv_obj_add_event_cb(obj, cb, LV_EVENT_CLICKED, arg);
    return obj;
}

static void enable(lv_obj_t *button, bool enabled)
{
    if (enabled) lv_obj_clear_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static bool can_choose(void)
{
    return view.data.phase == BT_IDLE || view.data.phase == BT_FAILED;
}

static void update_controls(void)
{
    const bool chosen = can_choose() && view.selected >= 0 && view.selected < (int)view.data.count;
    const bool connected = view.data.phase == BT_CONNECTED;
    lv_label_set_text(lv_obj_get_child(view.action, 0), connected ? "断开" :
        (chosen && view.data.devices[view.selected].saved ? "连接" : "配对"));
    enable(view.scan, can_choose());
    enable(view.action, connected || chosen);
    enable(view.forget, chosen && view.data.devices[view.selected].saved);
}

static void choose(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (view.selected >= 0) {
        lv_obj_clear_state(lv_obj_get_child(view.list, view.selected), LV_STATE_CHECKED);
    }
    view.selected = index;
    lv_obj_add_state(lv_event_get_target(event), LV_STATE_CHECKED);
    update_controls();
}

static void scan(lv_event_t *event)
{
    (void)event;
    bt_manager_scan();
}

static void action(lv_event_t *event)
{
    (void)event;
    if (view.data.phase == BT_CONNECTED) bt_manager_disconnect();
    else if (view.selected >= 0) bt_manager_connect(&view.data.devices[view.selected]);
}

static void forget(lv_event_t *event)
{
    (void)event;
    if (view.selected >= 0) bt_manager_forget(&view.data.devices[view.selected]);
}

static void update(lv_timer_t *timer)
{
    (void)timer;
    bt_manager_snapshot(&view.data);
    if (view.revision == view.data.revision) return;
    view.revision = view.data.revision;
    view.selected = -1;

    const char *status;
    const char *detail = "";
    switch (view.data.phase) {
    case BT_STARTING: status = "正在启动"; break;
    case BT_IDLE:
        status = view.data.auto_waiting ? "等待已保存设备唤醒" : "蓝牙低功耗输入设备";
        detail = view.data.count ? "选择设备，再配对或连接" : "让键盘进入蓝牙配对模式";
        break;
    case BT_SCANNING: status = "正在扫描"; break;
    case BT_CONNECTING: status = "连接中"; break;
    case BT_PASSKEY: status = "在蓝牙键盘输入下方数字后按回车"; break;
    case BT_CONNECTED: status = view.data.active.saved ? "已连接并保存" : "保存失败"; detail = view.data.active.name; break;
    case BT_DISCONNECTING: status = "正在断开"; break;
    case BT_FORGETTING: status = "正在忘记"; break;
    case BT_FAILED: status = "操作失败，请重试"; break;
    default: status = "蓝牙不可用"; break;
    }

    lv_label_set_text(view.status, status);
    lv_obj_set_style_text_font(view.detail, &ui_font, 0);
    if (view.data.phase == BT_PASSKEY) {
        lv_label_set_text_fmt(view.detail, "%06" PRIu32, view.data.passkey);
    } else {
        if (view.data.phase == BT_CONNECTED) lv_obj_set_style_text_font(view.detail, &wifi_name_font, 0);
        lv_label_set_text(view.detail, detail);
    }
    update_controls();

    lv_obj_clean(view.list);
    if (!view.data.count && view.data.phase == BT_IDLE) {
        caption(view.list, "没有已保存或附近的设备", &ui_font);
    }
    for (size_t i = 0; i < view.data.count; ++i) {
        const bt_device_t *device = &view.data.devices[i];
        lv_obj_t *row = control(view.list, device->saved ? "已保存" : "附近", choose, (void *)(intptr_t)i);
        lv_obj_set_size(row, lv_pct(100), 34);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x13796f), LV_STATE_CHECKED);
        lv_obj_align(lv_obj_get_child(row, 0), LV_ALIGN_RIGHT_MID, -8, 0);
        lv_obj_t *name = caption(row, device->name, &wifi_name_font);
        lv_obj_set_width(name, 222);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 8, 0);
        enable(row, can_choose());
    }
}

static void close_view(lv_event_t *event)
{
    (void)event;
    bt_manager_cancel_scan();
    lv_timer_del(view.timer);
    view.timer = NULL;
}

void bt_ui_open(lv_obj_t *screen)
{
    memset(&view, 0, sizeof(view));
    view.revision = UINT32_MAX;
    enum { LIST_Y = 86, BUTTON_WIDTH = (UI_WORK_WIDTH - 2 * UI_CONTROL_GAP) / 3 };
    lv_obj_t *body = ui_page_body(screen);
    lv_obj_add_event_cb(body, close_view, LV_EVENT_DELETE, NULL);

    view.status = caption(body, "", &ui_font);
    view.detail = caption(body, "", &ui_font);
    lv_obj_set_width(view.status, UI_WORK_WIDTH);
    lv_obj_set_width(view.detail, UI_WORK_WIDTH);
    lv_obj_set_pos(view.detail, 0, 23);

    view.scan = control(body, "扫描附近", scan, NULL);
    view.action = control(body, "配对", action, NULL);
    view.forget = control(body, "忘记", forget, NULL);
    lv_obj_t *buttons[] = {view.scan, view.action, view.forget};
    for (int i = 0; i < 3; ++i) {
        const int x = i * (BUTTON_WIDTH + UI_CONTROL_GAP);
        lv_obj_set_size(buttons[i], i == 2 ? UI_WORK_WIDTH - x : BUTTON_WIDTH, 33);
        lv_obj_set_pos(buttons[i], x, 49);
    }

    view.list = lv_obj_create(body);
    lv_obj_remove_style_all(view.list);
    lv_obj_set_pos(view.list, 0, LIST_Y);
    lv_obj_set_size(view.list, UI_WORK_WIDTH, UI_WORK_HEIGHT - LIST_Y);
    lv_obj_set_style_pad_right(view.list, UI_SCROLL_GUTTER + 2, 0);
    lv_obj_set_style_pad_row(view.list, 3, 0);
    ui_vertical_scroll(view.list);
    lv_obj_set_flex_flow(view.list, LV_FLEX_FLOW_COLUMN);
    view.timer = lv_timer_create(update, 160, NULL);
    update(NULL);
}
