#include "system_status_ui.h"

#include <stdio.h>
#include <string.h>

#include "bt_manager.h"
#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_timer.h"
#include "network_time.h"
#include "ui_layout.h"
#include "wifi_manager.h"

LV_FONT_DECLARE(wifi_name_font);

typedef enum {
    USB_LINK,
    WIFI_LINK, WIFI_SSID, WIFI_ADDRESS, WIFI_SIGNAL,
    BT_LINK, BT_PEER, BT_SAVED,
    CLOCK_STATE, UPTIME, BRIGHTNESS_STATE, VOLUME_STATE,
    PSRAM_FREE, INTERNAL_FREE, DMA_FREE, DMA_LARGEST,
    FLASH_TOTAL, APP_SIZE, APP_FREE, FLASH_TAIL, FW_VERSION, IDF_VERSION,
    ROW_COUNT,
} row_t;

typedef union {
    net_snapshot_t wifi;
    bt_view_t bt;
} link_snapshot_t;

static const char *const empty = "--";
static const char *const TAG = "SYS_STATUS";
static struct {
    lv_obj_t *values[ROW_COUNT];
    lv_timer_t *timer;
    link_snapshot_t *links;
    const preferences_t *preferences;
    char wifi_name[WIFI_NAME_BYTES], bt_name[BT_NAME_SIZE];
    lv_coord_t scroll_y;
} view;

static bool set_value(row_t row, const char *text)
{
    lv_obj_t *label = view.values[row];
    if (!strcmp(lv_label_get_text(label), text)) return false;
    lv_label_set_text(label, text);
    return true;
}

static void set_link_name(row_t row, const char *name, char *previous, size_t length)
{
    if (!strcmp(previous, name)) return;
    snprintf(previous, length, "%s", name);
    lv_label_set_text(view.values[row], name[0] ? name : empty);
}

static lv_obj_t *make_label(lv_obj_t *parent, const char *text, lv_coord_t x, lv_coord_t y,
    lv_coord_t width, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_font(label, &wifi_name_font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *make_section(lv_obj_t *scroll, const char *title)
{
    lv_obj_t *panel = lv_obj_create(scroll);
    lv_obj_remove_style_all(panel);
    lv_obj_set_width(panel, lv_pct(100));
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x182b40), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, 8, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    make_label(panel, title, 8, 4, UI_WORK_WIDTH - UI_SCROLL_GUTTER - 16, 0x81d9d0);
    return panel;
}

static void add_row(lv_obj_t *section, unsigned index, row_t row, const char *name)
{
    enum { PAD = 8, FIRST_Y = 27, ROW_HEIGHT = 22, VALUE_X = 114 };
    const lv_coord_t y = FIRST_Y + index * ROW_HEIGHT;
    make_label(section, name, PAD, y, VALUE_X - 2 * PAD, 0xaec4d9);
    view.values[row] = make_label(section, empty, VALUE_X, y,
        UI_WORK_WIDTH - UI_SCROLL_GUTTER - VALUE_X - PAD, 0xf5f8ff);
    lv_obj_set_style_text_align(view.values[row], LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_height(section, y + ROW_HEIGHT + 4);
}

static void refresh_wifi(void)
{
    net_snapshot_t *wifi = &view.links->wifi;
    wifi_snapshot(wifi);
    const char *status = wifi->connected ? "已连接" :
        wifi->stage == NET_SCANNING ? "正在扫描" :
        wifi->stage == NET_JOINING ? "正在连接" :
        wifi->stage == NET_ERROR ? "连接异常" : "未连接";
    if (wifi->error == NET_INIT_ERROR) status = "不可用";
    const bool link_changed = set_value(WIFI_LINK, status);
    set_link_name(WIFI_SSID, wifi->connected ? wifi->joined : "", view.wifi_name, sizeof(view.wifi_name));

    char value[24];
    esp_netif_t *sta = wifi->connected ? esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") : NULL;
    esp_netif_ip_info_t ip;
    const char *address = sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr ?
        esp_ip4addr_ntoa(&ip.ip, value, sizeof(value)) : NULL;
    const bool ip_changed = set_value(WIFI_ADDRESS, address ? address : empty);
    int rssi;
    const bool signal_available = wifi->connected && wifi_signal_dbm(&rssi);
    if (signal_available) {
        snprintf(value, sizeof(value), "%d dBm", rssi);
        set_value(WIFI_SIGNAL, value);
    } else set_value(WIFI_SIGNAL, empty);
    if (link_changed || ip_changed) {
        ESP_LOGI(TAG, "Wi-Fi displayed=%s online=%d ipv4=%d signal=%d",
            status, wifi->connected, address != NULL, signal_available);
    }
}

static void refresh_bluetooth(void)
{
    bt_view_t *bt = &view.links->bt;
    bt_manager_snapshot(bt);
    static const char *const names[] = {
        [BT_STARTING] = "正在启动", [BT_IDLE] = "未连接", [BT_SCANNING] = "正在扫描",
        [BT_CONNECTING] = "正在连接", [BT_PASSKEY] = "正在配对", [BT_CONNECTED] = "已连接",
        [BT_DISCONNECTING] = "正在断开", [BT_FORGETTING] = "正在移除",
        [BT_FAILED] = "操作失败", [BT_UNAVAILABLE] = "不可用",
    };
    const char *status = bt->phase == BT_IDLE && bt->auto_waiting ? "等待自动重连" : names[bt->phase];
    const bool link_changed = set_value(BT_LINK, status);
    set_link_name(BT_PEER, bt->phase == BT_CONNECTED ? bt->active.name : "",
        view.bt_name, sizeof(view.bt_name));
    unsigned saved = 0;
    for (size_t i = 0; i < bt->count; ++i) saved += bt->devices[i].saved;
    char value[16];
    snprintf(value, sizeof(value), "%u", saved);
    const bool count_changed = set_value(BT_SAVED, value);
    if (link_changed || count_changed) {
        ESP_LOGI(TAG, "Bluetooth displayed=%s phase=%d reconnect=%d saved=%u has_peer=%d",
            status, bt->phase, bt->auto_waiting, saved, bt->phase == BT_CONNECTED && bt->active.name[0]);
    }
}

static void refresh(lv_timer_t *timer)
{
    (void)timer;
    const bool usb_host = usb_serial_jtag_is_connected();
    if (set_value(USB_LINK, usb_host ? "检测到 USB 主机" : "未检测到 USB 数据")) {
        ESP_LOGI(TAG, "USB host_detected=%d", usb_host);
    }
    if (view.links) {
        refresh_wifi();
        refresh_bluetooth();
    }

    struct tm local;
    const bool clock_ready = network_time_local(&local);
    const clock_status_t clock = network_time_status();
    set_value(CLOCK_STATE, clock == CLOCK_SYNCED && clock_ready ? "已同步" :
        clock == CLOCK_SYNCING ? "正在对时" :
        clock == CLOCK_WAITING ? "等待对时" :
        clock_ready ? "本机时钟运行中" :
        clock == CLOCK_ERROR ? "对时失败" : "未对时");

    char value[40];
    const unsigned uptime = (unsigned)(esp_timer_get_time() / 1000000);
    if (uptime >= 86400) {
        snprintf(value, sizeof(value), "%u 天 %02u:%02u:%02u",
            uptime / 86400, uptime / 3600 % 24, uptime / 60 % 60, uptime % 60);
    } else {
        snprintf(value, sizeof(value), "%02u:%02u:%02u", uptime / 3600, uptime / 60 % 60, uptime % 60);
    }
    set_value(UPTIME, value);
    snprintf(value, sizeof(value), "%u%%", view.preferences->brightness);
    set_value(BRIGHTNESS_STATE, value);
    snprintf(value, sizeof(value), "%u%%", view.preferences->volume);
    set_value(VOLUME_STATE, value);

    const unsigned external = (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const unsigned psram = (unsigned)esp_psram_get_size();
    if (psram) {
        snprintf(value, sizeof(value), "%.2f / %.2f MiB", external / 1048576.0, psram / 1048576.0);
        set_value(PSRAM_FREE, value);
    }
    snprintf(value, sizeof(value), "%.1f KiB",
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024.0);
    set_value(INTERNAL_FREE, value);
    multi_heap_info_t dma;
    heap_caps_get_info(&dma, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    snprintf(value, sizeof(value), "%.1f KiB", dma.total_free_bytes / 1024.0);
    set_value(DMA_FREE, value);
    snprintf(value, sizeof(value), "%.1f KiB", dma.largest_free_block / 1024.0);
    set_value(DMA_LARGEST, value);
}

static uint64_t last_flash_partition_end(void)
{
    uint64_t end = 0;
    for (esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY,
            ESP_PARTITION_SUBTYPE_ANY, NULL); it; it = esp_partition_next(it)) {
        const esp_partition_t *partition = esp_partition_get(it);
        if (partition->flash_chip != esp_flash_default_chip) continue;
        const uint64_t partition_end = (uint64_t)partition->address + partition->size;
        if (partition_end > end) end = partition_end;
    }
    return end;
}

static void read_firmware(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    set_value(FW_VERSION, app->version);
    set_value(IDF_VERSION, app->idf_ver);

    char value[40];
    uint32_t size;
    if (esp_flash_get_size(NULL, &size) == ESP_OK) {
        snprintf(value, sizeof(value), "%.0f MiB", size / 1048576.0);
        set_value(FLASH_TOTAL, value);
        const uint64_t end = last_flash_partition_end();
        if (end && end <= size) {
            const uint32_t tail = size - (uint32_t)end;
            snprintf(value, sizeof(value), "%.3f MiB", tail / 1048576.0);
            set_value(FLASH_TAIL, value);
            ESP_LOGI(TAG, "Flash total=%u tail_unpartitioned=%u", (unsigned)size, (unsigned)tail);
        }
    }
    const esp_partition_t *partition = esp_ota_get_running_partition();
    if (!partition) return;
    const esp_partition_pos_t position = {.offset = partition->address, .size = partition->size};
    esp_image_metadata_t image = {0};
    if (esp_image_get_metadata(&position, &image) == ESP_OK && image.image_len <= partition->size) {
        snprintf(value, sizeof(value), "%.2f / %.0f MiB",
            image.image_len / 1048576.0, partition->size / 1048576.0);
        set_value(APP_SIZE, value);
        const size_t space = partition->size - image.image_len;
        snprintf(value, sizeof(value), "%.1f KiB", space / 1024.0);
        set_value(APP_FREE, value);
        ESP_LOGI(TAG, "Application used=%u partition=%u free=%u",
            (unsigned)image.image_len, (unsigned)partition->size, (unsigned)space);
    } else {
        snprintf(value, sizeof(value), "-- / %.0f MiB", partition->size / 1048576.0);
        set_value(APP_SIZE, value);
    }
}

static void close_page(lv_event_t *event)
{
    (void)event;
    if (view.timer) lv_timer_del(view.timer);
    heap_caps_free(view.links);
    ESP_LOGI(TAG, "closed");
    memset(&view, 0, sizeof(view));
}

static void scroll_end(lv_event_t *event)
{
    lv_obj_t *scroll = lv_event_get_target(event);
    const lv_coord_t y = lv_obj_get_scroll_y(scroll);
    if (y == view.scroll_y) return;
    ESP_LOGI(TAG, "scroll y=%d -> %d bottom_remaining=%d",
        view.scroll_y, y, lv_obj_get_scroll_bottom(scroll));
    view.scroll_y = y;
}

void system_status_ui_open(lv_obj_t *screen, const preferences_t *preferences, lv_event_cb_t back)
{
    ui_page_chrome(screen, "系统状态", &wifi_name_font, back, NULL, NULL);
    lv_obj_t *scroll = ui_page_body(screen);
    ui_vertical_scroll(scroll);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(scroll, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_style_pad_right(scroll, UI_SCROLL_GUTTER, 0);
    lv_obj_set_style_pad_row(scroll, 6, 0);
    lv_obj_set_style_pad_bottom(scroll, 3, 0);
    lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_event_cb(scroll, close_page, LV_EVENT_DELETE, NULL);

    lv_obj_t *usb = make_section(scroll, "USB");
    add_row(usb, 0, USB_LINK, "连接状态");

    lv_obj_t *wifi = make_section(scroll, "Wi-Fi");
    add_row(wifi, 0, WIFI_LINK, "连接状态");
    add_row(wifi, 1, WIFI_SSID, "网络名称");
    add_row(wifi, 2, WIFI_ADDRESS, "IPv4");
    add_row(wifi, 3, WIFI_SIGNAL, "信号强度");

    lv_obj_t *bt = make_section(scroll, "蓝牙");
    add_row(bt, 0, BT_LINK, "连接状态");
    add_row(bt, 1, BT_PEER, "连接设备");
    add_row(bt, 2, BT_SAVED, "已保存设备");

    lv_obj_t *system = make_section(scroll, "系统");
    add_row(system, 0, CLOCK_STATE, "网络对时");
    add_row(system, 1, UPTIME, "运行时间");
    add_row(system, 2, BRIGHTNESS_STATE, "屏幕亮度");
    add_row(system, 3, VOLUME_STATE, "系统音量");

    lv_obj_t *memory = make_section(scroll, "内存");
    add_row(memory, 0, PSRAM_FREE, "PSRAM 空闲");
    add_row(memory, 1, INTERNAL_FREE, "片内堆空闲");
    add_row(memory, 2, DMA_FREE, "DMA 空闲");
    add_row(memory, 3, DMA_LARGEST, "最大连续块");

    lv_obj_t *firmware = make_section(scroll, "存储与固件");
    add_row(firmware, 0, FLASH_TOTAL, "Flash 总容量");
    add_row(firmware, 1, APP_SIZE, "应用占用");
    add_row(firmware, 2, APP_FREE, "应用余量");
    add_row(firmware, 3, FLASH_TAIL, "末尾未分区");
    add_row(firmware, 4, FW_VERSION, "固件版本");
    add_row(firmware, 5, IDF_VERSION, "ESP-IDF");

    view.preferences = preferences;
    view.links = heap_caps_malloc(sizeof(*view.links), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    read_firmware();
    refresh(NULL);
    view.timer = lv_timer_create(refresh, 1000, NULL);
    lv_obj_update_layout(scroll);
    lv_obj_add_event_cb(scroll, scroll_end, LV_EVENT_SCROLL_END, NULL);
    ESP_LOGI(TAG, "opened refresh_ms=%d link_snapshot=%d scroll_range=%d",
        view.timer ? 1000 : 0, view.links != NULL, lv_obj_get_scroll_bottom(scroll));
}
