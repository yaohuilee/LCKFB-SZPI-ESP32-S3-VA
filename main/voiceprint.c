#include "voiceprint.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "nvs.h"
#include "touch_keyboard.h"
#include "ui_layout.h"
#include "voiceprint_features.h"

LV_FONT_DECLARE(wifi_name_font);

enum { NAME_BYTES = 25, LIBRARY_LIMIT = 4, RECORD_VERSION = 1, CALIBRATION_BLOCKS = 16 };
enum { IDLE, PREPARING, RECORDING, PROCESSING };
typedef enum { CAPTURE_OK, CAPTURE_QUIET, CAPTURE_LOUD, CAPTURE_FAILED, CAPTURE_CANCELLED } capture_status_t;

typedef struct {
    uint8_t version;
    char name[NAME_BYTES];
    voiceprint_feature_t samples[VOICEPRINT_SAMPLES];
} voiceprint_record_t;

typedef struct {
    capture_status_t status;
    voiceprint_feature_t feature;
} capture_result_t;

static const char *const TAG = "VOICEPRINT";
static const char nvs_namespace[] = "voiceprints";
static const char phrase[] = "你好，请听听我的声音";
static atomic_uint active_request;
static atomic_uint phase;
static unsigned next_request;
static capture_result_t capture_result; // Written by the worker before publishing IDLE.
static struct {
    lv_obj_t *screen, *status, *capture, *save, *progress;
    lv_timer_t *timer;
    voiceprint_record_t *records;
    voiceprint_record_t pending;
    unsigned count, samples, request, last_phase;
    bool enroll, ready;
} view;

_Static_assert((int)VOICEPRINT_RATE == (int)BOARD_AUDIO_VOICE_HZ, "Voiceprint PCM rate must match the codec");

static esp_err_t load_records(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(nvs_namespace, NVS_READONLY, &nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    for (unsigned i = 0; i < LIBRARY_LIMIT; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "slot%u", i);
        voiceprint_record_t *record = &view.records[i];
        size_t length = sizeof(*record);
        err = nvs_get_blob(nvs, key, record, &length);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
            continue;
        }
        if (err != ESP_OK) break;
        if (length != sizeof(*record) || record->version != RECORD_VERSION || !record->name[0] ||
            !memchr(record->name, 0, sizeof(record->name))) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        ++view.count;
    }
    nvs_close(nvs);
    return err;
}

static bool request_active(unsigned request)
{
    return atomic_load(&active_request) == request;
}

static void capture_worker(void *arg)
{
    const unsigned request = (unsigned)(uintptr_t)arg;
    capture_result.status = CAPTURE_FAILED;
    int16_t *pcm = heap_caps_malloc(VOICEPRINT_BLOCKS * VOICEPRINT_BLOCK * sizeof(*pcm),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_err_t err = pcm ? ESP_ERR_TIMEOUT : ESP_ERR_NO_MEM;
    for (unsigned attempt = 0; pcm && request_active(request) && attempt < 8; ++attempt) {
        err = audio_voice_begin();
        if (err != ESP_ERR_TIMEOUT) break;
    }
    unsigned speech_ms = 0;
    float peak = 0, noise = INFINITY;
    if (err == ESP_OK) {
        for (unsigned i = 0; request_active(request) && i < CALIBRATION_BLOCKS; ++i) {
            err = audio_voice_read(pcm, VOICEPRINT_BLOCK, false);
            if (err != ESP_OK) break;
            if (i >= CALIBRATION_BLOCKS / 2) noise = fminf(noise, voiceprint_block_level(pcm));
        }
        if (err == ESP_OK && request_active(request)) {
            atomic_store(&phase, RECORDING);
            ESP_LOGI(TAG, "recording request=%u duration_ms=%u noise=%.0f", request, VOICEPRINT_BLOCKS * 20, noise);
            for (unsigned i = 0; request_active(request) && i < VOICEPRINT_BLOCKS; ++i) {
                err = audio_voice_read(pcm + i * VOICEPRINT_BLOCK, VOICEPRINT_BLOCK, false);
                if (err != ESP_OK) break;
            }
        }
        audio_voice_end();
        if (err == ESP_OK && request_active(request)) {
            atomic_store(&phase, PROCESSING);
            switch (voiceprint_extract(pcm, noise, &capture_result.feature, &speech_ms, &peak)) {
            case VOICEPRINT_FEATURE_OK: capture_result.status = CAPTURE_OK; break;
            case VOICEPRINT_TOO_QUIET: capture_result.status = CAPTURE_QUIET; break;
            case VOICEPRINT_TOO_LOUD: capture_result.status = CAPTURE_LOUD; break;
            }
        }
    }
    heap_caps_free(pcm);
    if (!request_active(request)) capture_result.status = CAPTURE_CANCELLED;
    static const char *const results[] = {"ok", "quiet", "clipped", "error", "cancelled"};
    ESP_LOGI(TAG, "capture stopped request=%u result=%s speech_ms=%u peak=%.0f audio=%s",
        request, results[capture_result.status], speech_ms, peak, esp_err_to_name(err));
    atomic_store(&phase, IDLE);
    vTaskDeleteWithCaps(NULL);
}

static void set_status(const char *text, uint32_t color)
{
    lv_label_set_text(view.status, text);
    lv_obj_set_style_text_color(view.status, lv_color_hex(color), 0);
}

static void update_controls(void)
{
    const bool available = view.ready && !view.request &&
        (view.enroll ? view.samples < VOICEPRINT_SAMPLES && view.count < LIBRARY_LIMIT : view.count > 0);
    if (available) lv_obj_clear_state(view.capture, LV_STATE_DISABLED);
    else lv_obj_add_state(view.capture, LV_STATE_DISABLED);
    if (view.save) {
        if (!view.request && view.samples == VOICEPRINT_SAMPLES) lv_obj_clear_state(view.save, LV_STATE_DISABLED);
        else lv_obj_add_state(view.save, LV_STATE_DISABLED);
        lv_label_set_text_fmt(view.progress, "采集 %u/%u    已保存 %u/%u",
            view.samples, VOICEPRINT_SAMPLES, view.count, LIBRARY_LIMIT);
    }
}

static void capture_clicked(lv_event_t *event)
{
    (void)event;
    if (atomic_load(&phase) != IDLE) {
        set_status("麦克风正在关闭，请稍后重试", 0xf8bd78);
        return;
    }
    if (++next_request == 0) ++next_request;
    atomic_store(&active_request, next_request);
    atomic_store(&phase, PREPARING);
    view.request = next_request;
    view.last_phase = PREPARING;
    set_status("请稍等", 0xf5f8ff);
    update_controls();
    ESP_LOGI(TAG, "capture requested mode=%s request=%u", view.enroll ? "enroll" : "recognize", view.request);
    if (xTaskCreateWithCaps(capture_worker, "voiceprint", 10 * 1024, (void *)(uintptr_t)view.request, 4,
            NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        atomic_store(&active_request, 0);
        atomic_store(&phase, IDLE);
        view.request = 0;
        set_status("内存不足", 0xf8bd78);
        update_controls();
        ESP_LOGE(TAG, "capture task allocation failed");
    }
}

static void accept_sample(const voiceprint_feature_t *feature)
{
    float worst = 0;
    for (unsigned i = 0; i < view.samples; ++i) {
        worst = fmaxf(worst, voiceprint_distance(feature, &view.pending.samples[i]));
    }
    if (worst > VOICEPRINT_ENROLL_LIMIT) {
        set_status("样本差异较大，请用同一句话重试", 0xf8bd78);
        ESP_LOGI(TAG, "enroll sample rejected accepted=%u distance=%.2f limit=%u",
            view.samples, worst, VOICEPRINT_ENROLL_LIMIT);
        return;
    }
    view.pending.samples[view.samples++] = *feature;
    set_status(view.samples == VOICEPRINT_SAMPLES ? "采集完成，请命名保存" : "已采集，请再说一遍", 0x71efb8);
    ESP_LOGI(TAG, "enroll sample accepted step=%u/%u distance=%.2f", view.samples, VOICEPRINT_SAMPLES, worst);
}

static void recognize(const voiceprint_feature_t *feature)
{
    int winner = -1;
    float best = INFINITY, next = INFINITY, limit = 0;
    for (unsigned i = 0; i < LIBRARY_LIMIT; ++i) {
        const voiceprint_record_t *record = &view.records[i];
        if (!record->version) continue;
        float low = INFINITY, middle = INFINITY, spread = 0;
        for (unsigned j = 0; j < VOICEPRINT_SAMPLES; ++j) {
            const float distance = voiceprint_distance(feature, &record->samples[j]);
            middle = fminf(middle, fmaxf(low, distance));
            low = fminf(low, distance);
            const unsigned other = (j + 1) % VOICEPRINT_SAMPLES;
            spread = fmaxf(spread, voiceprint_distance(&record->samples[j], &record->samples[other]));
        }
        const float score = (low + middle) * 0.5f;
        if (score < best) {
            next = best;
            best = score;
            winner = i;
            limit = fminf(VOICEPRINT_MATCH_LIMIT, fmaxf(6.0f, spread * 1.20f + 0.75f));
        } else {
            next = fminf(next, score);
        }
    }
    const bool match = winner >= 0 && best <= limit && next - best >= 0.75f;
    set_status(match ? view.records[winner].name : "未识别", match ? 0x71efb8 : 0xf8bd78);
    ESP_LOGI(TAG, "recognize result=%s slot=%d distance=%.2f limit=%.2f runner_up=%.2f",
        match ? "match" : "unknown", match ? winner : -1, best, limit, next);
}

static void poll_capture(lv_timer_t *timer)
{
    (void)timer;
    if (!view.request) return;
    const unsigned state = atomic_load(&phase);
    if (state == view.last_phase) return;
    view.last_phase = state;
    if (state == RECORDING) set_status("正在录音，请说出屏幕上的话", 0x71efb8);
    if (state == PROCESSING) set_status("正在处理", 0xf5f8ff);
    if (state != IDLE) return;
    atomic_store(&active_request, 0);
    view.request = 0;
    switch (capture_result.status) {
    case CAPTURE_OK:
        if (view.enroll) accept_sample(&capture_result.feature);
        else recognize(&capture_result.feature);
        break;
    case CAPTURE_QUIET: set_status("声音太小或太短，请重试", 0xf8bd78); break;
    case CAPTURE_LOUD: set_status("声音太大，请稍远一点", 0xf8bd78); break;
    case CAPTURE_FAILED: set_status("麦克风不可用，请重试", 0xf8bd78); break;
    case CAPTURE_CANCELLED: break;
    }
    update_controls();
}

static const char *save_name(const char *text, void *context)
{
    (void)context;
    if (view.samples != VOICEPRINT_SAMPLES) return "请先完成采集";
    while (*text == ' ') ++text;
    size_t length = strlen(text);
    while (length && text[length - 1] == ' ') --length;
    if (!length) return "请输入名字";
    if (length >= NAME_BYTES) return "名字太长";
    char name[NAME_BYTES] = {0};
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = text[i];
        if (c < 32 || c > 126) return "请使用英文或数字";
        name[i] = c;
    }
    unsigned slot = LIBRARY_LIMIT;
    for (unsigned i = 0; i < LIBRARY_LIMIT; ++i) {
        if (!view.records[i].version && slot == LIBRARY_LIMIT) slot = i;
        if (view.records[i].version && !strcmp(name, view.records[i].name)) return "名字已存在";
    }
    if (slot == LIBRARY_LIMIT) return "声纹库已满";

    char key[8];
    snprintf(key, sizeof(key), "slot%u", slot);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(nvs_namespace, NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        view.pending.version = RECORD_VERSION;
        memcpy(view.pending.name, name, sizeof(name));
        err = nvs_set_blob(nvs, key, &view.pending, sizeof(view.pending));
        if (err == ESP_OK) err = nvs_commit(nvs);
        nvs_close(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save failed: %s", esp_err_to_name(err));
        return "保存失败";
    }
    view.records[slot] = view.pending;
    memset(&view.pending, 0, sizeof(view.pending));
    view.samples = 0;
    ++view.count;
    ESP_LOGI(TAG, "enroll saved slot=%u count=%u samples=%u", slot, view.count, VOICEPRINT_SAMPLES);
    set_status(view.count < LIBRARY_LIMIT ? "已保存" : "已保存，声纹库已满", 0x71efb8);
    update_controls();
    return NULL;
}

static void name_clicked(lv_event_t *event)
{
    (void)event;
    const touch_keyboard_config_t config = {
        .title = "输入名字", .hint = "最多 24 个英文字符", .title_font = &wifi_name_font,
        .message_font = &wifi_name_font, .max_length = NAME_BYTES - 1, .submit = save_name,
    };
    if (!touch_keyboard_open(view.screen, &config)) set_status("键盘不可用", 0xf8bd78);
}

static void close_view(lv_event_t *event)
{
    (void)event;
    if (view.request) atomic_store(&active_request, 0);
    ESP_LOGI(TAG, "close mode=%s pending_request=%u", view.enroll ? "enroll" : "recognize", view.request);
    if (view.timer) lv_timer_del(view.timer);
    heap_caps_free(view.records);
    memset(&view, 0, sizeof(view));
}

static lv_obj_t *centered_label(lv_obj_t *parent, const char *text, int y, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, UI_WORK_WIDTH);
    lv_obj_set_pos(label, 0, y);
    lv_obj_set_style_text_font(label, &wifi_name_font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *action(lv_obj_t *body, const char *text, int x, int width, lv_event_cb_t callback)
{
    lv_obj_t *button = lv_btn_create(body);
    lv_obj_set_pos(button, x, UI_WORK_HEIGHT - 47);
    lv_obj_set_size(button, width, 41);
    lv_obj_set_style_radius(button, 9, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17695c), 0);
    lv_obj_set_style_opa(button, LV_OPA_60, LV_STATE_DISABLED);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, NULL);
    lv_obj_t *label = lv_label_create(button);
    lv_obj_set_style_text_font(label, &wifi_name_font, 0);
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return button;
}

void voiceprint_ui_open(lv_obj_t *screen, bool enroll, lv_event_cb_t back)
{
    view.screen = screen;
    view.enroll = enroll;
    ui_page_chrome(screen, enroll ? "声纹录入" : "声纹识别", &wifi_name_font, back, NULL, NULL);
    lv_obj_t *body = ui_page_body(screen);
    lv_obj_add_event_cb(body, close_view, LV_EVENT_DELETE, NULL);
    centered_label(body, "看到录音提示后请说", 10, 0xaec4d9);
    centered_label(body, phrase, 36, 0xf5f8ff);
    view.status = centered_label(body, "", 72, 0xf5f8ff);
    view.progress = centered_label(body, "", 107, 0xaec4d9);
    if (enroll) {
        const int half = (UI_WORK_WIDTH - UI_CONTROL_GAP) / 2;
        view.capture = action(body, "开始录入", 0, half, capture_clicked);
        view.save = action(body, "命名并保存", half + UI_CONTROL_GAP, half, name_clicked);
    } else {
        const int width = 172;
        view.capture = action(body, "开始识别", (UI_WORK_WIDTH - width) / 2, width, capture_clicked);
    }
    view.records = heap_caps_calloc(LIBRARY_LIMIT, sizeof(*view.records), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    const esp_err_t err = view.records ? load_records() : ESP_ERR_NO_MEM;
    view.timer = err == ESP_OK ? lv_timer_create(poll_capture, 50, NULL) : NULL;
    view.ready = err == ESP_OK && view.timer;
    ESP_LOGI(TAG, "open mode=%s saved=%u ready=%d storage=%s", enroll ? "enroll" : "recognize",
        view.count, view.ready, esp_err_to_name(err));
    if (!view.ready) set_status(err != ESP_OK && view.records ? "声纹库读取失败" : "内存不足", 0xf8bd78);
    else if (!enroll && !view.count) set_status("未识别，请先录入声纹", 0xf8bd78);
    else if (enroll && view.count == LIBRARY_LIMIT) set_status("声纹库已满", 0xf8bd78);
    else set_status("准备就绪", 0xf5f8ff);
    update_controls();
}
