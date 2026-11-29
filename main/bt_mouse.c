#include "bt_mouse.h"

#include "board.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define TAG "BT_MOUSE"

enum {
    REPORT_CAPACITY = 4,
    SAMPLE_CAPACITY = 32,
    USAGE_MOUSE = 0x10002,
    USAGE_X = 0x10030,
    USAGE_Y = 0x10031,
    USAGE_WHEEL = 0x10038,
    WHEEL_STEP_PX = 26,
    USAGE_BUTTON_LEFT = 0x90001,
};

typedef struct {
    uint16_t bit;
    uint8_t width;
} field_t;

typedef struct {
    uint8_t map_index, report_id;
    field_t x, y, left, wheel;
} mouse_report_t;

typedef struct {
    uint32_t page, size, count, id;
} hid_globals_t;

typedef struct {
    uint32_t usages[16], min, max;
    size_t count;
} hid_locals_t;

typedef struct {
    lv_point_t point;
    int16_t wheel;
    bool left;
} pointer_sample_t;

// Layouts are used on the Bluetooth side. The samples cross to the LVGL task.
static mouse_report_t layouts[REPORT_CAPACITY];
static size_t layout_count;
static portMUX_TYPE pointer_lock = portMUX_INITIALIZER_UNLOCKED;
static pointer_sample_t samples[SAMPLE_CAPACITY];
static unsigned sample_head, sample_count;
static pointer_sample_t pending = {.point = {BOARD_WIDTH / 2, BOARD_HEIGHT / 2}};
static bool reset_pending, ignore_until_release;

static lv_indev_drv_t pointer_driver;
static lv_indev_t *pointer_input;
static lv_obj_t *cursor;
static pointer_sample_t rendered = {.point = {BOARD_WIDTH / 2, BOARD_HEIGHT / 2}};
static bool logged_move;
static uint32_t last_move_log, last_wheel_log;
static int last_wheel_direction;

static uint32_t usage_at(const hid_locals_t *local, size_t index)
{
    if (index < local->count) return local->usages[index];
    index -= local->count;
    if (local->min && local->max >= local->min && index <= local->max - local->min) {
        return local->min + index;
    }
    return local->count ? local->usages[local->count - 1] : 0;
}

static bool parse_mouse_map(mouse_report_t *layout, const uint8_t *map, size_t len)
{
    hid_globals_t global = {0}, stack[4];
    hid_locals_t local = {0};
    unsigned stack_depth = 0, depth = 0, mouse_depth = 0;
    uint32_t offset = 0;
    for (size_t i = 0; i < len;) {
        const uint8_t prefix = map[i++];
        if (prefix == 0xfe) {
            if (len - i < 2 || map[i] > len - i - 2) return false;
            i += 2 + map[i];
            continue;
        }
        const unsigned size = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (size > len - i) return false;
        uint32_t value = 0;
        for (unsigned j = 0; j < size; ++j) value |= (uint32_t)map[i++] << (j * 8);
        const unsigned type = (prefix >> 2) & 3;
        const unsigned tag = prefix >> 4;
        if (type == 1) {
            switch (tag) {
            case 0: global.page = value; break;
            case 7: global.size = value; break;
            case 8: global.id = value; break;
            case 9: global.count = value; break;
            case 10:
                if (stack_depth == sizeof(stack) / sizeof(stack[0])) return false;
                stack[stack_depth++] = global;
                break;
            case 11:
                if (!stack_depth) return false;
                global = stack[--stack_depth];
                break;
            default: break;
            }
        } else if (type == 2) {
            const uint32_t usage = size == 4 ? value : (global.page << 16) | value;
            if (tag == 0 && local.count < sizeof(local.usages) / sizeof(local.usages[0])) {
                local.usages[local.count++] = usage;
            } else if (tag == 1) {
                local.min = usage;
            } else if (tag == 2) {
                local.max = usage;
            }
        } else if (type == 0) {
            if (tag == 10) { // Collection
                ++depth;
                if (!mouse_depth && value == 1 && usage_at(&local, 0) == USAGE_MOUSE) mouse_depth = depth;
            } else if (tag == 12) { // End Collection
                if (!depth) return false;
                if (mouse_depth == depth) mouse_depth = 0;
                --depth;
            } else if (tag == 8 && global.id == layout->report_id) { // Input
                if (!global.size || global.count > (UINT16_MAX - offset) / global.size) return false;
                if (mouse_depth && (value & 3) == 2 && global.size <= 16) { // Data, Variable
                    for (uint32_t j = 0; j < global.count; ++j) {
                        const field_t field = {offset + j * global.size, global.size};
                        const uint32_t usage = usage_at(&local, j);
                        if ((value & 4) && usage == USAGE_X && !layout->x.width) layout->x = field;
                        if ((value & 4) && usage == USAGE_Y && !layout->y.width) layout->y = field;
                        if ((value & 4) && usage == USAGE_WHEEL && !layout->wheel.width) layout->wheel = field;
                        if (usage == USAGE_BUTTON_LEFT && !layout->left.width) layout->left = field;
                    }
                }
                offset += global.count * global.size;
            }
            local = (hid_locals_t){0};
        }
    }
    return (layout->x.width && layout->y.width && layout->left.width) || layout->wheel.width;
}

bool bt_mouse_add_report(uint8_t map_index, uint8_t report_id, const uint8_t *map, size_t len)
{
    mouse_report_t layout = {.map_index = map_index, .report_id = report_id};
    if (layout_count == REPORT_CAPACITY) return false;
    if (!parse_mouse_map(&layout, map, len)) {
        ESP_LOGW(TAG, "unsupported layout map=%u id=%u len=%u", map_index, report_id, (unsigned)len);
        ESP_LOG_BUFFER_HEX_LEVEL(TAG, map, len > 160 ? 160 : len, ESP_LOG_WARN);
        return false;
    }
    layouts[layout_count++] = layout;
    ESP_LOGI(TAG, "layout map=%u id=%u x=%u/%u y=%u/%u left=%u/%u wheel=%u/%u", map_index, report_id,
        layout.x.bit, layout.x.width, layout.y.bit, layout.y.width, layout.left.bit, layout.left.width,
        layout.wheel.bit, layout.wheel.width);
    return true;
}

static unsigned read_field(const uint8_t *data, field_t field)
{
    unsigned value = 0;
    for (unsigned i = 0; i < field.width; ++i) {
        const unsigned bit = field.bit + i;
        value |= ((data[bit / 8] >> (bit % 8)) & 1u) << i;
    }
    return value;
}

static int read_axis(const uint8_t *data, field_t field)
{
    if (!field.width) return 0;
    const unsigned value = read_field(data, field);
    const unsigned sign = 1u << (field.width - 1);
    return (value & sign) ? (int)value - (int)(sign * 2) : (int)value;
}

static int16_t clamp_axis(int value, int limit)
{
    if (value < 0) return 0;
    if (value >= limit) return limit - 1;
    return value;
}

static void push_pointer(int dx, int dy, int wheel, int button)
{
    portENTER_CRITICAL(&pointer_lock);
    bool left = button < 0 ? pending.left : button != 0;
    if (ignore_until_release) {
        if (button >= 0) ignore_until_release = left;
        left = false;
    }
    const pointer_sample_t next = {
        .point = {clamp_axis(pending.point.x + dx, BOARD_WIDTH), clamp_axis(pending.point.y + dy, BOARD_HEIGHT)},
        .wheel = wheel,
        .left = left,
    };
    if (next.point.x != pending.point.x || next.point.y != pending.point.y || left != pending.left || wheel) {
        pending = next;
        if (sample_count == SAMPLE_CAPACITY) {
            // Cancel a congested gesture without turning its release into a click.
            sample_head = sample_count = 0;
            reset_pending = true;
            ignore_until_release = left;
            pending.left = false;
            pending.wheel = 0;
        }
        samples[(sample_head + sample_count) % SAMPLE_CAPACITY] = pending;
        ++sample_count;
    }
    portEXIT_CRITICAL(&pointer_lock);
}

void bt_mouse_report(uint8_t map_index, uint16_t report_id, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < layout_count; ++i) {
        const mouse_report_t *layout = &layouts[i];
        if (layout->map_index != map_index || layout->report_id != report_id) continue;
        if (layout->x.bit + layout->x.width > len * 8 || layout->y.bit + layout->y.width > len * 8 ||
            layout->left.bit + layout->left.width > len * 8 || layout->wheel.bit + layout->wheel.width > len * 8) return;
        push_pointer(read_axis(data, layout->x), read_axis(data, layout->y), read_axis(data, layout->wheel),
            layout->left.width ? (int)(read_field(data, layout->left) != 0) : -1);
        return;
    }
}

void bt_mouse_reset(void)
{
    layout_count = 0;
    portENTER_CRITICAL(&pointer_lock);
    pending.left = false;
    pending.wheel = 0;
    sample_head = sample_count = 0;
    reset_pending = true;
    ignore_until_release = false;
    portEXIT_CRITICAL(&pointer_lock);
}

static void scroll_pointer(lv_disp_t *display, lv_point_t point, int wheel)
{
    lv_obj_t *obj = lv_indev_search_obj(lv_disp_get_layer_top(display), &point);
    if (!obj) obj = lv_indev_search_obj(lv_disp_get_scr_act(display), &point);
    int before = 0, after = 0;
    bool over_list = false;
    for (; obj; obj = lv_obj_get_parent(obj)) {
        if (lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLLABLE) &&
            !lv_obj_has_state(obj, LV_STATE_DISABLED) && (lv_obj_get_scroll_dir(obj) & LV_DIR_VER)) {
            if (lv_obj_get_scroll_top(obj) <= 0 && lv_obj_get_scroll_bottom(obj) <= 0) continue;
            before = lv_obj_get_scroll_y(obj);
            int step = wheel * WHEEL_STEP_PX;
            if (step > BOARD_HEIGHT) step = BOARD_HEIGHT;
            if (step < -BOARD_HEIGHT) step = -BOARD_HEIGHT;
            lv_obj_scroll_by_bounded(obj, 0, step, LV_ANIM_OFF);
            after = lv_obj_get_scroll_y(obj);
            over_list = true;
            break;
        }
        if (!lv_obj_has_flag(obj, LV_OBJ_FLAG_SCROLL_CHAIN_VER)) break;
    }

    const int direction = wheel > 0 ? 1 : -1;
    if (direction != last_wheel_direction || lv_tick_elaps(last_wheel_log) >= 250) {
        ESP_LOGI(TAG, "wheel delta=%d x=%d y=%d target=%s scroll_y=%d->%d", wheel,
            point.x, point.y, over_list ? "scrollable" : "none", before, after);
        last_wheel_direction = direction;
        last_wheel_log = lv_tick_get();
    }
}

static void read_pointer(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    const pointer_sample_t previous = rendered;
    portENTER_CRITICAL(&pointer_lock);
    const bool reset = reset_pending;
    reset_pending = false;
    if (reset) rendered.left = false;
    const bool received = sample_count != 0;
    if (received) {
        rendered = samples[sample_head];
        sample_head = (sample_head + 1) % SAMPLE_CAPACITY;
        --sample_count;
    }
    data->continue_reading = sample_count != 0;
    portEXIT_CRITICAL(&pointer_lock);

    if (reset) {
        lv_obj_t *pressed = pointer_input->proc.types.pointer.act_obj;
        if (pressed) lv_obj_clear_state(pressed, LV_STATE_PRESSED);
        lv_indev_reset(pointer_input, NULL);
        lv_obj_add_flag(cursor, LV_OBJ_FLAG_HIDDEN);
        logged_move = false;
        last_wheel_direction = 0;
    }
    data->point = rendered.point;
    data->state = rendered.left ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (!received) return;

    lv_obj_clear_flag(cursor, LV_OBJ_FLAG_HIDDEN);
    if (rendered.wheel && !rendered.left && !previous.left) {
        scroll_pointer(driver->disp, rendered.point, rendered.wheel);
    }
    if (rendered.left != (!reset && previous.left)) {
        ESP_LOGI(TAG, "left %s x=%d y=%d", rendered.left ? "down" : "up", rendered.point.x, rendered.point.y);
    }
    if ((rendered.point.x != previous.point.x || rendered.point.y != previous.point.y) &&
        (!logged_move || lv_tick_elaps(last_move_log) >= 450)) {
        ESP_LOGI(TAG, "move x=%d y=%d", rendered.point.x, rendered.point.y);
        logged_move = true;
        last_move_log = lv_tick_get();
    }
}

static void pointer_feedback(lv_indev_drv_t *driver, uint8_t event)
{
    (void)driver;
    if (event == LV_EVENT_CLICKED) ESP_LOGI(TAG, "LVGL click x=%d y=%d", rendered.point.x, rendered.point.y);
}

// RGB565 plus alpha, with the hotspot at (0,0). The cursor can be drawn directly from flash.
#define CLEAR   0x00, 0x00, 0x00
#define OUTLINE 0x00, 0x00, 0xff
#define FILL    0xff, 0xff, 0xff
static const uint8_t cursor_pixels[] = {
    OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, FILL, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, FILL, FILL, FILL, FILL, OUTLINE, CLEAR, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, FILL, FILL, FILL, FILL, FILL, OUTLINE, CLEAR,
    OUTLINE, FILL, FILL, FILL, FILL, OUTLINE, OUTLINE, OUTLINE, OUTLINE, OUTLINE, OUTLINE, CLEAR,
    OUTLINE, FILL, FILL, OUTLINE, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, FILL, OUTLINE, OUTLINE, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, OUTLINE, CLEAR, CLEAR, OUTLINE, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR,
    OUTLINE, CLEAR, CLEAR, CLEAR, OUTLINE, FILL, FILL, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR,
    CLEAR, CLEAR, CLEAR, CLEAR, CLEAR, OUTLINE, OUTLINE, CLEAR, CLEAR, CLEAR, CLEAR, CLEAR,
};
#undef CLEAR
#undef OUTLINE
#undef FILL

static const lv_img_dsc_t cursor_image = {
    .header = {.cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .w = 12, .h = 17},
    .data_size = sizeof(cursor_pixels),
    .data = cursor_pixels,
};

bool bt_mouse_init(void)
{
    lv_indev_drv_init(&pointer_driver);
    pointer_driver.type = LV_INDEV_TYPE_POINTER;
    pointer_driver.read_cb = read_pointer;
    pointer_driver.feedback_cb = pointer_feedback;
    pointer_input = lv_indev_drv_register(&pointer_driver);
    if (!pointer_input) return false;
    cursor = lv_img_create(lv_layer_sys());
    lv_img_set_src(cursor, &cursor_image);
    lv_obj_add_flag(cursor, LV_OBJ_FLAG_HIDDEN);
    lv_indev_set_cursor(pointer_input, cursor);
    lv_timer_set_period(pointer_driver.read_timer, 15);
    return true;
}
