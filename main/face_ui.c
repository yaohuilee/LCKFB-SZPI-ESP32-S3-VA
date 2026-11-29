#include "face_tool.h"

#include <string.h>

#include "board.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "touch_keyboard.h"

LV_FONT_DECLARE(wifi_name_font);

enum { FRAME_BYTES = BOARD_WIDTH * BOARD_HEIGHT * 2 };
static const char *const TAG = "FACE_UI";

static struct {
    lv_obj_t *body, *image, *box, *status, *capture, *name;
    face_library_t *library;
    face_feature_t sample;
    uint8_t *pixels;
    face_mode_t mode;
    face_status_t status_code;
    bool capture_requested, capturing;
    int64_t feedback_until;
} view;

static lv_img_dsc_t image_desc = {
    .header = {.cf = LV_IMG_CF_TRUE_COLOR, .w = BOARD_WIDTH, .h = BOARD_HEIGHT},
    .data_size = FRAME_BYTES,
};

static lv_obj_t *surface(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_style_text_font(obj, &wifi_name_font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_label_set_text(obj, text);
    return obj;
}

static lv_obj_t *key(lv_obj_t *parent, int x, int y, int width, const char *text, uint32_t color,
    lv_event_cb_t callback)
{
    lv_obj_t *obj = lv_btn_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, width, 33);
    lv_obj_set_style_radius(obj, 8, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_opa(obj, LV_OPA_60, LV_STATE_DISABLED);
    lv_obj_center(label(obj, text, 0xf4f8ff));
    lv_obj_add_event_cb(obj, callback, LV_EVENT_CLICKED, NULL);
    return obj;
}

static void set_status(const char *text)
{
    if (strcmp(lv_label_get_text(view.status), text)) lv_label_set_text(view.status, text);
}

static void update_buttons(void)
{
    if (view.mode != FACE_ENROLL) return;
    if (view.status_code == FACE_ONE_FACE && !view.capturing && view.library &&
        view.library->count < FACE_LIBRARY_LIMIT) {
        lv_obj_clear_state(view.capture, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(view.capture, LV_STATE_DISABLED);
    }
    if (view.sample.length && !view.capturing) lv_obj_clear_state(view.name, LV_STATE_DISABLED);
    else lv_obj_add_state(view.name, LV_STATE_DISABLED);
}

static void capture_clicked(lv_event_t *event)
{
    (void)event;
    view.sample = (face_feature_t){0};
    view.capture_requested = view.capturing = true;
    view.feedback_until = 0;
    set_status("正在采集");
    update_buttons();
}

static const char *save_name(const char *text, void *context)
{
    (void)context;
    while (*text == ' ') ++text;
    size_t length = strlen(text);
    while (length && text[length - 1] == ' ') --length;
    if (!length) return "请输入名字";
    if (length >= FACE_NAME_BYTES) return "名字太长";
    char name[FACE_NAME_BYTES];
    memcpy(name, text, length);
    name[length] = 0;
    for (size_t i = 0; i < length; ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (c < 32 || c > 126) return "请使用英文或数字";
    }

    const esp_err_t err = face_store_save(view.library, name, &view.sample);
    if (err == ESP_ERR_INVALID_STATE) return "名字已存在";
    if (err == ESP_ERR_NOT_FOUND) return "人脸库已满";
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save failed: %s", esp_err_to_name(err));
        return "保存失败";
    }
    view.sample = (face_feature_t){0};
    view.feedback_until = esp_timer_get_time() + 2000000;
    set_status("已保存");
    update_buttons();
    ESP_LOGI(TAG, "sample saved count=%u", view.library->count);
    return NULL;
}

static void name_clicked(lv_event_t *event)
{
    (void)event;
    if (!view.sample.length) return;
    const touch_keyboard_config_t config = {
        .title = "输入名字", .hint = "最多 24 个英文字符", .title_font = &wifi_name_font,
        .message_font = &wifi_name_font, .max_length = FACE_NAME_BYTES - 1, .submit = save_name,
    };
    if (!touch_keyboard_open(view.body, &config)) set_status("键盘不可用");
}

static void close_view(lv_event_t *event)
{
    (void)event;
    if (view.pixels) lv_img_cache_invalidate_src(&image_desc);
    heap_caps_free(view.pixels);
    heap_caps_free(view.library);
    image_desc.data = NULL;
    memset(&view, 0, sizeof(view));
}

bool face_ui_open(lv_obj_t *screen, face_mode_t mode, lv_event_cb_t back)
{
    view.mode = mode;
    lv_obj_t *body = surface(screen, 0, 0, BOARD_WIDTH, BOARD_HEIGHT, 0x101b29);
    view.body = body;
    lv_obj_add_event_cb(body, close_view, LV_EVENT_DELETE, NULL);
    view.pixels = heap_caps_calloc(1, FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    view.library = heap_caps_calloc(1, sizeof(*view.library), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (view.pixels) {
        view.image = lv_img_create(body);
        image_desc.data = view.pixels;
        lv_img_set_src(view.image, &image_desc);
    }
    view.box = surface(body, 0, 0, 0, 0, 0);
    lv_obj_set_style_bg_opa(view.box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(view.box, 2, 0);
    lv_obj_add_flag(view.box, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *top = surface(body, 0, 0, BOARD_WIDTH, 41, 0x101b29);
    lv_obj_set_style_bg_opa(top, LV_OPA_80, 0);
    key(top, 6, 4, 60, "返回", 0x293d55, back);
    lv_obj_align(label(top, mode == FACE_ENROLL ? "采集人脸" : "人脸识别", 0xf3f7ff), LV_ALIGN_RIGHT_MID, -8, 0);

    const bool enrolling = mode == FACE_ENROLL;
    lv_obj_t *bottom = surface(body, 0, enrolling ? 163 : 192, BOARD_WIDTH, enrolling ? 77 : 48, 0x101b29);
    lv_obj_set_style_bg_opa(bottom, LV_OPA_80, 0);
    view.status = label(bottom, "正在打开相机", 0xf3f7ff);
    lv_obj_set_width(view.status, BOARD_WIDTH - 12);
    lv_label_set_long_mode(view.status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(view.status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(view.status, enrolling ? LV_ALIGN_TOP_MID : LV_ALIGN_CENTER, 0, enrolling ? 5 : 0);
    if (enrolling) {
        view.capture = key(bottom, 6, 37, 151, "采集", 0x17695c, capture_clicked);
        view.name = key(bottom, 163, 37, 151, "命名并保存", 0x293d55, name_clicked);
        update_buttons();
    }
    if (!view.pixels || !view.library) {
        set_status("内存不足");
        return false;
    }
    const esp_err_t err = face_store_load(view.library);
    if (err != ESP_OK) {
        set_status("人脸库读取失败");
        ESP_LOGW(TAG, "library load failed: %s", esp_err_to_name(err));
        return false;
    }
    ESP_LOGI(TAG, "open mode=%s saved=%u", enrolling ? "enroll" : "recognize", view.library->count);
    return true;
}

bool face_ui_copy_library(face_library_t *library)
{
    if (!view.library) return false;
    *library = *view.library;
    return true;
}

bool face_ui_take_capture(void)
{
    const bool requested = view.capture_requested;
    view.capture_requested = false;
    return requested;
}

void face_ui_present(const uint8_t *pixels, const face_result_t *result, const face_feature_t *sample)
{
    static const char *const statuses[] = {
        "正在打开相机", "请正对摄像头", "可以采集", "请保持一张脸", "请先采集人脸",
        "", "未识别", "相机不可用", "人脸模型不可用", "正在确认",
    };
    if (pixels && view.pixels) {
        memcpy(view.pixels, pixels, FRAME_BYTES);
        lv_obj_invalidate(view.image);
    }
    if (result->has_box) {
        lv_obj_set_pos(view.box, result->box[0], result->box[1]);
        lv_obj_set_size(view.box, result->box[2] - result->box[0] + 1, result->box[3] - result->box[1] + 1);
        lv_obj_set_style_border_color(view.box, lv_color_hex(result->status == FACE_MATCH ? 0x71efb8 : 0xf7c472), 0);
        lv_obj_clear_flag(view.box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(view.box, LV_OBJ_FLAG_HIDDEN);
    }

    view.status_code = result->status;
    if (result->capture_attempted) view.capturing = false;
    if (sample) view.sample = *sample;
    if (result->status == FACE_CAMERA_ERROR || result->status == FACE_MODEL_ERROR) {
        view.capturing = view.capture_requested = false;
        set_status(statuses[result->status]);
    } else if (view.capturing) {
        set_status("正在采集");
    } else if (view.sample.length) {
        set_status("已采集，请命名");
    } else if (esp_timer_get_time() >= view.feedback_until) {
        if (view.mode == FACE_ENROLL && view.library->count >= FACE_LIBRARY_LIMIT) set_status("人脸库已满");
        else set_status(result->status == FACE_MATCH ? result->match : statuses[result->status]);
    }
    update_buttons();
}
