#include "radio.h"

#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "esp_aac_dec.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "wifi_manager.h"

// Adapted from the BOILON JC-02 radio prototype. The related public implementation
// is main/radio.c at 9773dd3edb4088587b54766bff1994509874ac37 in boilon-jc02-speaker.
// See voice/LICENSE.jc02 for the project's MIT copyright and permission notice.
#define TAG "RADIO"

enum { BUFFER_COUNT = 2, SEGMENT_BYTES = 512 * 1024, PCM_BYTES = 16384 };

static const struct {
    const char *name;
    const char *base;
    const char *key_name;
} stations[] = {
    {"中国之声", "http://ngcdn001.cnr.cn/live/zgzs/", NULL},
    {"经济之声", "http://ngcdn002.cnr.cn/live/jjzs/", NULL},
    {"音乐之声", "http://ngcdn002.cnr.cn/live/yyzs/", NULL},
    {"经典音乐广播", "http://ngcdn002.cnr.cn/live/dszs/", "经典音乐"},
    {"文艺之声", "http://ngcdn002.cnr.cn/live/wyzs/", NULL},
    {"乡村之声", "http://ngcdn002.cnr.cn/live/xczs/", NULL},
};

typedef struct {
    unsigned buffer, session, station;
    size_t size;
    unsigned long sequence;
} segment_t;

static uint8_t *buffers[BUFFER_COUNT];
static uint8_t *pcm;
static QueueHandle_t free_buffers, ready_segments;
static SemaphoreHandle_t state_lock;
static TaskHandle_t fetch_task;
static atomic_uint active_session;
static unsigned generation, requested_station;
static atomic_uint stream_volume;
static radio_state_t state;

unsigned radio_station_count(void)
{
    return sizeof(stations) / sizeof(stations[0]);
}

const char *radio_station_name(unsigned station)
{
    return stations[station].name;
}

const char *radio_station_key_name(unsigned station)
{
    return stations[station].key_name ? stations[station].key_name : stations[station].name;
}

static bool active(unsigned session)
{
    return session && atomic_load(&active_session) == session;
}

static void set_state(unsigned session, radio_state_t next)
{
    xSemaphoreTake(state_lock, portMAX_DELAY);
    if (active(session)) {
        state = next;
        if (next == RADIO_OFFLINE || next == RADIO_FAILED) atomic_store(&active_session, 0);
    }
    xSemaphoreGive(state_lock);
}

static int fetch(const char *url, uint8_t *buffer, size_t capacity, unsigned session)
{
    const esp_http_client_config_t config = {.url = url, .timeout_ms = 2500, .buffer_size = 4096};
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return -1;
    int result = -1;
    if (active(session) && esp_http_client_open(client, 0) == ESP_OK && active(session)) {
        esp_http_client_fetch_headers(client);
        if (esp_http_client_get_status_code(client) == 200) {
            size_t used = 0;
            while (used < capacity && active(session)) {
                const size_t chunk = capacity - used < 4096 ? capacity - used : 4096;
                const int bytes = esp_http_client_read(client, (char *)buffer + used, chunk);
                if (bytes < 0) break;
                used += bytes;
                if (esp_http_client_is_complete_data_received(client)) {
                    if (used) result = (int)used;
                    break;
                }
                if (!bytes) break;
            }
        } else if (active(session)) {
            ESP_LOGW(TAG, "stream HTTP status=%d", esp_http_client_get_status_code(client));
        }
    }
    esp_http_client_cleanup(client);
    return result;
}

static bool playlist_range(char *playlist, unsigned long *first, unsigned long *last)
{
    *first = *last = 0;
    char *save = NULL;
    for (char *line = strtok_r(playlist, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        if (*line < '0' || *line > '9') continue;
        char *end;
        const unsigned long sequence = strtoul(line, &end, 10);
        if (strcmp(end, ".ts") || !sequence || sequence == ULONG_MAX) continue;
        if (!*first) *first = sequence;
        *last = sequence;
    }
    return *first && *last >= *first;
}

static void fetch_live(void *arg)
{
    (void)arg;
    char playlist[2048];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        xSemaphoreTake(state_lock, portMAX_DELAY);
        const unsigned session = atomic_load(&active_session);
        const unsigned station = requested_station;
        xSemaphoreGive(state_lock);
        char url[96];
        unsigned long next = 0;
        unsigned failures = 0;
        unsigned empty_polls = 0;
        while (active(session)) {
            if (!wifi_is_connected()) {
                set_state(session, RADIO_OFFLINE);
                break;
            }
            snprintf(url, sizeof(url), "%sindex.m3u8", stations[station].base);
            const int size = fetch(url, (uint8_t *)playlist, sizeof(playlist) - 1, session);
            if (!active(session)) break;
            unsigned long first, last;
            if (size > 0) playlist[size] = '\0';
            bool failed = size <= 0 || !playlist_range(playlist, &first, &last);
            bool queued = false;
            if (!failed) {
                if (next < first || next > last + 1) next = last > first ? last - 1 : first;
                while (next <= last && active(session)) {
                    unsigned slot;
                    if (xQueueReceive(free_buffers, &slot, pdMS_TO_TICKS(100)) != pdTRUE) continue;
                    snprintf(url, sizeof(url), "%s%lu.ts", stations[station].base, next);
                    const int bytes = fetch(url, buffers[slot], SEGMENT_BYTES, session);
                    if (bytes <= 0 || !active(session)) {
                        xQueueSend(free_buffers, &slot, 0);
                        failed = true;
                        break;
                    }
                    const segment_t segment = {
                        .buffer = slot, .session = session, .station = station, .size = bytes, .sequence = next++,
                    };
                    xQueueSend(ready_segments, &segment, 0);
                    queued = true;
                }
            }
            failures = failed ? failures + 1 : 0;
            empty_polls = queued ? 0 : empty_polls + 1;
            if (failures >= 4 || empty_polls >= 35) {
                ESP_LOGW(TAG, "stream unavailable station=%u session=%u", station, session);
                set_state(session, RADIO_FAILED);
                break;
            }
            ulTaskNotifyTake(pdFALSE, pdMS_TO_TICKS(750));
            if (active(session)) continue;

            // A stop followed by a new play may have woken this retry delay.
            if (atomic_load(&active_session)) xTaskNotifyGive(xTaskGetCurrentTaskHandle());
        }
    }
}

static void close_output(bool *opened, unsigned session)
{
    if (!*opened) return;
    const esp_err_t result = audio_output_end();
    if (result != ESP_OK) ESP_LOGW(TAG, "speaker disable error=%s", esp_err_to_name(result));
    *opened = false;
    ESP_LOGI(TAG, "playback stopped session=%u", session);
}

static bool decode_segment(const segment_t *segment, bool *opened, unsigned *applied_volume)
{
    esp_audio_simple_dec_cfg_t config = {.dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_TS};
    esp_audio_simple_dec_handle_t decoder = NULL;
    if (esp_audio_simple_dec_open(&config, &decoder) != ESP_AUDIO_ERR_OK) return false;

    esp_audio_simple_dec_raw_t input = {.buffer = buffers[segment->buffer], .len = segment->size, .eos = true};
    size_t played = 0;
    bool valid = true;
    while (input.len && active(segment->session)) {
        esp_audio_simple_dec_out_t out = {.buffer = pcm, .len = PCM_BYTES};
        const esp_audio_err_t result = esp_audio_simple_dec_process(decoder, &input, &out);
        if (result != ESP_AUDIO_ERR_OK || input.consumed > input.len ||
            (!input.consumed && !out.decoded_size)) {
            ESP_LOGW(TAG, "TS #%lu decode error=%d", segment->sequence, result);
            valid = false;
            break;
        }
        if (out.decoded_size && active(segment->session)) {
            if (!played) {
                esp_audio_simple_dec_info_t info = {0};
                if (esp_audio_simple_dec_get_info(decoder, &info) != ESP_AUDIO_ERR_OK ||
                    info.sample_rate != AUDIO_SAMPLE_RATE || info.channel != 2 || info.bits_per_sample != 16) {
                    ESP_LOGW(TAG, "unsupported TS audio rate=%" PRIu32 " channels=%u bits=%u",
                        info.sample_rate, info.channel, info.bits_per_sample);
                    valid = false;
                    break;
                }
                if (!*opened) {
                    const unsigned volume = atomic_load(&stream_volume);
                    if (!active(segment->session)) break;
                    const esp_err_t err = audio_output_begin(volume);
                    if (err != ESP_OK) {
                        ESP_LOGE(TAG, "speaker start failed: %s", esp_err_to_name(err));
                        valid = false;
                        break;
                    }
                    *opened = true;
                    *applied_volume = volume;
                    ESP_LOGI(TAG, "speaker session=%u volume=%u", segment->session, volume);
                }
            }
            if (!active(segment->session)) break;
            const unsigned volume = atomic_load(&stream_volume);
            if (volume != *applied_volume) {
                if (audio_output_set_volume(volume) != ESP_OK) {
                    valid = false;
                    break;
                }
                *applied_volume = volume;
            }
            if (audio_output_write(out.buffer, out.decoded_size) != ESP_OK) {
                ESP_LOGW(TAG, "speaker write failed");
                valid = false;
                break;
            }
            if (!played) {
                set_state(segment->session, RADIO_PLAYING);
                ESP_LOGI(TAG, "playing station=%u session=%u TS #%lu, %d Hz stereo AAC",
                    segment->station, segment->session, segment->sequence, AUDIO_SAMPLE_RATE);
            }
            played += out.decoded_size;
        }
        input.buffer += input.consumed;
        input.len -= input.consumed;
    }
    esp_audio_simple_dec_close(decoder);
    return valid && played > 0;
}

static void play_live(void *arg)
{
    (void)arg;
    bool opened = false;
    unsigned playing = 0, applied_volume = 0, idle_polls = 0;
    for (;;) {
        if (opened && !active(playing)) close_output(&opened, playing);
        segment_t segment;
        const TickType_t wait = opened ? pdMS_TO_TICKS(100) : portMAX_DELAY;
        if (xQueueReceive(ready_segments, &segment, wait) != pdTRUE) {
            if (opened && ++idle_polls == 4) set_state(playing, RADIO_BUFFERING);
            continue;
        }
        idle_polls = 0;
        if (opened && playing != segment.session) close_output(&opened, playing);
        if (active(segment.session)) {
            playing = segment.session;
            if (!decode_segment(&segment, &opened, &applied_volume) && active(playing)) {
                set_state(playing, RADIO_FAILED);
            }
        }
        xQueueSend(free_buffers, &segment.buffer, 0);
    }
}

void radio_init(void)
{
    state_lock = xSemaphoreCreateMutex();
    if (!state_lock) return;
    if (esp_aac_dec_register() != ESP_AUDIO_ERR_OK || esp_ts_dec_register() != ESP_AUDIO_ERR_OK) {
        state = RADIO_FAILED;
        return;
    }
    free_buffers = xQueueCreate(BUFFER_COUNT, sizeof(unsigned));
    ready_segments = xQueueCreate(BUFFER_COUNT, sizeof(segment_t));
    for (unsigned i = 0; i < BUFFER_COUNT; ++i) buffers[i] = heap_caps_malloc(SEGMENT_BYTES, MALLOC_CAP_SPIRAM);
    pcm = heap_caps_malloc(PCM_BYTES, MALLOC_CAP_SPIRAM);
    TaskHandle_t player = NULL;
    if (!free_buffers || !ready_segments || !buffers[0] || !buffers[1] || !pcm ||
        xTaskCreateWithCaps(play_live, "radio_pcm", 7168, NULL, 4, &player, MALLOC_CAP_SPIRAM) != pdPASS ||
        xTaskCreateWithCaps(fetch_live, "radio_hls", 9216, NULL, 4, &fetch_task, MALLOC_CAP_SPIRAM) != pdPASS) {
        if (player) vTaskDeleteWithCaps(player);
        if (free_buffers) vQueueDelete(free_buffers);
        if (ready_segments) vQueueDelete(ready_segments);
        for (unsigned i = 0; i < BUFFER_COUNT; ++i) free(buffers[i]);
        free(pcm);
        state = RADIO_FAILED;
        return;
    }
    for (unsigned i = 0; i < BUFFER_COUNT; ++i) xQueueSend(free_buffers, &i, 0);
}

void radio_start(unsigned station, unsigned volume)
{
    if (!state_lock || !fetch_task || station >= radio_station_count()) return;
    const bool connected = wifi_is_connected();
    xSemaphoreTake(state_lock, portMAX_DELAY);
    const unsigned previous = atomic_load(&active_session);
    if (!previous || station != requested_station) {
        if (connected) {
            if (++generation == 0) ++generation;
            radio_set_volume(volume);
            requested_station = station;
            state = RADIO_BUFFERING;
            atomic_store(&active_session, generation);
            xTaskNotifyGive(fetch_task);
            ESP_LOGI(TAG, "play requested station=%u session=%u previous=%u", station, generation, previous);
        } else {
            state = RADIO_OFFLINE;
            atomic_store(&active_session, 0);
        }
    }
    xSemaphoreGive(state_lock);
}

void radio_stop(void)
{
    if (!state_lock || !fetch_task) return;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    const unsigned session = atomic_exchange(&active_session, 0);
    state = RADIO_IDLE;
    if (session) {
        xTaskNotifyGive(fetch_task);
        ESP_LOGI(TAG, "stop requested session=%u", session);
    }
    xSemaphoreGive(state_lock);
}

void radio_set_volume(unsigned volume)
{
    atomic_store(&stream_volume, volume);
}

radio_state_t radio_state(void)
{
    if (!state_lock) return RADIO_FAILED;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    const radio_state_t snapshot = state;
    xSemaphoreGive(state_lock);
    return snapshot;
}

