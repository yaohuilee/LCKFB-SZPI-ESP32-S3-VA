#include "level_ui.h"

#include <limits.h>
#include <math.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "board.h"

LV_FONT_DECLARE(ui_font);

enum {
    SAMPLE_MS = 40, STABLE_SAMPLES = 8, MISSED_LIMIT = 8,
    INSET = 8, GAUGE_SIZE = 184, BUBBLE_SIZE = 24, BUBBLE_TRAVEL = 73,
    READOUT_X = 200, READOUT_WIDTH = BOARD_WIDTH - READOUT_X - INSET,
    KEY_WIDTH = 104, KEY_HEIGHT = 38, KEY_Y = BOARD_HEIGHT - INSET - KEY_HEIGHT,
    UPRIGHT_ENTER_DEG = 60, UPRIGHT_LEAVE_DEG = 48, SWITCH_HOLD_US = 360000,
};

static const char *const TAG = "LEVEL";
static const float DEGREES = 57.2957795f;

static struct {
    lv_obj_t *flat, *upright, *bubble, *horizon, *angles[2], *roll_value, *side, *zero;
    lv_obj_t *flat_status, *upright_status;
    lv_timer_t *timer;
    float gravity[3], angle[2], offset[2];
    float roll, roll_zero, line_angle;
    int displayed[2], displayed_roll;
    int bubble_dx, bubble_dy;
    unsigned samples, steady, missed;
    int64_t next_log, switch_since;
    bool ready, flat_zeroed, upright_zeroed, centered, vertical, line_level;
} view;

static lv_obj_t *shape(lv_obj_t *parent, int width, int height, uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(obj, width, height);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    return obj;
}

static lv_obj_t *caption(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color, int x, int y)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_label_set_text(label, text);
    lv_obj_set_pos(label, x, y);
    return label;
}

static void set_static_text(lv_obj_t *label, const char *text)
{
    if (lv_label_get_text(label) != text) lv_label_set_text_static(label, text);
}

static void set_status(const char *status)
{
    set_static_text(view.vertical ? view.upright_status : view.flat_status, status);
}

static void show_angle(lv_obj_t *label, int *last, float angle)
{
    const int value = lroundf(angle * 10);
    if (*last == value) return;
    const unsigned magnitude = value < 0 ? -value : value;
    lv_label_set_text_fmt(label, "%c%u.%u", value < 0 ? '-' : '+', magnitude / 10, magnitude % 10);
    *last = value;
}

static float wrap_line_angle(float angle)
{
    if (angle >= 90.0f) return angle - 180.0f;
    if (angle < -90.0f) return angle + 180.0f;
    return angle;
}

static void draw_flat(bool stable)
{
    const float x = view.angle[0] - view.offset[0];
    const float y = view.angle[1] - view.offset[1];
    const float tilt = hypotf(x, y);
    const float scale = BUBBLE_TRAVEL / fmaxf(tilt, 15.0f);
    const int center = (GAUGE_SIZE - BUBBLE_SIZE) / 2;
    view.bubble_dx = lroundf(x * scale);
    view.bubble_dy = -lroundf(y * scale);
    lv_obj_set_pos(view.bubble, center + view.bubble_dx, center + view.bubble_dy);

    const bool centered = stable && tilt <= 0.5f;
    if (centered != view.centered) {
        view.centered = centered;
        lv_obj_set_style_bg_color(view.bubble, lv_color_hex(centered ? 0x9ef0aa : 0x6dd9ea), 0);
    }
    show_angle(view.angles[0], &view.displayed[0], x);
    show_angle(view.angles[1], &view.displayed[1], y);
}

static void draw_horizon(lv_event_t *event)
{
    lv_draw_ctx_t *draw = lv_event_get_draw_ctx(event);
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    const int cx = (bounds.x1 + bounds.x2) / 2;
    const int cy = (bounds.y1 + bounds.y2) / 2;
    const int width = (bounds.x2 - bounds.x1) / 2 - 10;
    const int height = (bounds.y2 - bounds.y1) / 2 - 10;

    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = lv_color_hex(0x69869a);
    line.width = 1;
    line.dash_width = 5;
    line.dash_gap = 5;
    const lv_point_t guide_left = {cx - width, cy}, guide_right = {cx + width, cy};
    lv_draw_line(draw, &line, &guide_left, &guide_right);
    if (!view.ready) return;

    // The true horizon is perpendicular to the screen-plane gravity vector.
    const float radians = view.line_angle / DEGREES;
    const float x = cosf(radians), y = sinf(radians);
    const float length = fminf(width / fmaxf(fabsf(x), 0.001f), height / fmaxf(fabsf(y), 0.001f));
    const int dx = lroundf(length * x), dy = lroundf(length * y);
    const lv_point_t left = {cx - dx, cy - dy}, right = {cx + dx, cy + dy};
    line.color = lv_color_hex(view.line_level ? 0x9ef0aa : 0x6dd9ea);
    line.width = 3;
    line.dash_width = 0;
    line.dash_gap = 0;
    line.round_start = line.round_end = 1;
    lv_draw_line(draw, &line, &left, &right);
}

static void draw_sample(void)
{
    const bool stable = view.steady >= STABLE_SAMPLES;
    const bool zeroed = view.vertical ? view.upright_zeroed : view.flat_zeroed;
    set_status(!stable ? "保持静止" : zeroed ? "已置零" : "测量中");
    if (!view.vertical) {
        draw_flat(stable);
        return;
    }
    view.line_angle = wrap_line_angle(view.roll - view.roll_zero);
    view.line_level = stable && fabsf(view.line_angle) <= 0.5f;
    show_angle(view.roll_value, &view.displayed_roll, view.line_angle);
    set_static_text(view.side, view.line_angle > 0.5f ? "右侧较高" :
        view.line_angle < -0.5f ? "左侧较高" : "");
    lv_obj_invalidate(view.horizon);
}

static void update_mode(float plane, bool accel_valid, int64_t now)
{
    const bool beyond = view.vertical ? plane <= UPRIGHT_LEAVE_DEG : plane >= UPRIGHT_ENTER_DEG;
    if (!accel_valid || !beyond) {
        view.switch_since = 0;
        return;
    }
    if (!view.switch_since) view.switch_since = now;
    if (now - view.switch_since < SWITCH_HOLD_US) return;

    view.vertical = !view.vertical;
    view.switch_since = 0;
    if (view.vertical) {
        lv_obj_add_flag(view.flat, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(view.upright, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(view.upright, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(view.flat, LV_OBJ_FLAG_HIDDEN);
    }
    ESP_LOGI(TAG, "mode=%s plane=%0.2f zeroed=%u", view.vertical ? "upright" : "flat", plane,
        (unsigned)(view.vertical ? view.upright_zeroed : view.flat_zeroed));
}

static void sample_timer(lv_timer_t *timer)
{
    (void)timer;
    board_imu_sample_t sample;
    const esp_err_t result = board_imu_read(&sample);
    if (result != ESP_OK) {
        view.steady = 0;
        view.switch_since = 0;
        if (++view.missed == MISSED_LIMIT) {
            view.ready = false;
            lv_obj_add_state(view.zero, LV_STATE_DISABLED);
            lv_obj_add_flag(view.bubble, LV_OBJ_FLAG_HIDDEN);
            for (unsigned axis = 0; axis < 2; ++axis) {
                view.displayed[axis] = INT_MIN;
                lv_label_set_text(view.angles[axis], "--");
            }
            view.displayed_roll = INT_MIN;
            lv_label_set_text(view.roll_value, "--");
            set_static_text(view.side, "");
            lv_obj_invalidate(view.horizon);
            set_status("传感器读数异常");
            ESP_LOGW(TAG, "sample unavailable: %s", esp_err_to_name(result));
        }
        return;
    }

    view.missed = 0;
    float accel_sq = 0, gyro_sq = 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const float accel = sample.accel[axis] / 8192.0f;
        const float gyro = sample.gyro[axis] / 64.0f;
        view.gravity[axis] = view.ready ? view.gravity[axis] + 0.25f * (accel - view.gravity[axis]) : accel;
        accel_sq += accel * accel;
        gyro_sq += gyro * gyro;
    }
    if (!view.ready) {
        view.ready = true;
        lv_obj_clear_flag(view.bubble, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_state(view.zero, LV_STATE_DISABLED);
    }
    const bool accel_valid = accel_sq > 0.85f * 0.85f && accel_sq < 1.15f * 1.15f;
    if (accel_valid && gyro_sq < 4.0f * 4.0f) {
        if (view.steady < STABLE_SAMPLES) ++view.steady;
    } else {
        view.steady = 0;
    }
    // QMI8658 +X points toward the landscape top and +Y toward the left.
    // Angles use screen right and up as positive; LVGL Y is inverted only for drawing.
    const float x = -view.gravity[1], y = view.gravity[0], z = view.gravity[2];
    view.angle[0] = DEGREES * atan2f(x, hypotf(y, z));
    view.angle[1] = DEGREES * atan2f(y, hypotf(x, z));
    view.roll = wrap_line_angle(DEGREES * atan2f(x, y));
    const float plane = DEGREES * atan2f(hypotf(x, y), fabsf(z));
    const int64_t now = esp_timer_get_time();
    update_mode(plane, accel_valid, now);
    ++view.samples;
    draw_sample();

    if (now >= view.next_log) {
        const unsigned stable = view.steady >= STABLE_SAMPLES;
        if (view.vertical) {
            ESP_LOGI(TAG, "sample=%u mode=upright plane=%.2f roll=%+.2f horizon=%+.2f stable=%u zeroed=%u",
                view.samples, plane, view.roll, view.line_angle, stable, (unsigned)view.upright_zeroed);
        } else {
            ESP_LOGI(TAG, "sample=%u mode=flat plane=%.2f tilt_x=%+.2f tilt_y=%+.2f bubble=%+d,%+d stable=%u zeroed=%u",
                view.samples, plane, view.angle[0] - view.offset[0], view.angle[1] - view.offset[1],
                view.bubble_dx, view.bubble_dy, stable, (unsigned)view.flat_zeroed);
        }
        view.next_log = now + 1000000;
    }
}

static void zero_clicked(lv_event_t *event)
{
    (void)event;
    if (!view.ready || view.steady < STABLE_SAMPLES || view.switch_since) {
        ESP_LOGI(TAG, "zero deferred mode=%s: hold still", view.vertical ? "upright" : "flat");
        return;
    }
    if (view.vertical) {
        view.roll_zero = view.roll;
        view.upright_zeroed = true;
        ESP_LOGI(TAG, "zero applied mode=upright reference_roll=%+.2f horizon=0.00", view.roll_zero);
    } else {
        view.offset[0] = view.angle[0];
        view.offset[1] = view.angle[1];
        view.flat_zeroed = true;
        ESP_LOGI(TAG, "zero applied mode=flat reference_x=%+.2f reference_y=%+.2f tilt_x=0.00 tilt_y=0.00",
            view.offset[0], view.offset[1]);
    }
    draw_sample();
}

static void close_view(lv_event_t *event)
{
    (void)event;
    if (!view.timer) return;
    lv_timer_del(view.timer);
    view.timer = NULL;
    const esp_err_t result = board_imu_stop();
    ESP_LOG_LEVEL(result == ESP_OK ? ESP_LOG_INFO : ESP_LOG_ERROR, TAG,
        "stop samples=%u sensor=%s", view.samples, result == ESP_OK ? "standby" : esp_err_to_name(result));
}

static lv_obj_t *level_key(lv_obj_t *body, int x, const char *text, uint32_t color, lv_event_cb_t callback)
{
    lv_obj_t *key = lv_btn_create(body);
    lv_obj_set_pos(key, x, KEY_Y);
    lv_obj_set_size(key, KEY_WIDTH, KEY_HEIGHT);
    lv_obj_set_style_bg_color(key, lv_color_hex(color), 0);
    lv_obj_set_style_bg_color(key, lv_color_hex(0x263b53), LV_STATE_DISABLED);
    lv_obj_set_style_radius(key, 9, 0);
    lv_obj_set_style_shadow_width(key, 0, 0);
    lv_obj_center(caption(key, text, &ui_font, 0xf5f8ff, 0, 0));
    lv_obj_add_event_cb(key, callback, LV_EVENT_CLICKED, NULL);
    return key;
}

static lv_obj_t *level_layer(lv_obj_t *parent)
{
    lv_obj_t *layer = shape(parent, BOARD_WIDTH, BOARD_HEIGHT, 0, 0);
    lv_obj_set_style_bg_opa(layer, LV_OPA_TRANSP, 0);
    return layer;
}

static void make_flat(void)
{
    lv_obj_t *gauge = shape(view.flat, GAUGE_SIZE, GAUGE_SIZE, 0x132e3c, LV_RADIUS_CIRCLE);
    lv_obj_set_pos(gauge, INSET, 4);
    lv_obj_set_style_outline_width(gauge, 2, 0);
    lv_obj_set_style_outline_color(gauge, lv_color_hex(0x4b7286), 0);
    lv_obj_center(shape(gauge, 152, 1, 0x446c7e, 0));
    lv_obj_center(shape(gauge, 1, 152, 0x446c7e, 0));
    lv_obj_t *target = shape(gauge, 32, 32, 0x132e3c, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(target, LV_OPA_TRANSP, 0);
    lv_obj_set_style_outline_width(target, 1, 0);
    lv_obj_set_style_outline_color(target, lv_color_hex(0x87a7b5), 0);
    lv_obj_center(target);
    view.bubble = shape(gauge, BUBBLE_SIZE, BUBBLE_SIZE, 0x6dd9ea, LV_RADIUS_CIRCLE);
    lv_obj_add_flag(view.bubble, LV_OBJ_FLAG_HIDDEN);

    static const char *const axes[] = {"横向 X (°)", "纵向 Y (°)"};
    for (unsigned axis = 0; axis < 2; ++axis) {
        lv_obj_t *readout = shape(view.flat, READOUT_WIDTH, 62, 0x172c40, 9);
        lv_obj_set_pos(readout, READOUT_X, INSET + (int)axis * 70);
        caption(readout, axes[axis], &ui_font, 0xa6c1d1, 8, 4);
        view.angles[axis] = caption(readout, "--", &lv_font_montserrat_32, 0xf5f8ff, 7, 24);
    }
    view.flat_status = caption(view.flat, "", &ui_font, 0xa6c1d1, READOUT_X + 3, 149);
    lv_obj_set_width(view.flat_status, READOUT_WIDTH - 3);
}

static void make_upright(void)
{
    lv_obj_align(caption(view.upright, "立式倾角 (°)", &ui_font, 0xa6c1d1, 0, 0),
        LV_ALIGN_TOP_MID, 0, 6);
    view.roll_value = caption(view.upright, "--", &lv_font_montserrat_32, 0xf5f8ff, 0, 0);
    lv_obj_align(view.roll_value, LV_ALIGN_TOP_MID, 0, 29);

    view.side = caption(view.upright, "", &ui_font, 0xa6c1d1, 220, 43);
    lv_obj_set_width(view.side, BOARD_WIDTH - 220 - INSET);
    lv_obj_set_style_text_align(view.side, LV_TEXT_ALIGN_RIGHT, 0);

    view.horizon = shape(view.upright, BOARD_WIDTH - 2 * INSET, 118, 0x132e3c, 10);
    lv_obj_set_pos(view.horizon, INSET, 69);
    lv_obj_add_event_cb(view.horizon, draw_horizon, LV_EVENT_DRAW_MAIN, NULL);

    view.upright_status = caption(view.upright, "", &ui_font, 0xa6c1d1, 0, 0);
    lv_obj_set_width(view.upright_status, BOARD_WIDTH - 2 * (INSET + KEY_WIDTH + 4));
    lv_obj_set_style_text_align(view.upright_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(view.upright_status, LV_ALIGN_TOP_MID, 0, KEY_Y + 3);
}

void level_ui_open(lv_obj_t *screen, lv_event_cb_t back)
{
    view = (typeof(view)){.displayed = {INT_MIN, INT_MIN}, .displayed_roll = INT_MIN};
    lv_obj_t *body = level_layer(screen);
    lv_obj_add_event_cb(body, close_view, LV_EVENT_DELETE, NULL);
    view.flat = level_layer(body);
    view.upright = level_layer(body);
    make_flat();
    make_upright();
    lv_obj_add_flag(view.upright, LV_OBJ_FLAG_HIDDEN);
    set_status("等待读数");

    level_key(body, INSET, "返回", 0x2d4d62, back);
    view.zero = level_key(body, BOARD_WIDTH - INSET - KEY_WIDTH, "重置", 0x176858, zero_clicked);
    lv_obj_add_state(view.zero, LV_STATE_DISABLED);

    const esp_err_t result = board_imu_start();
    if (result != ESP_OK) {
        set_status("传感器不可用");
        ESP_LOGE(TAG, "start failed sensor=QMI8658 error=%s", esp_err_to_name(result));
        return;
    }
    view.timer = lv_timer_create(sample_timer, SAMPLE_MS, NULL);
    if (!view.timer) {
        board_imu_stop();
        set_status("传感器不可用");
        ESP_LOGE(TAG, "start failed: sample timer unavailable");
        return;
    }
    ESP_LOGI(TAG, "start sensor=QMI8658 interval_ms=%u mode=flat upright_at=%u flat_at=%u hold_ms=%u",
        SAMPLE_MS, UPRIGHT_ENTER_DEG, UPRIGHT_LEAVE_DEG, SWITCH_HOLD_US / 1000);
}
