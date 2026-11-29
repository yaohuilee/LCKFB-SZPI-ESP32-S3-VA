#include "face_tool.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "face_stability.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "human_face_detect.hpp"
#include "human_face_recognition.hpp"

namespace {
constexpr char tag[] = "FACE";
constexpr size_t frame_bytes = BOARD_WIDTH * BOARD_HEIGHT * sizeof(uint16_t);
constexpr float similarity_threshold = 0.5f; // Same threshold as the original ESP-DL recognizer.
constexpr float feature_scale = 32767.0f;

struct Job {
    unsigned session;
    face_mode_t mode;
    bool (*active)(unsigned);
    SemaphoreHandle_t finished;
};

bool running(const Job &job)
{
    return job.active(job.session);
}

void present(const Job &job, const uint8_t *pixels, const face_result_t &result,
             const face_feature_t *sample = nullptr)
{
    do {
        if (lvgl_port_lock(30)) {
            if (running(job)) face_ui_present(pixels, &result, sample);
            lvgl_port_unlock();
            return;
        }
    } while (running(job) && (result.capture_attempted || !pixels));
}

void report_error(const Job &job, face_status_t status)
{
    face_result_t result{};
    result.status = status;
    present(job, nullptr, result);
}

void analyze(const Job &job, const dl::image::img_t &image, const std::list<dl::detect::result_t> &faces,
             HumanFaceFeat &extractor, const face_library_t *library, face_result_t &result, face_feature_t &sample)
{
    if (faces.size() != 1) {
        result.status = faces.empty() ? FACE_NO_FACE : FACE_MULTIPLE;
        return;
    }

    const auto &face = faces.front();
    if (face.box.size() == 4) {
        for (size_t i = 0; i < 4; ++i) {
            result.box[i] = std::clamp(face.box[i], 0, (i % 2 ? BOARD_HEIGHT : BOARD_WIDTH) - 1);
        }
        result.has_box = result.box[0] < result.box[2] && result.box[1] < result.box[3];
    }
    result.status = library ? FACE_EMPTY_LIBRARY : FACE_ONE_FACE;
    if (!running(job) || (!result.capture_attempted && (!library || !library->count))) return;

    const auto *tensor = face.keypoint.size() == 10 ? extractor.run(image, face.keypoint) : nullptr;
    if (!tensor || !tensor->data || tensor->dtype != dl::DATA_TYPE_FLOAT ||
        tensor->size <= 0 || tensor->size > FACE_FEATURE_LIMIT) {
        result.status = FACE_MODEL_ERROR;
        return;
    }
    const auto *values = static_cast<const float *>(tensor->data);
    const int length = tensor->size;
    if (std::any_of(values, values + length, [](float value) { return !std::isfinite(value); })) {
        result.status = FACE_MODEL_ERROR;
        return;
    }

    if (result.capture_attempted) {
        sample.length = length;
        for (int i = 0; i < length; ++i) {
            sample.values[i] = std::lround(std::clamp(values[i], -1.0f, 1.0f) * feature_scale);
        }
        ESP_LOGI(tag, "sample captured dimensions=%d", length);
        return;
    }

    result.status = FACE_UNKNOWN;
    float best = similarity_threshold;
    for (const auto &record : library->records) {
        if (record.feature.length != length) continue;
        float score = 0;
        for (int i = 0; i < length; ++i) score += values[i] * record.feature.values[i];
        score /= feature_scale;
        if (score <= best) continue;
        best = score;
        result.status = FACE_MATCH;
        std::memcpy(result.match, record.name, sizeof(result.match));
    }
}

void run_session(const Job &job)
{
    if (!running(job)) return;
    const std::unique_ptr<uint16_t, decltype(&heap_caps_free)> input(
        static_cast<uint16_t *>(heap_caps_malloc(frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
    const bool enrolling = job.mode == FACE_ENROLL;
    const std::unique_ptr<face_library_t, decltype(&heap_caps_free)> library(
        enrolling ? nullptr : static_cast<face_library_t *>(heap_caps_malloc(
            sizeof(face_library_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)), heap_caps_free);
    if (!input || (!enrolling && !library)) {
        report_error(job, FACE_MODEL_ERROR);
        return;
    }
    if (!enrolling) {
        while (!lvgl_port_lock(30)) {
            if (!running(job)) return;
        }
        const bool still_running = running(job);
        const bool copied = still_running && face_ui_copy_library(library.get());
        lvgl_port_unlock();
        if (!still_running) return;
        if (!copied) {
            report_error(job, FACE_MODEL_ERROR);
            return;
        }
    }

    if (!running(job)) return;
    const esp_err_t started = board_camera_start();
    if (started != ESP_OK) {
        ESP_LOGW(tag, "camera start failed: %s", esp_err_to_name(started));
        report_error(job, FACE_CAMERA_ERROR);
        return;
    }

    {
        HumanFaceDetect detector;
        HumanFaceFeat extractor(HumanFaceFeat::MFN_S8_V1);
        dl::image::img_t image{};
        image.data = input.get();
        image.width = BOARD_WIDTH;
        image.height = BOARD_HEIGHT;
        image.pix_type = dl::image::DL_IMAGE_PIX_TYPE_RGB565LE;
        face_status_t last_status = FACE_WAITING;
        face_stability_t stability{};
        unsigned invalid_frames = 0;
        ESP_LOGI(tag, "start session=%u mode=%s", job.session, enrolling ? "enroll" : "recognize");
        while (running(job)) {
            camera_fb_t *frame = esp_camera_fb_get();
            if (!frame || frame->len != frame_bytes || frame->width != BOARD_WIDTH || frame->height != BOARD_HEIGHT) {
                if (frame) esp_camera_fb_return(frame);
                if (++invalid_frames == 3) {
                    report_error(job, FACE_CAMERA_ERROR);
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(30));
                continue;
            }
            invalid_frames = 0;
            if (!running(job)) {
                esp_camera_fb_return(frame);
                break;
            }

            bool capture = false;
            if (enrolling && lvgl_port_lock(20)) {
                if (running(job)) capture = face_ui_take_capture();
                lvgl_port_unlock();
            }
            const auto *raw = reinterpret_cast<const uint16_t *>(frame->buf);
            for (size_t i = 0; i < frame_bytes / sizeof(uint16_t); ++i) input.get()[i] = __builtin_bswap16(raw[i]);

            face_result_t result{};
            result.capture_attempted = capture;
            face_feature_t sample{};
            analyze(job, image, detector.run(image), extractor, library.get(), result, sample);
            if (!enrolling) {
                const char *transition = face_stability_apply(&stability, &result, esp_timer_get_time());
                if (transition) ESP_LOGI(tag, "stability session=%u %s", job.session, transition);
            }
            present(job, frame->buf, result, sample.length ? &sample : nullptr);
            esp_camera_fb_return(frame);
            if (result.status != last_status) {
                ESP_LOGI(tag, "session=%u state=%u", job.session, static_cast<unsigned>(result.status));
                last_status = result.status;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    board_camera_stop();
    ESP_LOGI(tag, "stop session=%u stack_free=%u", job.session,
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
}

void task(void *context)
{
    const auto &job = *static_cast<const Job *>(context);
    run_session(job);
    xSemaphoreGive(job.finished);
    vTaskSuspend(nullptr);
}
} // namespace

extern "C" void face_run_camera(unsigned session, face_mode_t mode, bool (*active)(unsigned))
{
    StaticSemaphore_t completion;
    Job job{session, mode, active, xSemaphoreCreateBinaryStatic(&completion)};
    TaskHandle_t worker;
    // Face inference needs a larger stack. Keep it out of the camera's contiguous DMA heap.
    // The UI owns NVS access on its existing internal stack.
    if (xTaskCreatePinnedToCoreWithCaps(task, "face_camera", 20 * 1024, &job, 4, &worker, xPortGetCoreID(),
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        report_error(job, FACE_MODEL_ERROR);
        return;
    }
    xSemaphoreTake(job.finished, portMAX_DELAY);
    vTaskDeleteWithCaps(worker);
}
