#include "bt_manager.h"
#include "bt_mouse.h"
#include "physical_keyboard.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_bt.h"
#include "esp_check.h"
#include "esp_bt_main.h"
#include "esp_gap_ble_api.h"
#include "esp_hidh.h"
#include "esp_hidh_gattc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#define TAG "BT_UI"

static SemaphoreHandle_t mutex;
static TaskHandle_t worker;
static esp_timer_handle_t pairing_timer;
static esp_timer_handle_t reconnect_timer;
static bt_device_t reconnect_peer;
static bt_device_t reconnect_candidate;
static bool reconnect_found;
static bool connect_queued;
static bool auto_connecting;
static unsigned reconnect_delay;
typedef enum { SCAN_OFF, SCAN_FOREGROUND, SCAN_RECONNECT, SCAN_CANCELLING } scan_mode_t;
static scan_mode_t scan_mode;
static bool scan_started, scan_stop_pending, scan_completed;
static bt_phase_t phase = BT_STARTING;
static unsigned revision;
static uint32_t passkey;
static bt_device_t selected;
static bt_device_t nearby[BT_DEVICE_LIMIT];
static size_t nearby_count;
static bt_device_t saved[BT_DEVICE_LIMIT];
static size_t saved_count;
static esp_hidh_dev_t *connection;
static bool paired;
static bool has_keyboard;
static bool keyboard_input_seen, mouse_input_seen;
static bool open_waiting;
static esp_gatt_if_t open_interface;
static esp_ble_gattc_cb_param_t open_event;
static uint16_t hid_start, hid_end, security_handle;
static esp_ble_gattc_cb_param_t search_event;

static esp_ble_scan_params_t scan_params = {
    .scan_type = BLE_SCAN_TYPE_ACTIVE,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
    .scan_interval = 0x60,
    .scan_window = 0x30,
    .scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE,
};

static void lock(void) { xSemaphoreTake(mutex, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(mutex); }

static void set_phase(bt_phase_t next)
{
    phase = next;
    ++revision;
}

static bool same_addr(const uint8_t *a, const uint8_t *b)
{
    return memcmp(a, b, ESP_BD_ADDR_LEN) == 0;
}

static void name_key(const uint8_t *a, char key[13])
{
    snprintf(key, 13, "%02x%02x%02x%02x%02x%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
}

static void load_saved(void)
{
    static esp_ble_bond_dev_t bonds[BT_DEVICE_LIMIT];
    int count = BT_DEVICE_LIMIT;
    if (esp_ble_get_bond_device_list(&count, bonds) != ESP_OK) return;
    saved_count = 0;
    nvs_handle_t nvs;
    if (nvs_open("ble_hid", NVS_READONLY, &nvs) != ESP_OK) return;
    for (int i = 0; i < count; ++i) {
        bt_device_t item = {.type = bonds[i].bd_addr_type, .saved = true};
        memcpy(item.addr, bonds[i].bd_addr, sizeof(item.addr));
        char key[13];
        size_t capacity = sizeof(item.name);
        name_key(item.addr, key);
        if (nvs_get_str(nvs, key, item.name, &capacity) == ESP_OK) saved[saved_count++] = item;
    }
    nvs_close(nvs);
}

static bool save_name(const bt_device_t *device)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("ble_hid", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return false;
    char key[13];
    name_key(device->addr, key);
    err = nvs_set_str(nvs, key, device->name);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err == ESP_OK;
}

static bool erase_name(const uint8_t *addr)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("ble_hid", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return false;
    char key[13];
    name_key(addr, key);
    err = nvs_erase_key(nvs, key);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
}

static bool idle(void)
{
    return !connection && (phase == BT_IDLE || phase == BT_FAILED);
}

static const bt_device_t *find_saved(const uint8_t *addr)
{
    for (size_t i = 0; i < saved_count; ++i) {
        if (same_addr(saved[i].addr, addr)) return &saved[i];
    }
    return NULL;
}

static void load_reconnect_peer(void)
{
    nvs_handle_t nvs;
    uint8_t addr[ESP_BD_ADDR_LEN];
    size_t len = sizeof(addr);
    if (nvs_open("ble_hid", NVS_READONLY, &nvs) != ESP_OK) return;
    esp_err_t err = nvs_get_blob(nvs, "resume_peer", addr, &len);
    nvs_close(nvs);
    const bt_device_t *device = NULL;
    if (err == ESP_OK && len == sizeof(addr)) device = find_saved(addr);
    if (err == ESP_ERR_NVS_NOT_FOUND && saved_count == 1) device = &saved[0];
    if (device) reconnect_peer = *device;
}

static void set_reconnect_peer(const bt_device_t *device)
{
    const bool same = reconnect_peer.saved == (device != NULL) &&
        (!device || same_addr(reconnect_peer.addr, device->addr));
    if (same) return;

    reconnect_peer = device ? *device : (bt_device_t){0};
    // A zero address records an explicit disconnect even with only one saved bond.
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("ble_hid", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, "resume_peer", reconnect_peer.addr, sizeof(reconnect_peer.addr));
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (err != ESP_OK) ESP_LOGW(TAG, "reconnect preference store failed: %s", esp_err_to_name(err));
}

static void schedule_reconnect(void)
{
    if (!idle() || scan_mode != SCAN_OFF || !reconnect_peer.saved ||
        !find_saved(reconnect_peer.addr)) return;
    if (esp_timer_is_active(reconnect_timer)) return;
    reconnect_delay = reconnect_delay ? (reconnect_delay < 8 ? reconnect_delay * 2 : 8) : 1;
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_timer_start_once(reconnect_timer, reconnect_delay * 1000000ULL));
}

static void begin_connection(const bt_device_t *device, bool automatic)
{
    esp_timer_stop(reconnect_timer);
    selected = *device;
    paired = device->saved;
    has_keyboard = false;
    keyboard_input_seen = mouse_input_seen = false;
    auto_connecting = automatic;
    set_phase(BT_CONNECTING);
    ESP_LOGI(TAG, "connection started saved=%s mode=%s", device->saved ? "yes" : "no",
        automatic ? "auto" : "manual");
    if (scan_mode == SCAN_OFF) xTaskNotifyGive(worker);
    else connect_queued = true;
}

static void finish_scan(bool success)
{
    const scan_mode_t finished = scan_mode;
    scan_mode = SCAN_OFF;
    scan_started = scan_stop_pending = scan_completed = false;
    if (finished == SCAN_CANCELLING && phase == BT_SCANNING) {
        nearby_count = 0;
        set_phase(BT_IDLE);
        ESP_LOGI(TAG, "foreground scan stopped on exit");
    } else if (finished == SCAN_FOREGROUND && phase == BT_SCANNING) {
        set_phase(success ? BT_IDLE : BT_FAILED);
        ESP_LOGI(TAG, "scan %s nearby=%u saved=%u", success ? "complete" : "failed",
            (unsigned)nearby_count, (unsigned)saved_count);
    }
    if (connect_queued) {
        connect_queued = false;
        xTaskNotifyGive(worker);
    } else if (idle() && success && finished == SCAN_RECONNECT && reconnect_found &&
               reconnect_peer.saved && find_saved(reconnect_peer.addr)) {
        ESP_LOGI(TAG, "saved device advertising");
        begin_connection(&reconnect_candidate, true);
    } else {
        schedule_reconnect();
    }
}

static void reconnect_scan(void *arg)
{
    (void)arg;
    lock();
    if (idle() && scan_mode == SCAN_OFF && reconnect_peer.saved && find_saved(reconnect_peer.addr)) {
        reconnect_found = false;
        scan_mode = SCAN_RECONNECT;
        ESP_LOGD(TAG, "waiting for saved device advertisement");
        if (esp_ble_gap_set_scan_params(&scan_params) != ESP_OK) finish_scan(false);
    }
    unlock();
}

static bool selectable(esp_ble_evt_type_t event)
{
    return event == ESP_BLE_EVT_CONN_ADV || event == ESP_BLE_EVT_CONN_DIR_ADV || event == ESP_BLE_EVT_SCAN_RSP;
}

static bool is_hid_advertisement(const uint8_t *data, size_t len, bt_device_t *item)
{
    bool hid = false;
    for (size_t i = 0; i < len && data[i] && i + data[i] < len; i += data[i] + 1) {
        const uint8_t type = data[i + 1];
        const uint8_t *payload = data + i + 2;
        const size_t size = data[i] - 1;
        if (type == ESP_BLE_AD_TYPE_16SRV_CMPL || type == ESP_BLE_AD_TYPE_16SRV_PART) {
            for (size_t j = 0; j + 1 < size; j += 2) {
                if (payload[j] == 0x12 && payload[j + 1] == 0x18) hid = true;
            }
        } else if (type == ESP_BLE_AD_TYPE_APPEARANCE && size == 2) {
            if (payload[1] == 0x03) {
                // Generic HID and its keyboard, mouse, and controller subtypes.
                hid |= (payload[0] & 0xc0) == 0xc0;
            }
        } else if (type == ESP_BLE_AD_TYPE_NAME_CMPL || (type == ESP_BLE_AD_TYPE_NAME_SHORT && !item->name[0])) {
            size_t n = size < sizeof(item->name) ? size : sizeof(item->name) - 1;
            if (n < size) {
                while (n && (payload[n] & 0xc0) == 0x80) --n;
            }
            for (size_t j = 0; j < n; ++j) item->name[j] = payload[j] < 0x20 ? ' ' : payload[j];
            item->name[n] = '\0';
        }
    }
    return hid;
}

static void scan_result(const struct ble_scan_result_evt_param *event)
{
    if (!selectable(event->ble_evt_type) ||
        event->adv_data_len + event->scan_rsp_len > sizeof(event->ble_adv)) return;
    lock();
    if (scan_mode == SCAN_RECONNECT && reconnect_peer.saved &&
        event->ble_evt_type != ESP_BLE_EVT_SCAN_RSP && same_addr(event->bda, reconnect_peer.addr)) {
        reconnect_candidate = reconnect_peer;
        reconnect_candidate.type = event->ble_addr_type;
        reconnect_candidate.rssi = event->rssi;
        reconnect_found = true;
    }
    if (scan_mode != SCAN_FOREGROUND || phase != BT_SCANNING) {
        unlock();
        return;
    }

    bt_device_t item = {.type = event->ble_addr_type, .rssi = event->rssi};
    memcpy(item.addr, event->bda, sizeof(item.addr));
    const bool has_hid = is_hid_advertisement(event->ble_adv, event->adv_data_len, &item);
    const bool has_hid_response = is_hid_advertisement(event->ble_adv + event->adv_data_len, event->scan_rsp_len, &item);
    size_t i = 0;
    while (i < nearby_count && !same_addr(nearby[i].addr, item.addr)) ++i;
    if (i < nearby_count) {
        nearby[i].rssi = item.rssi;
        if (item.name[0]) memcpy(nearby[i].name, item.name, sizeof(item.name));
    } else if (nearby_count < BT_DEVICE_LIMIT && (has_hid || has_hid_response)) {
        if (!item.name[0]) snprintf(item.name, sizeof(item.name), "BLE HID %02X:%02X", item.addr[4], item.addr[5]);
        nearby[nearby_count++] = item;
    }
    unlock();
}

static void complete_open(void)
{
    if (!open_waiting) return;
    open_waiting = false;
    esp_timer_stop(pairing_timer);
    esp_hidh_gattc_event_handler(ESP_GATTC_OPEN_EVT, open_interface, &open_event);
}

static void pairing_timeout(void *arg)
{
    (void)arg;
    lock();
    if (open_waiting) esp_ble_gap_disconnect(open_event.open.remote_bda);
    unlock();
}

static void gatt_event(esp_gattc_cb_event_t event, esp_gatt_if_t interface, esp_ble_gattc_cb_param_t *data)
{
    if (event == ESP_GATTC_OPEN_EVT && data->open.status == ESP_GATT_OK) {
        hid_start = hid_end = security_handle = 0;
        lock();
        if (phase == BT_CONNECTING && same_addr(selected.addr, data->open.remote_bda)) {
            if (!paired) {
                // Protected HID descriptors may be unreadable until pairing finishes.
                open_waiting = true;
                open_interface = interface;
                open_event = *data;
                if (esp_ble_set_encryption(data->open.remote_bda, ESP_BLE_SEC_ENCRYPT) != ESP_OK ||
                    esp_timer_start_once(pairing_timer, 45000000) != ESP_OK) {
                    esp_ble_gap_disconnect(data->open.remote_bda);
                }
                unlock();
                return;
            }
            esp_ble_set_encryption(data->open.remote_bda, ESP_BLE_SEC_ENCRYPT);
        }
        unlock();
    } else if (event == ESP_GATTC_SEARCH_RES_EVT && data->search_res.srvc_id.uuid.len == ESP_UUID_LEN_16 &&
               data->search_res.srvc_id.uuid.uuid.uuid16 == ESP_GATT_UUID_HID_SVC) {
        hid_start = data->search_res.start_handle;
        hid_end = data->search_res.end_handle;
    } else if (event == ESP_GATTC_SEARCH_CMPL_EVT) {
        // Verify encryption even when reconnecting with an existing bond.
        // The HID library starts receiving reports after this event is forwarded.
        const esp_bt_uuid_t uuid = {.len = ESP_UUID_LEN_16, .uuid.uuid16 = ESP_GATT_UUID_HID_INFORMATION};
        const uint16_t id = data->search_cmpl.conn_id;
        esp_gattc_char_elem_t info;
        uint16_t count = 1;
        if (data->search_cmpl.status == ESP_GATT_OK && hid_start &&
            esp_ble_gattc_get_char_by_uuid(interface, id, hid_start, hid_end, uuid, &info, &count) == ESP_GATT_OK &&
            count && esp_ble_gattc_read_char(interface, id, info.char_handle, ESP_GATT_AUTH_REQ_NO_MITM) == ESP_OK) {
            security_handle = info.char_handle;
            search_event = *data;
        } else {
            ESP_LOGW(TAG, "HID security probe unavailable");
            esp_ble_gattc_close(interface, id);
        }
        return;
    } else if (event == ESP_GATTC_READ_CHAR_EVT && security_handle && data->read.handle == security_handle &&
               data->read.conn_id == search_event.search_cmpl.conn_id) {
        security_handle = 0;
        if (data->read.status == ESP_GATT_OK) {
            esp_hidh_gattc_event_handler(ESP_GATTC_SEARCH_CMPL_EVT, interface, &search_event);
        } else {
            ESP_LOGW(TAG, "HID encryption check failed status=0x%x", data->read.status);
            esp_ble_gattc_close(interface, data->read.conn_id);
        }
        return;
    } else if (event == ESP_GATTC_CLOSE_EVT) {
        security_handle = 0;
        lock();
        if (open_waiting && same_addr(open_event.open.remote_bda, data->close.remote_bda)) {
            open_waiting = false;
            esp_timer_stop(pairing_timer);
        }
        unlock();
    }
    esp_hidh_gattc_event_handler(event, interface, data);
}

static void auth_complete(esp_ble_auth_cmpl_t *auth)
{
    lock();
    if (phase != BT_CONNECTING && phase != BT_PASSKEY && phase != BT_CONNECTED) {
        unlock();
        return;
    }

    if (auth->success) {
        // Bluedroid supplies the peer's identity address when it resolves a private address.
        memcpy(selected.addr, auth->bd_addr, sizeof(selected.addr));
        selected.type = auth->addr_type;
        paired |= (auth->auth_mode & ESP_LE_AUTH_BOND) != 0;
        if (phase == BT_PASSKEY) set_phase(BT_CONNECTING);
        ESP_LOGI(TAG, "authentication complete");
        complete_open();
    } else {
        ESP_LOGW(TAG, "authentication failed reason=0x%x", auth->fail_reason);
        if (open_waiting) {
            esp_ble_gap_disconnect(open_event.open.remote_bda);
        } else if (connection) {
            paired = false;
            physical_keyboard_reset();
            bt_mouse_reset();
            load_saved();
            set_phase(BT_FAILED);
            esp_hidh_dev_close(connection);
        }
    }
    unlock();
}

static void gap_event(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *data)
{
    switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
        lock();
        if (scan_mode == SCAN_CANCELLING) {
            finish_scan(false);
        } else if (scan_mode != SCAN_OFF &&
                   (data->scan_param_cmpl.status != ESP_BT_STATUS_SUCCESS ||
                    esp_ble_gap_start_scanning(scan_mode == SCAN_RECONNECT ? 3 : 5) != ESP_OK)) {
            finish_scan(false);
        }
        unlock();
        break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
        lock();
        if (scan_mode != SCAN_OFF) {
            if (data->scan_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                finish_scan(false);
            } else {
                scan_started = true;
                if (scan_mode == SCAN_CANCELLING) scan_stop_pending = esp_ble_gap_stop_scanning() == ESP_OK;
            }
        }
        unlock();
        break;
    case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
        lock();
        if (scan_stop_pending) {
            scan_stop_pending = false;
            if (data->scan_stop_cmpl.status == ESP_BT_STATUS_SUCCESS || scan_completed) finish_scan(false);
        }
        unlock();
        break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT:
        if (data->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
            scan_result(&data->scan_rst);
        } else if (data->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
            lock();
            if (scan_stop_pending) scan_completed = true;
            else if (scan_mode != SCAN_OFF) finish_scan(true);
            unlock();
        }
        break;
    case ESP_GAP_BLE_SEC_REQ_EVT: {
        lock();
        const bool accept = (phase == BT_CONNECTING || phase == BT_PASSKEY || connection) &&
            (same_addr(selected.addr, data->ble_security.ble_req.bd_addr) ||
             (open_waiting && same_addr(open_event.open.remote_bda, data->ble_security.ble_req.bd_addr)));
        unlock();
        esp_ble_gap_security_rsp(data->ble_security.ble_req.bd_addr, accept);
        break;
    }
    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
        lock();
        if (phase == BT_CONNECTING || phase == BT_PASSKEY) {
            passkey = data->ble_security.key_notif.passkey;
            set_phase(BT_PASSKEY);
            ESP_LOGI(TAG, "passkey displayed on device");
        }
        unlock();
        break;
    case ESP_GAP_BLE_NC_REQ_EVT:
        esp_ble_confirm_reply(data->ble_security.key_notif.bd_addr, false);
        break;
    case ESP_GAP_BLE_PASSKEY_REQ_EVT:
        esp_ble_passkey_reply(data->ble_security.ble_req.bd_addr, false, 0);
        break;
    case ESP_GAP_BLE_AUTH_CMPL_EVT:
        auth_complete(&data->ble_security.auth_cmpl);
        break;
    case ESP_GAP_BLE_REMOVE_BOND_DEV_COMPLETE_EVT:
        lock();
        if (phase == BT_FORGETTING && same_addr(selected.addr, data->remove_bond_dev_cmpl.bd_addr)) {
            const bool removed = data->remove_bond_dev_cmpl.status == ESP_BT_STATUS_SUCCESS && erase_name(selected.addr);
            load_saved();
            if (same_addr(selected.addr, reconnect_peer.addr) && !find_saved(selected.addr)) {
                set_reconnect_peer(NULL);
            }
            set_phase(removed ? BT_IDLE : BT_FAILED);
            ESP_LOGI(TAG, "forget %s saved=%u", removed ? "complete" : "failed", (unsigned)saved_count);
            schedule_reconnect();
        }
        unlock();
        break;
    default:
        break;
    }
}

static void hid_event(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    (void)arg;
    (void)base;
    esp_hidh_event_data_t *event = event_data;
    switch (id) {
    case ESP_HIDH_OPEN_EVENT: {
        lock();
        connection = event->open.dev;
        esp_hid_report_item_t *reports = NULL;
        size_t count = 0;
        bool has_input = false;
        bool has_mouse = false;
        size_t map_count = 0;
        esp_hid_raw_report_map_t *maps = NULL;
        esp_hidh_dev_report_maps_get(connection, &map_count, &maps);
        if (esp_hidh_dev_reports_get(connection, &count, &reports) == ESP_OK) {
            for (size_t i = 0; i < count; ++i) {
                if (reports[i].report_type != ESP_HID_REPORT_TYPE_INPUT) continue;
                has_input = true;
                has_keyboard |= reports[i].usage == ESP_HID_USAGE_KEYBOARD;
                const esp_hid_report_item_t *report = &reports[i];
                if (report->usage == ESP_HID_USAGE_MOUSE && report->protocol_mode == ESP_HID_PROTOCOL_MODE_REPORT &&
                    report->map_index < map_count && maps && maps[report->map_index].data) {
                    const esp_hid_raw_report_map_t *map = &maps[report->map_index];
                    has_mouse |= bt_mouse_add_report(report->map_index, report->report_id, map->data, map->len);
                }
            }
            free(reports);
        }
        if (!paired || !has_input || (!selected.saved && !save_name(&selected))) {
            if (paired && !selected.saved) esp_ble_remove_bond_device(selected.addr);
            set_phase(BT_FAILED);
            esp_hidh_dev_close(connection);
        } else {
            if (!selected.saved) {
                load_saved();
                for (size_t i = 0; i < saved_count; ++i) {
                    if (same_addr(saved[i].addr, selected.addr)) selected.saved = true;
                }
            }
            if (!selected.saved) {
                erase_name(selected.addr);
                esp_ble_remove_bond_device(selected.addr);
                set_phase(BT_FAILED);
                esp_hidh_dev_close(connection);
                unlock();
                break;
            }
            set_reconnect_peer(&selected);
            reconnect_delay = 0;
            set_phase(BT_CONNECTED);
            ESP_LOGI(TAG, "connected name=%s keyboard=%s mouse=%s mode=%s profiles=%u",
                selected.name, has_keyboard ? "yes" : "no", has_mouse ? "yes" : "no",
                auto_connecting ? "auto" : "manual", (unsigned)saved_count);
            auto_connecting = false;
        }
        unlock();
        break;
    }
    case ESP_HIDH_INPUT_EVENT:
        lock();
        if (event->input.dev == connection && phase == BT_CONNECTED && paired && selected.saved) {
            if (event->input.usage == ESP_HID_USAGE_KEYBOARD) {
                if (!keyboard_input_seen) {
                    keyboard_input_seen = true;
                    ESP_LOGI(TAG, "first keyboard report len=%u", (unsigned)event->input.length);
                }
                physical_keyboard_report(event->input.data, event->input.length);
            } else if (event->input.usage == ESP_HID_USAGE_MOUSE) {
                if (!mouse_input_seen) {
                    mouse_input_seen = true;
                    ESP_LOGI(TAG, "first mouse report len=%u", (unsigned)event->input.length);
                }
                bt_mouse_report(event->input.map_index, event->input.report_id, event->input.data, event->input.length);
            }
        }
        unlock();
        break;
    case ESP_HIDH_CLOSE_EVENT:
        lock();
        if (event->close.dev == connection) {
            connection = NULL;
            paired = false;
            has_keyboard = false;
            passkey = 0;
            physical_keyboard_reset();
            bt_mouse_reset();
            set_phase(phase == BT_FAILED ? BT_FAILED : BT_IDLE);
            ESP_LOGI(TAG, "disconnected reason=0x%x saved=%u", event->close.reason, (unsigned)saved_count);
            schedule_reconnect();
        }
        unlock();
        esp_hidh_dev_free(event->close.dev);
        break;
    default:
        break;
    }
}

static esp_err_t init_bt(void)
{
    esp_bt_controller_config_t controller = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_bt_controller_init(&controller), TAG, "controller init");
    ESP_RETURN_ON_ERROR(esp_bt_controller_enable(ESP_BT_MODE_BLE), TAG, "controller enable");
    ESP_RETURN_ON_ERROR(esp_bluedroid_init(), TAG, "Bluedroid init");
    ESP_RETURN_ON_ERROR(esp_bluedroid_enable(), TAG, "Bluedroid enable");
    ESP_RETURN_ON_ERROR(esp_ble_gap_register_callback(gap_event), TAG, "GAP callback");
    ESP_RETURN_ON_ERROR(esp_ble_gattc_register_callback(gatt_event), TAG, "GATT callback");

    const esp_timer_create_args_t timeout = {.callback = pairing_timeout, .name = "ble_pair"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&timeout, &pairing_timer), TAG, "pair timeout");
    const esp_timer_create_args_t resume = {.callback = reconnect_scan, .name = "ble_reconnect"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&resume, &reconnect_timer), TAG, "reconnect timer");
    uint8_t auth = ESP_LE_AUTH_REQ_SC_MITM_BOND;
    uint8_t capability = ESP_IO_CAP_OUT;
    uint8_t key_mask = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t key_size = 16;
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, 1), TAG, "security mode");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &capability, 1), TAG, "display capability");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &key_mask, 1), TAG, "initiator keys");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &key_mask, 1), TAG, "responder keys");
    ESP_RETURN_ON_ERROR(esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size, 1), TAG, "key size");

    const esp_hidh_config_t hid = {.callback = hid_event, .event_stack_size = 4096};
    return esp_hidh_init(&hid);
}

static void bt_worker(void *arg)
{
    (void)arg;
    const esp_err_t err = init_bt();
    lock();
    if (err != ESP_OK) {
        set_phase(BT_UNAVAILABLE);
        unlock();
        ESP_LOGE(TAG, "init failed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    load_saved();
    load_reconnect_peer();
    set_phase(BT_IDLE);
    ESP_LOGI(TAG, "BLE HID ready saved=%u auto=%s", (unsigned)saved_count, reconnect_peer.saved ? "yes" : "no");
    schedule_reconnect();
    unlock();
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        lock();
        bt_device_t target = selected;
        unlock();
        if (!esp_hidh_dev_open(target.addr, ESP_HID_TRANSPORT_BLE, target.type)) {
            lock();
            passkey = 0;
            if (paired && !selected.saved) esp_ble_remove_bond_device(selected.addr);
            load_saved();
            set_phase(auto_connecting ? BT_IDLE : BT_FAILED);
            ESP_LOGW(TAG, "connection failed mode=%s", auto_connecting ? "auto" : "manual");
            auto_connecting = false;
            schedule_reconnect();
            unlock();
        }
    }
}

void bt_manager_start(void)
{
    mutex = xSemaphoreCreateMutex();
    if (!mutex || !physical_keyboard_init() ||
        xTaskCreate(bt_worker, "ble_hid", 6144, NULL, 4, &worker) != pdPASS) {
        phase = BT_UNAVAILABLE;
        ESP_LOGE(TAG, "Bluetooth tasks unavailable");
    }
}

void bt_manager_snapshot(bt_view_t *view)
{
    if (mutex) lock();
    *view = (bt_view_t){0};
    view->phase = phase;
    view->revision = revision;
    view->passkey = passkey;
    view->active = selected;
    view->auto_waiting = reconnect_peer.saved && find_saved(reconnect_peer.addr);
    for (size_t i = 0; i < saved_count; ++i) view->devices[view->count++] = saved[i];
    if (phase != BT_SCANNING) {
        for (size_t i = 0; i < nearby_count && view->count < BT_DEVICE_LIMIT; ++i) {
            bool duplicate = false;
            for (size_t j = 0; j < saved_count; ++j) duplicate |= same_addr(nearby[i].addr, saved[j].addr);
            if (!duplicate) view->devices[view->count++] = nearby[i];
        }
    }
    if (mutex) unlock();
}

void bt_manager_scan(void)
{
    if (!mutex) return;
    lock();
    if (idle()) {
        esp_timer_stop(reconnect_timer);
        nearby_count = 0;
        const bool was_scanning = scan_mode == SCAN_RECONNECT;
        scan_mode = SCAN_FOREGROUND;
        set_phase(BT_SCANNING);
        if (!was_scanning && esp_ble_gap_set_scan_params(&scan_params) != ESP_OK) finish_scan(false);
        else ESP_LOGI(TAG, "foreground scan started");
    }
    unlock();
}

void bt_manager_cancel_scan(void)
{
    if (!mutex) return;
    lock();
    if (scan_mode == SCAN_FOREGROUND) {
        scan_mode = SCAN_CANCELLING;
        if (scan_started) scan_stop_pending = esp_ble_gap_stop_scanning() == ESP_OK;
    }
    unlock();
}

void bt_manager_connect(const bt_device_t *device)
{
    if (!mutex) return;
    lock();
    if (idle() && (device->saved || saved_count < BT_DEVICE_LIMIT)) {
        begin_connection(device, false);
    }
    unlock();
}

void bt_manager_disconnect(void)
{
    if (!mutex) return;
    lock();
    if (phase == BT_CONNECTED && connection && esp_hidh_dev_close(connection) == ESP_OK) {
        set_reconnect_peer(NULL);
        set_phase(BT_DISCONNECTING);
        physical_keyboard_reset();
        bt_mouse_reset();
    }
    unlock();
}

void bt_manager_forget(const bt_device_t *device)
{
    if (!mutex) return;
    lock();
    if (idle() && device->saved) {
        selected = *device;
        set_phase(BT_FORGETTING);
        if (esp_ble_remove_bond_device(selected.addr) != ESP_OK) {
            set_phase(BT_FAILED);
            schedule_reconnect();
        }
    }
    unlock();
}
