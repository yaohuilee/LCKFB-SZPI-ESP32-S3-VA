#include "reminders.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdatomic.h>

#include "audio.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "esp_tts.h"
#include "esp_tts_voice_template.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "network_time.h"
#include "nvs.h"

enum { RECORD_VERSION = 1, PRESET_COUNT = 5, PLAY_SPEED = 2, CHECK_MS = 500 };
enum { PREVIEW_IDLE, PREVIEW_QUEUED, PREVIEW_PLAYING, PREVIEW_DONE, PREVIEW_MUTED, PREVIEW_FAILED };
typedef struct {
    uint32_t version;
    reminder_t item;
} saved_reminder_t;

typedef struct {
    reminder_t item;
    unsigned slot;
    bool preview;
    int64_t expires_us;
} playback_t;

static const char *TAG = "REMINDER";
static const char *const phrases[PRESET_COUNT] = {
    "时间到了，请查看提醒", "该喝水了", "起来活动一下吧", "该休息了", "该出门了",
};
static reminder_t items[REMINDER_LIMIT];
static int64_t last_due[REMINDER_LIMIT];
static const void *voice_data;
static unsigned (*read_volume)(void);
static QueueHandle_t jobs;
static lv_timer_t *schedule_timer;
static bool storage_ready;
static atomic_int preview_state;

static bool get_clock(int64_t *minute, unsigned *local_minute)
{
    const time_t now = time(NULL);
    struct tm local;
    if (!network_time_local_at(now, &local)) return false;
    *minute = now / 60;
    *local_minute = local.tm_hour * 60 + local.tm_min;
    return true;
}

bool reminders_clock_ready(void)
{
    int64_t minute;
    unsigned local;
    return get_clock(&minute, &local);
}

bool reminders_available(void)
{
    return storage_ready && jobs && schedule_timer;
}

const char *reminders_phrase(unsigned index)
{
    return index < PRESET_COUNT ? phrases[index] : "自定义拼音";
}

unsigned reminders_phrase_count(void)
{
    return PRESET_COUNT + 1;
}

bool reminders_valid_pinyin(const char *text)
{
    if (!text || !*text || strlen(text) >= REMINDER_TEXT_BYTES) return false;
    while (*text) {
        unsigned count = 0;
        while (*text >= 'a' && *text <= 'z') {
            ++count;
            ++text;
        }
        if (!count || count > 6 || *text < '1' || *text > '5') return false;
        if (!*++text) return true;
        if (*text++ != ' ' || !*text) return false;
    }
    return false;
}

static bool valid_item(const reminder_t *item)
{
    return item->enabled <= 1 && item->mode < REMINDER_MODE_COUNT && item->phrase <= PRESET_COUNT &&
        item->start < DAY_MINUTES && item->end < DAY_MINUTES && item->step > 0 && item->step <= DAY_MINUTES &&
        (item->mode != REMINDER_INTERVAL || item->start != item->end) &&
        memchr(item->pinyin, 0, sizeof(item->pinyin)) &&
        (item->phrase < PRESET_COUNT || reminders_valid_pinyin(item->pinyin));
}

static void load_items(void)
{
    for (unsigned i = 0; i < REMINDER_LIMIT; ++i) {
        items[i] = (reminder_t){.mode = REMINDER_DAILY, .start = 480, .end = 1200, .step = 60};
    }
    nvs_handle_t nvs;
    const esp_err_t opened = nvs_open("pocket_remind", NVS_READONLY, &nvs);
    storage_ready = opened == ESP_OK || opened == ESP_ERR_NVS_NOT_FOUND;
    if (opened != ESP_OK) return;
    for (unsigned i = 0; i < REMINDER_LIMIT; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "item%u", i);
        saved_reminder_t record;
        size_t bytes = sizeof(record);
        const esp_err_t result = nvs_get_blob(nvs, key, &record, &bytes);
        if (result == ESP_ERR_NVS_NOT_FOUND) continue;
        if (result == ESP_OK && bytes == sizeof(record) && record.version == RECORD_VERSION &&
                valid_item(&record.item)) {
            items[i] = record.item;
        } else {
            ESP_LOGW(TAG, "cannot load slot=%u result=%s", i + 1, esp_err_to_name(result));
        }
    }
    nvs_close(nvs);
}

static esp_err_t write_item(unsigned slot, const reminder_t *item)
{
    nvs_handle_t nvs;
    esp_err_t result = nvs_open("pocket_remind", NVS_READWRITE, &nvs);
    if (result != ESP_OK) return result;
    char key[8];
    snprintf(key, sizeof(key), "item%u", slot);
    const saved_reminder_t record = {.version = RECORD_VERSION, .item = *item};
    result = nvs_set_blob(nvs, key, &record, sizeof(record));
    if (result == ESP_OK) result = nvs_commit(nvs);
    nvs_close(nvs);
    return result;
}

const reminder_t *reminders_get(unsigned slot)
{
    return &items[slot];
}

esp_err_t reminders_save(unsigned slot, const reminder_t *item)
{
    if (slot >= REMINDER_LIMIT || !valid_item(item)) return ESP_ERR_INVALID_ARG;
    if (!reminders_available()) return ESP_ERR_INVALID_STATE;
    reminder_t next = *item;
    int64_t minute = 0;
    unsigned local = 0;
    if (next.enabled && next.mode == REMINDER_ONCE) {
        if (!get_clock(&minute, &local)) return ESP_ERR_INVALID_STATE;
        if (!items[slot].enabled || items[slot].mode != REMINDER_ONCE || items[slot].start != next.start ||
                items[slot].once_minute <= minute) {
            next.once_minute = reminder_next_once(minute, local, next.start);
        }
    } else next.once_minute = 0;

    const esp_err_t result = write_item(slot, &next);
    if (result == ESP_OK) {
        items[slot] = next;
        ESP_LOGI(TAG, "saved slot=%u enabled=%u mode=%u start=%u end=%u step=%u",
            slot + 1, next.enabled, next.mode, next.start, next.end, next.step);
    }
    return result;
}

static esp_err_t play(const playback_t *job)
{
    const int64_t now = esp_timer_get_time();
    if (now >= job->expires_us) return ESP_ERR_TIMEOUT;
    unsigned volume = read_volume();
    if (!volume) return ESP_ERR_NOT_FINISHED;
    esp_tts_voice_t *voice = esp_tts_voice_set_init(&esp_tts_voice_template, (void *)voice_data);
    if (!voice) return ESP_ERR_NO_MEM;
    esp_tts_handle_t tts = esp_tts_create(voice);
    esp_err_t result = ESP_ERR_NO_MEM;
    if (tts) {
        const reminder_t *item = &job->item;
        const bool valid = item->phrase < PRESET_COUNT ? esp_tts_parse_chinese(tts, phrases[item->phrase]) :
            esp_tts_parse_pinyin(tts, item->pinyin);
        result = valid ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_ARG;
        bool deferred = false;
        while (valid && result == ESP_ERR_TIMEOUT && esp_timer_get_time() < job->expires_us) {
            volume = read_volume();
            result = volume ? audio_tts_begin(volume) : ESP_ERR_NOT_FINISHED;
            if (result == ESP_ERR_TIMEOUT) {
                if (!deferred) ESP_LOGI(TAG, "speaker busy slot=%u preview=%d", job->slot, job->preview);
                deferred = true;
                vTaskDelay(pdMS_TO_TICKS(200));
            }
        }
        if (result == ESP_OK) {
            if (job->preview) atomic_store(&preview_state, PREVIEW_PLAYING);
            ESP_LOGI(TAG, "play started slot=%u preview=%d volume=%u", job->slot, job->preview, volume);
            size_t total_samples = 0;
            while (result == ESP_OK) {
                int length = 0;
                const int16_t *pcm = esp_tts_stream_play(tts, &length, PLAY_SPEED);
                if (!length) break;
                if (length < 0 || !pcm || total_samples + length > 16000 * 30) {
                    result = ESP_ERR_INVALID_SIZE;
                    break;
                }
                total_samples += length;
                result = audio_output_write_mono(pcm, length);
            }
            if (result == ESP_OK) result = total_samples ? audio_tts_drain() : ESP_ERR_INVALID_SIZE;
            const esp_err_t closed = audio_output_end();
            if (result == ESP_OK) result = closed;
            ESP_LOGI(TAG, "stream finished slot=%u samples=%u result=%s", job->slot,
                (unsigned)total_samples, esp_err_to_name(result));
        }
        esp_tts_destroy(tts);
    }
    esp_tts_voice_set_free(voice);
    return result;
}

static void playback_worker(void *arg)
{
    (void)arg;
    playback_t job;
    for (;;) {
        if (xQueueReceive(jobs, &job, portMAX_DELAY) != pdTRUE) continue;
        const esp_err_t result = play(&job);
        if (job.preview) {
            atomic_store(&preview_state, result == ESP_OK ? PREVIEW_DONE :
                result == ESP_ERR_NOT_FINISHED ? PREVIEW_MUTED : PREVIEW_FAILED);
        }
        ESP_LOGI(TAG, "play result slot=%u preview=%d result=%s", job.slot, job.preview,
            result == ESP_ERR_NOT_FINISHED ? "muted" : esp_err_to_name(result));
    }
}

static esp_err_t enqueue(const reminder_t *item, unsigned slot, bool preview)
{
    if (!jobs) return ESP_ERR_INVALID_STATE;
    const playback_t job = {
        .item = *item, .slot = slot, .preview = preview,
        .expires_us = esp_timer_get_time() + (preview ? 5 : 90) * 1000000LL,
    };
    return xQueueSend(jobs, &job, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t reminders_preview(const reminder_t *item)
{
    if (item->phrase > PRESET_COUNT ||
            (item->phrase == PRESET_COUNT && !reminders_valid_pinyin(item->pinyin))) return ESP_ERR_INVALID_ARG;
    const int state = atomic_load(&preview_state);
    if (state == PREVIEW_QUEUED || state == PREVIEW_PLAYING) return ESP_ERR_TIMEOUT;
    atomic_store(&preview_state, PREVIEW_QUEUED);
    const esp_err_t result = enqueue(item, 0, true);
    if (result != ESP_OK) atomic_store(&preview_state, PREVIEW_FAILED);
    return result;
}

const char *reminders_preview_status(void)
{
    static const char *const statuses[] = {
        "", "等待播放", "正在播报", "试听完成", "系统音量为零", "试听失败或扬声器忙",
    };
    return statuses[atomic_load(&preview_state)];
}

static void check_schedule(lv_timer_t *timer)
{
    (void)timer;
    int64_t minute;
    unsigned local;
    if (!get_clock(&minute, &local)) return;
    for (unsigned i = 0; i < REMINDER_LIMIT; ++i) {
        reminder_t *item = &items[i];
        if (item->enabled && item->mode == REMINDER_ONCE && minute > item->once_minute) {
            item->enabled = false;
            const esp_err_t result = write_item(i, item);
            ESP_LOGI(TAG, "one-shot expired slot=%u storage=%s", i + 1, esp_err_to_name(result));
        }
        if (minute <= last_due[i] || !reminder_is_due(item, minute, local)) continue;
        if (enqueue(item, i + 1, false) != ESP_OK) continue;
        last_due[i] = minute;
        ESP_LOGI(TAG, "due slot=%u mode=%u time=%02u:%02u", i + 1, item->mode, local / 60, local % 60);
        if (item->mode == REMINDER_ONCE) {
            item->enabled = false;
            const esp_err_t result = write_item(i, item);
            if (result != ESP_OK) ESP_LOGW(TAG, "one-shot completion save failed: %s", esp_err_to_name(result));
        }
    }
}

void reminders_init(unsigned (*volume_provider)(void))
{
    load_items();
    read_volume = volume_provider;
    const esp_partition_t *partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY,
        "tts_voice");
    esp_partition_mmap_handle_t mapping;
    esp_err_t result = partition ? esp_partition_mmap(partition, 0, REMINDER_MODEL_BYTES, ESP_PARTITION_MMAP_DATA,
        &voice_data, &mapping) : ESP_ERR_NOT_FOUND;
    if (result == ESP_OK && memcmp(voice_data, "xiaole_20220719", sizeof("xiaole_20220719")) != 0) {
        esp_partition_munmap(mapping);
        voice_data = NULL;
        result = ESP_ERR_INVALID_RESPONSE;
    }
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Xiaole model unavailable: %s", esp_err_to_name(result));
        return;
    }
    jobs = xQueueCreate(REMINDER_LIMIT + 1, sizeof(playback_t));
    if (!jobs || xTaskCreateWithCaps(playback_worker, "reminder_tts", 10240, NULL, 4, NULL,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        if (jobs) vQueueDelete(jobs);
        jobs = NULL;
        esp_partition_munmap(mapping);
        voice_data = NULL;
        ESP_LOGE(TAG, "cannot start TTS worker");
        return;
    }
    schedule_timer = lv_timer_create(check_schedule, CHECK_MS, NULL);
    ESP_LOGI(TAG, "ready voice=xiaole size=%u scheduler=%d", REMINDER_MODEL_BYTES, schedule_timer != NULL);
}
