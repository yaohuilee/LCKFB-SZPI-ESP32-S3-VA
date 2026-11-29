#include "wifi_manager.h"
#include "esp_sntp.h"

#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "nvs.h"

static const char *const TAG = "WIFI_UI";
enum { GOT_IP = BIT0, LOST_LINK = BIT1, SCAN_DONE = BIT2, SCAN_CANCEL = BIT3, SCAN_MAX = 64, STORE_VERSION = 1 };
typedef enum { REQUEST_SCAN, REQUEST_JOIN, REQUEST_FORGET } request_type_t;
typedef struct {
    request_type_t type;
    net_ap_t ap;
    char password[WIFI_PASS_BYTES];
    bool use_saved;
    uint32_t scan_generation;
} request_t;
typedef struct { char name[WIFI_NAME_BYTES]; char password[WIFI_PASS_BYTES]; uint8_t security; } profile_t;
typedef struct { uint8_t version, count; profile_t items[WIFI_SAVED_MAX]; } profile_store_t;

static profile_store_t profiles = {.version = STORE_VERSION};
static net_snapshot_t state;
static QueueHandle_t requests;
static SemaphoreHandle_t mutex;
static EventGroupHandle_t events;
static nvs_handle_t profile_nvs;
static bool available;
static wifi_ap_record_t *radio_results;
static unsigned radio_count;
static uint32_t scan_generation = 1;
static bool foreground_scan_active;

static void wipe(void *memory, size_t size)
{
    volatile uint8_t *p = memory;
    while (size--) *p++ = 0;
}

static bool same_profile(const profile_t *profile, const net_ap_t *ap)
{
    return profile->security == ap->security && strcmp(profile->name, ap->name) == 0;
}

static int profile_index(const net_ap_t *ap)
{
    for (int i = 0; i < profiles.count; ++i) {
        if (same_profile(&profiles.items[i], ap)) return i;
    }
    return -1;
}

static void publish(net_stage_t stage, net_error_t error)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    state.stage = stage;
    state.error = error;
    ++state.revision;
    xSemaphoreGive(mutex);
}

static void publish_profiles(void)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    state.saved_count = profiles.count;
    for (unsigned i = 0; i < profiles.count; ++i) {
        state.saved[i] = (net_ap_t){.security = profiles.items[i].security};
        memcpy(state.saved[i].name, profiles.items[i].name, WIFI_NAME_BYTES);
    }
    ++state.list_revision;
    ++state.revision;
    xSemaphoreGive(mutex);
}

static bool commit_profiles(const profile_store_t *updated)
{
    if (memcmp(updated, &profiles, sizeof(profiles)) == 0) return true;
    esp_err_t err = profile_nvs ? nvs_set_blob(profile_nvs, "profiles", updated, sizeof(*updated))
        : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) err = nvs_commit(profile_nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "profile save failed: %s", esp_err_to_name(err));
        return false;
    }
    profiles = *updated;
    publish_profiles();
    ESP_LOGI(TAG, "profiles saved count=%u", profiles.count);
    return true;
}

static void load_profiles(void)
{
    if (nvs_open("pocket_wifi", NVS_READWRITE, &profile_nvs) != ESP_OK) return;
    profile_store_t stored;
    size_t len = sizeof(stored);
    if (nvs_get_blob(profile_nvs, "profiles", &stored, &len) == ESP_OK &&
        len == sizeof(stored) && stored.version == STORE_VERSION && stored.count <= WIFI_SAVED_MAX) {
        bool valid = true;
        for (unsigned i = 0; i < stored.count; ++i) {
            const profile_t *p = &stored.items[i];
            if (!p->name[0] || p->name[WIFI_NAME_BYTES - 1] || p->password[WIFI_PASS_BYTES - 1] ||
                p->security > NET_PERSONAL) {
                valid = false;
                break;
            }
        }
        if (valid) profiles = stored;
    }
    wipe(&stored, sizeof(stored));
    publish_profiles();
    ESP_LOGI(TAG, "profiles loaded count=%u", profiles.count);
}

static atomic_uchar disconnect_reason;

static void clock_synchronized(struct timeval *now)
{
    (void)now;
    ESP_LOGI(TAG, "network clock synchronized");
}

static void network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        if (!esp_sntp_enabled()) {
            esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
            esp_sntp_setservername(0, "ntp.aliyun.com");
            esp_sntp_set_time_sync_notification_cb(clock_synchronized);
            esp_sntp_init();
        }
        xEventGroupSetBits(events, GOT_IP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        atomic_store(&disconnect_reason, ((wifi_event_sta_disconnected_t *)data)->reason);
        xEventGroupSetBits(events, LOST_LINK);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        xEventGroupSetBits(events, SCAN_DONE);
    }
}

static esp_err_t radio_init(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK) return err;
    if (!esp_netif_create_default_wifi_sta()) return ESP_ERR_NO_MEM;
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    config.nvs_enable = false;
    if ((err = esp_wifi_init(&config)) != ESP_OK) return err;
    if ((err = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK) return err;
    if ((err = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, network_event, NULL)) != ESP_OK) return err;
    if ((err = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, network_event, NULL)) != ESP_OK) return err;
    if ((err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, network_event, NULL)) != ESP_OK) return err;
    if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return err;
    return esp_wifi_start();
}

static net_security_t classify(wifi_auth_mode_t auth)
{
    switch (auth) {
    case WIFI_AUTH_OPEN: return NET_OPEN;
    case WIFI_AUTH_WPA_PSK:
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:
    case WIFI_AUTH_WPA3_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return NET_PERSONAL;
    default: return NET_UNSUPPORTED;
    }
}

static net_ap_t as_network(const wifi_ap_record_t *record)
{
    net_ap_t ap = {.rssi = record->rssi, .security = classify(record->authmode)};
    memcpy(ap.name, record->ssid, WIFI_NAME_BYTES - 1);
    memcpy(ap.bssid, record->bssid, sizeof(ap.bssid));
    return ap;
}

static bool is_online(void)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool online = state.connected;
    xSemaphoreGive(mutex);
    return online;
}

bool wifi_is_connected(void)
{
    return mutex && is_online();
}

bool wifi_signal_dbm(int *rssi)
{
    return wifi_is_connected() && esp_wifi_sta_get_rssi(rssi) == ESP_OK;
}

static void set_link(const net_ap_t *joined)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    state.connected = joined != NULL;
    if (joined) memcpy(state.joined, joined->name, WIFI_NAME_BYTES);
    else state.joined[0] = 0;
    ++state.revision;
    xSemaphoreGive(mutex);
}

// A generation of zero is the radio scan used by system Wi-Fi auto-join.
static bool scan_networks(uint32_t generation)
{
    const bool foreground = generation != 0;
    wifi_scan_config_t scan = {.scan_type = WIFI_SCAN_TYPE_ACTIVE};
    esp_err_t err;
    if (foreground) {
        xSemaphoreTake(mutex, portMAX_DELAY);
        if (generation != scan_generation) {
            xSemaphoreGive(mutex);
            return false;
        }
        xEventGroupClearBits(events, SCAN_DONE | SCAN_CANCEL);
        err = esp_wifi_scan_start(&scan, false);
        foreground_scan_active = err == ESP_OK;
        state.stage = NET_SCANNING;
        state.error = NET_NO_ERROR;
        ++state.revision;
        xSemaphoreGive(mutex);
        if (err == ESP_OK) {
            const EventBits_t result = xEventGroupWaitBits(events, SCAN_DONE | SCAN_CANCEL, pdTRUE, pdFALSE,
                pdMS_TO_TICKS(12000));
            if (!(result & SCAN_DONE)) {
                if (esp_wifi_scan_stop() == ESP_OK) {
                    xEventGroupWaitBits(events, SCAN_DONE, pdTRUE, pdTRUE, pdMS_TO_TICKS(500));
                }
                err = ESP_ERR_TIMEOUT;
            }
        }
    } else {
        publish(NET_SCANNING, NET_NO_ERROR);
        err = esp_wifi_scan_start(&scan, true);
    }

    xSemaphoreTake(mutex, portMAX_DELAY);
    if (foreground) foreground_scan_active = false;
    if (foreground && generation != scan_generation) {
        esp_wifi_clear_ap_list();
        state.stage = state.connected ? NET_ONLINE : NET_IDLE;
        state.error = NET_NO_ERROR;
        ++state.revision;
        xSemaphoreGive(mutex);
        ESP_LOGI(TAG, "foreground scan stopped on exit");
        return false;
    }
    uint16_t count = SCAN_MAX;
    if (err == ESP_OK) err = esp_wifi_scan_get_ap_records(&count, radio_results);
    if (err != ESP_OK) {
        radio_count = 0;
        esp_wifi_clear_ap_list();
        state.stage = NET_ERROR;
        state.error = NET_SCAN_ERROR;
        ++state.revision;
        xSemaphoreGive(mutex);
        ESP_LOGW(TAG, "scan failed: %s", esp_err_to_name(err));
        return false;
    }
    radio_count = count;
    state.nearby_count = 0;
    for (unsigned i = 0; i < count && state.nearby_count < WIFI_LIST_MAX; ++i) {
        const net_ap_t entry = as_network(&radio_results[i]);
        if (!entry.name[0]) continue;
        bool duplicate = false;
        for (unsigned j = 0; j < state.nearby_count; ++j) {
            const net_ap_t *listed = &state.nearby[j];
            if (listed->security == entry.security && strcmp(listed->name, entry.name) == 0) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) state.nearby[state.nearby_count++] = entry;
    }
    const unsigned visible = state.nearby_count;
    ++state.list_revision;
    ++state.revision;
    state.stage = state.connected ? NET_ONLINE : NET_IDLE;
    state.error = NET_NO_ERROR;
    xSemaphoreGive(mutex);
    ESP_LOGI(TAG, "scan complete radio=%u listed=%u", count, visible);
    return true;
}

static net_error_t connect_one(const net_ap_t *ap, const char *password)
{
    publish(NET_JOINING, NET_NO_ERROR);
    xEventGroupClearBits(events, GOT_IP | LOST_LINK);
    if (esp_wifi_disconnect() == ESP_OK && is_online()) {
        xEventGroupWaitBits(events, LOST_LINK, pdTRUE, pdFALSE, pdMS_TO_TICKS(600));
    }
    set_link(NULL);
    xEventGroupClearBits(events, GOT_IP | LOST_LINK);

    wifi_config_t config = {0};
    memcpy(config.sta.ssid, ap->name, strnlen(ap->name, sizeof(config.sta.ssid)));
    if (ap->security == NET_PERSONAL) {
        memcpy(config.sta.password, password, strnlen(password, sizeof(config.sta.password)));
    }
    if (memcmp(ap->bssid, (uint8_t[6]){0}, sizeof(ap->bssid)) != 0) {
        config.sta.bssid_set = true;
        memcpy(config.sta.bssid, ap->bssid, sizeof(ap->bssid));
    }
    config.sta.threshold.authmode = ap->security == NET_OPEN ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    config.sta.pmf_cfg.capable = true;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    wipe(&config, sizeof(config));
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "join start failed: %s", esp_err_to_name(err));
        return NET_JOIN_ERROR;
    }
    const EventBits_t bits = xEventGroupWaitBits(events, GOT_IP | LOST_LINK, pdTRUE, pdFALSE,
        pdMS_TO_TICKS(12000));
    if ((bits & GOT_IP) && !(bits & LOST_LINK)) {
        set_link(ap);
        ESP_LOGI(TAG, "connected; DHCP address acquired");
        return NET_NO_ERROR;
    }
    const uint8_t reason = atomic_load(&disconnect_reason);
    if (!(bits & LOST_LINK)) {
        if (esp_wifi_disconnect() == ESP_OK)
            xEventGroupWaitBits(events, LOST_LINK, pdTRUE, pdFALSE, pdMS_TO_TICKS(550));
        ESP_LOGW(TAG, "join timed out");
        return NET_DHCP_ERROR;
    }
    ESP_LOGW(TAG, "join disconnected reason=%u", reason);
    if (reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
        reason == WIFI_REASON_HANDSHAKE_TIMEOUT) return NET_AUTH_ERROR;
    return NET_JOIN_ERROR;
}

static bool remember_first(const net_ap_t *ap, const char *password)
{
    profile_store_t updated = profiles;
    const int index = profile_index(ap);
    const unsigned shift = index >= 0 ? (unsigned)index : updated.count++;
    if (shift > 0) memmove(updated.items + 1, updated.items, shift * sizeof(profile_t));
    updated.items[0] = (profile_t){.security = ap->security};
    memcpy(updated.items[0].name, ap->name, WIFI_NAME_BYTES);
    strncpy(updated.items[0].password, password, WIFI_PASS_BYTES - 1);
    const bool saved = commit_profiles(&updated);
    wipe(&updated, sizeof(updated));
    return saved;
}

static void manual_join(const request_t *request)
{
    const int index = profile_index(&request->ap);
    if (request->use_saved && index < 0) {
        publish(NET_ERROR, NET_JOIN_ERROR);
        return;
    }
    if (index < 0 && profiles.count == WIFI_SAVED_MAX) {
        publish(NET_ERROR, NET_PROFILES_FULL);
        return;
    }
    const char *password = request->use_saved ? profiles.items[index].password : request->password;
    net_error_t outcome = connect_one(&request->ap, password);
    if (outcome == NET_NO_ERROR && !remember_first(&request->ap, password)) outcome = NET_STORE_ERROR;
    publish(outcome == NET_NO_ERROR ? NET_ONLINE : NET_ERROR, outcome);
}

static void auto_join(void)
{
    if (!scan_networks(0)) return;
    // Cache candidates before the connection attempt changes the driver's scan state.
    for (unsigned i = 0; i < profiles.count; ++i) {
        for (unsigned j = 0; j < radio_count; ++j) {
            const net_ap_t ap = as_network(&radio_results[j]);
            if (!same_profile(&profiles.items[i], &ap)) continue;
            if (connect_one(&ap, profiles.items[i].password) == NET_NO_ERROR) {
                const bool saved = remember_first(&ap, profiles.items[i].password);
                publish(saved ? NET_ONLINE : NET_ERROR, saved ? NET_NO_ERROR : NET_STORE_ERROR);
                return;
            }
            break;
        }
        if (uxQueueMessagesWaiting(requests)) break;
    }
    publish(NET_IDLE, NET_NO_ERROR);
}

static void forget(const net_ap_t *ap)
{
    const int index = profile_index(ap);
    if (index < 0) return;
    profile_store_t updated = profiles;
    --updated.count;
    memmove(updated.items + index, updated.items + index + 1,
        (updated.count - (unsigned)index) * sizeof(profile_t));
    wipe(&updated.items[updated.count], sizeof(profile_t));
    const bool saved = commit_profiles(&updated);
    wipe(&updated, sizeof(updated));
    if (!saved) {
        publish(NET_ERROR, NET_STORE_ERROR);
        return;
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    const bool current = state.connected && strcmp(state.joined, ap->name) == 0;
    xSemaphoreGive(mutex);
    if (current) {
        esp_wifi_disconnect();
        set_link(NULL);
        publish(NET_IDLE, NET_NO_ERROR);
    }
}

static void worker(void *arg)
{
    (void)arg;
    load_profiles();
    radio_results = calloc(SCAN_MAX, sizeof(*radio_results));
    const esp_err_t ready = radio_results ? radio_init() : ESP_ERR_NO_MEM;
    if (ready != ESP_OK) {
        publish(NET_ERROR, NET_INIT_ERROR);
        ESP_LOGE(TAG, "radio init failed: %s", esp_err_to_name(ready));
        vTaskDelete(NULL);
        return;
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    available = true;
    xSemaphoreGive(mutex);
    ESP_LOGI(TAG, "station ready");
    int64_t retry_at = 0;
    for (;;) {
        if (xEventGroupGetBits(events) & LOST_LINK) {
            xEventGroupClearBits(events, LOST_LINK | GOT_IP);
            if (is_online()) {
                set_link(NULL);
                publish(NET_IDLE, NET_NO_ERROR);
                retry_at = 0;
            }
        }
        request_t request;
        if (xQueueReceive(requests, &request, pdMS_TO_TICKS(700)) == pdTRUE) {
            if (request.type == REQUEST_SCAN) scan_networks(request.scan_generation);
            if (request.type == REQUEST_JOIN) manual_join(&request);
            if (request.type == REQUEST_FORGET) forget(&request.ap);
            wipe(&request, sizeof(request));
            retry_at = esp_timer_get_time() + 20000000;
        } else if (profiles.count && !is_online() && esp_timer_get_time() >= retry_at) {
            auto_join();
            retry_at = esp_timer_get_time() + 20000000;
        }
    }
}

void wifi_manager_start(void)
{
    mutex = xSemaphoreCreateMutex();
    requests = xQueueCreate(3, sizeof(request_t));
    events = xEventGroupCreate();
    if (!mutex || !requests || !events) {
        state.stage = NET_ERROR;
        state.error = NET_INIT_ERROR;
        return;
    }
    if (xTaskCreate(worker, "wifi_manager", 6144, NULL, 3, NULL) != pdPASS)
        publish(NET_ERROR, NET_INIT_ERROR);
}

void wifi_snapshot(net_snapshot_t *out)
{
    if (mutex) xSemaphoreTake(mutex, portMAX_DELAY);
    *out = state;
    if (mutex) xSemaphoreGive(mutex);
}

static bool submit(request_t *request)
{
    if (!mutex || !requests) return false;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (request->type == REQUEST_SCAN) request->scan_generation = scan_generation;
    const bool queued = available && xQueueSend(requests, request, 0) == pdPASS;
    xSemaphoreGive(mutex);
    return queued;
}

bool wifi_request_scan(void)
{
    request_t request = {.type = REQUEST_SCAN};
    return submit(&request);
}

void wifi_cancel_scan(void)
{
    if (!mutex || !events) return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (++scan_generation == 0) scan_generation = 1;
    if (foreground_scan_active) xEventGroupSetBits(events, SCAN_CANCEL);
    xSemaphoreGive(mutex);
}

bool wifi_request_join(const net_ap_t *ap, const char *password, bool use_saved)
{
    if (ap->security == NET_UNSUPPORTED || strlen(password) >= WIFI_PASS_BYTES) return false;
    request_t request = {.type = REQUEST_JOIN, .ap = *ap, .use_saved = use_saved};
    strcpy(request.password, password);
    const bool queued = submit(&request);
    wipe(&request, sizeof(request));
    return queued;
}

bool wifi_request_forget(const net_ap_t *ap)
{
    request_t request = {.type = REQUEST_FORGET, .ap = *ap};
    return submit(&request);
}

