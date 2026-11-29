#include "network_time.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "lwip/apps/sntp.h"
#include "nvs.h"

ESP_EVENT_DEFINE_BASE(CLOCK_EVENT);
enum { REQUEST_SYNC, REQUEST_SOURCE, REQUEST_FALLBACK, WAIT_MS = 15000, RETRY_MS = 12000,
    REFRESH_MS = 55 * 60 * 1000, UTC_OFFSET_SECONDS = 8 * 3600 };
static const char *const TAG = "CLOCK";
static const char *const servers[] = {"ntp.aliyun.com", "ntp.tencent.com"};
static atomic_uint preferred, status, started_ms;
static atomic_bool online;
static bool initialized;
static nvs_handle_t storage;
static esp_timer_handle_t retry_timer;
static clock_source_t active_source;
static uint32_t attempt_ms;

static uint32_t monotonic_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void synchronized(struct timeval *time)
{
    (void)time;
    if (atomic_load(&online)) atomic_store(&status, CLOCK_SYNCED);
    ESP_LOGI(TAG, "network clock synchronized");
}

static void retry_due(void *arg)
{
    (void)arg;
    if (esp_event_post(CLOCK_EVENT, REQUEST_FALLBACK, NULL, 0, 0) != ESP_OK) {
        esp_timer_start_once(retry_timer, 1000000);
    }
}

static esp_err_t restart_on_tcpip(void *server)
{
    sntp_stop();
    if (server) {
        sntp_setservername(0, server);
        sntp_init();
    }
    return ESP_OK;
}

// All server configuration runs on the default event loop.
static void start_sync(clock_source_t source, bool fresh)
{
    if (!atomic_load(&online)) return;
    if (retry_timer && esp_timer_is_active(retry_timer)) esp_timer_stop(retry_timer);
    const char *host = servers[source];
    esp_err_t err = ESP_OK;
    if (!initialized) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(host);
        config.wait_for_sync = false;
        config.start = false;
        config.sync_cb = synchronized;
        err = esp_netif_sntp_init(&config);
        initialized = err == ESP_OK;
    }
    if (err == ESP_OK) {
        attempt_ms = monotonic_ms();
        active_source = source;
        if (fresh) atomic_store(&started_ms, attempt_ms);
        atomic_store(&status, CLOCK_SYNCING);
        err = esp_netif_tcpip_exec(restart_on_tcpip, (void *)host);
    }
    if (err != ESP_OK) {
        atomic_store(&status, CLOCK_ERROR);
        ESP_LOGW(TAG, "could not start SNTP: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "SNTP started server=%s reason=%s", host, fresh ? "sync" : "fallback");
    if (retry_timer) esp_timer_start_once(retry_timer, RETRY_MS * 1000);
}

static void on_request(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == REQUEST_FALLBACK) {
        if (!atomic_load(&online)) return;
        const uint32_t elapsed = monotonic_ms() - attempt_ms;
        const clock_status_t current = atomic_load(&status);
        if (current == CLOCK_SYNCING && elapsed >= RETRY_MS) {
            start_sync(1 - active_source, false);
        } else if (current == CLOCK_SYNCED) {
            if (elapsed >= REFRESH_MS) start_sync(network_time_source(), true);
            else if (!esp_timer_is_active(retry_timer)) esp_timer_start_once(retry_timer, (REFRESH_MS - elapsed) * 1000ULL);
        }
        return;
    }
    if (id == REQUEST_SOURCE) {
        const clock_source_t source = *(const clock_source_t *)data;
        if (source == network_time_source()) return;
        esp_err_t err = storage ? nvs_set_u8(storage, "primary", source) : ESP_ERR_INVALID_STATE;
        if (err == ESP_OK) err = nvs_commit(storage);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "could not save primary: %s", esp_err_to_name(err));
            atomic_store(&status, CLOCK_ERROR);
            return;
        }
        atomic_store(&preferred, source);
    }
    start_sync(network_time_source(), true);
}

void network_time_init(void)
{
    uint8_t saved = CLOCK_ALIYUN;
    if (nvs_open("pocket_clock", NVS_READWRITE, &storage) == ESP_OK &&
        nvs_get_u8(storage, "primary", &saved) == ESP_OK && saved <= CLOCK_TENCENT) atomic_store(&preferred, saved);
    const esp_err_t err = esp_event_handler_register(CLOCK_EVENT, ESP_EVENT_ANY_ID, on_request, NULL);
    if (err != ESP_OK) ESP_LOGW(TAG, "could not register time controls: %s", esp_err_to_name(err));
    const esp_timer_create_args_t retry = {.callback = retry_due, .name = "clock_retry"};
    if (err == ESP_OK && esp_timer_create(&retry, &retry_timer) != ESP_OK) ESP_LOGW(TAG, "could not create SNTP retry timer");
}

void network_time_link(bool connected)
{
    const bool previous = atomic_exchange(&online, connected);
    if (connected && !previous) start_sync(network_time_source(), true);
    if (!connected) {
        if (retry_timer && esp_timer_is_active(retry_timer)) esp_timer_stop(retry_timer);
        if (initialized && previous) esp_netif_tcpip_exec(restart_on_tcpip, NULL);
        atomic_store(&status, CLOCK_OFFLINE);
    }
}

bool network_time_select(clock_source_t source)
{
    return (source == CLOCK_ALIYUN || source == CLOCK_TENCENT) &&
        esp_event_post(CLOCK_EVENT, REQUEST_SOURCE, &source, sizeof(source), 0) == ESP_OK;
}

bool network_time_sync(void)
{
    return atomic_load(&online) && esp_event_post(CLOCK_EVENT, REQUEST_SYNC, NULL, 0, 0) == ESP_OK;
}

clock_source_t network_time_source(void)
{
    return atomic_load(&preferred);
}

const char *network_time_server(clock_source_t source)
{
    return servers[source];
}

clock_status_t network_time_status(void)
{
    const clock_status_t current = atomic_load(&status);
    if (current == CLOCK_SYNCING && monotonic_ms() - atomic_load(&started_ms) >= WAIT_MS) return CLOCK_WAITING;
    return current;
}

bool network_time_local_at(time_t now, struct tm *local)
{
    if (now < 1700000000) return false;
    now += UTC_OFFSET_SECONDS;
    return gmtime_r(&now, local) != NULL;
}

bool network_time_local(struct tm *local)
{
    return network_time_local_at(time(NULL), local);
}

void network_time_format(char *text, size_t size)
{
    struct tm local;
    if (!network_time_local(&local) || !strftime(text, size, "%H:%M", &local)) snprintf(text, size, "--:--");
}
