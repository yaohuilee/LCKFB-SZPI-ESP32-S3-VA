#include "board.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/i2c.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/semphr.h"

static const char *const TAG = "BOARD";
enum {
    BOARD_I2C = I2C_NUM_0,
    PCA9557_ADDRESS = 0x19,
    PCA9557_OUTPUT = 1,
    PCA9557_CONFIG = 3,
    LCD_CS = BIT(0),
    SPEAKER_ENABLE = BIT(1),
    CAMERA_PWDN = BIT(2),
};

static SemaphoreHandle_t expander_mutex;
static lv_indev_t *touch_device;
static esp_lcd_panel_io_handle_t lcd_io;
static esp_lcd_panel_handle_t lcd_panel;
static SemaphoreHandle_t lcd_transfer_done;
static atomic_bool lcd_transfer_pending;
static esp_err_t lcd_refresh_error;
static uint8_t expander_output = LCD_CS | CAMERA_PWDN;

static esp_err_t expander_write(uint8_t reg, uint8_t value)
{
    const uint8_t bytes[] = {reg, value};
    return i2c_master_write_to_device(BOARD_I2C, PCA9557_ADDRESS, bytes,
        sizeof(bytes), pdMS_TO_TICKS(200));
}

static esp_err_t expander_pin(uint8_t pin, bool high)
{
    if (xSemaphoreTake(expander_mutex, pdMS_TO_TICKS(300)) != pdTRUE) return ESP_ERR_TIMEOUT;
    const uint8_t next = high ? expander_output | pin : expander_output & ~pin;
    const esp_err_t err = expander_write(PCA9557_OUTPUT, next);
    if (err == ESP_OK) {
        expander_output = next;
    }
    xSemaphoreGive(expander_mutex);
    return err;
}

static esp_err_t lcd_prime(esp_lcd_panel_handle_t panel, esp_lcd_panel_io_handle_t io)
{
    enum { rows = 20 };
    uint16_t *stripe = heap_caps_malloc(BOARD_WIDTH * rows * sizeof(*stripe), MALLOC_CAP_DMA);
    if (!stripe) return ESP_ERR_NO_MEM;
    memset(stripe, 0xff, BOARD_WIDTH * rows * sizeof(*stripe));
    esp_err_t result = ESP_OK;
    for (int y = 0; y < BOARD_HEIGHT && result == ESP_OK; y += rows) {
        result = esp_lcd_panel_draw_bitmap(panel, 0, y, BOARD_WIDTH, y + rows, stripe);
    }
    // A parameter transaction drains any queued color transfer before the buffer is freed.
    const esp_err_t drained = esp_lcd_panel_io_tx_param(io, -1, NULL, 0);
    heap_caps_free(stripe);
    if (result == ESP_OK && drained == ESP_OK) ESP_LOGI(TAG, "LCD initial fill transferred");
    return result != ESP_OK ? result : drained;
}

static bool lcd_color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *context)
{
    (void)io;
    (void)event;
    lv_disp_drv_t *driver = context;
    BaseType_t wake_task = pdFALSE;
    atomic_store(&lcd_transfer_pending, false);
    lv_disp_flush_ready(driver);
    xSemaphoreGiveFromISR(lcd_transfer_done, &wake_task);
    return wake_task == pdTRUE;
}

static void lcd_round_area(lv_disp_drv_t *driver, lv_area_t *area)
{
    (void)driver;
    // Two RGB565 pixels make a 4-byte DMA unit, including cursor areas clipped by the screen edge.
    area->x1 &= ~1;
    area->x2 |= 1;
}

static void lcd_flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    xSemaphoreTake(lcd_transfer_done, 0);
    atomic_store(&lcd_transfer_pending, true);
    const esp_err_t result = esp_lcd_panel_draw_bitmap(lcd_panel, area->x1, area->y1,
        area->x2 + 1, area->y2 + 1, pixels);
    if (result == ESP_OK) return;

    // A rejected transfer has no completion callback. Return the draw buffer to LVGL.
    atomic_store(&lcd_transfer_pending, false);
    lcd_refresh_error = result;
    lv_disp_flush_ready(driver);
    ESP_LOGE(TAG, "LCD flush failed area=(%d,%d)-(%d,%d): %s", area->x1, area->y1,
        area->x2, area->y2, esp_err_to_name(result));
}

static void lcd_flush_wait(lv_disp_drv_t *driver)
{
    static bool reported;
    if (driver->draw_buf->flushing && xSemaphoreTake(lcd_transfer_done, pdMS_TO_TICKS(40)) != pdTRUE &&
        driver->draw_buf->flushing) {
        if (!reported) ESP_LOGW(TAG, "LCD flush completion overdue");
        reported = true;
    } else {
        reported = false;
    }
}

esp_err_t board_set_brightness(unsigned percent)
{
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    const uint32_t duty = (1023 * percent) / 100;
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty), TAG, "Backlight duty");
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

esp_err_t board_speaker_enable(bool enabled)
{
    return expander_pin(SPEAKER_ENABLE, enabled);
}

esp_err_t board_display_init(unsigned brightness)
{
    expander_mutex = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(expander_mutex, ESP_ERR_NO_MEM, TAG, "PCA9557 mutex");
    // Panel orientation, touch mapping and pins follow the tested handheld BSP.
    const i2c_config_t i2c = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = GPIO_NUM_1,
        .scl_io_num = GPIO_NUM_2,
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = 100000,
    };
    ESP_RETURN_ON_ERROR(i2c_param_config(BOARD_I2C, &i2c), TAG, "I2C configuration");
    ESP_RETURN_ON_ERROR(i2c_driver_install(BOARD_I2C, i2c.mode, 0, 0, 0), TAG, "I2C driver");
    ESP_RETURN_ON_ERROR(expander_write(PCA9557_OUTPUT, expander_output), TAG, "PCA9557 output");
    ESP_RETURN_ON_ERROR(expander_write(PCA9557_CONFIG, 0xf8), TAG, "PCA9557 configuration");

    const ledc_timer_config_t pwm = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t backlight = {
        .gpio_num = GPIO_NUM_42, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0,
        .duty = 0, .flags.output_invert = true,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&pwm), TAG, "Backlight PWM");
    ESP_RETURN_ON_ERROR(ledc_channel_config(&backlight), TAG, "Backlight GPIO");

    const spi_bus_config_t spi = {
        .sclk_io_num = GPIO_NUM_41, .mosi_io_num = GPIO_NUM_40,
        .miso_io_num = GPIO_NUM_NC, .quadwp_io_num = GPIO_NUM_NC, .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = BOARD_WIDTH * 40 * sizeof(uint16_t),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI3_HOST, &spi, SPI_DMA_CH_AUTO), TAG, "LCD SPI");
    const esp_lcd_panel_io_spi_config_t panel_io = {
        .dc_gpio_num = GPIO_NUM_39, .cs_gpio_num = GPIO_NUM_NC,
        .pclk_hz = 80000000, .lcd_cmd_bits = 8, .lcd_param_bits = 8,
        .spi_mode = 2, .trans_queue_depth = 10,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI3_HOST, &panel_io, &lcd_io),
        TAG, "LCD panel I/O");
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = GPIO_NUM_NC,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    esp_lcd_panel_handle_t panel;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(lcd_io, &panel_config, &panel), TAG, "ST7789");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "LCD reset");
    ESP_RETURN_ON_ERROR(expander_pin(LCD_CS, false), TAG, "LCD chip select");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "LCD init");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(panel, true), TAG, "LCD colors");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_swap_xy(panel, true), TAG, "LCD orientation");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_mirror(panel, true, false), TAG, "LCD mirror");
    ESP_RETURN_ON_ERROR(lcd_prime(panel, lcd_io), TAG, "LCD initial fill");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), TAG, "LCD enable");

    const lvgl_port_cfg_t port = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port), TAG, "LVGL");
#ifdef SZPI_LOCAL_FC
    // FC rendering already uses one stripe. Leave internal DMA memory for the camera, I2S and Wi-Fi.
    enum { DRAW_BUFFER_ROWS = 12 };
    const bool double_buffer = false;
#else
    enum { DRAW_BUFFER_ROWS = 20 };
    const bool double_buffer = true;
#endif
    const lvgl_port_display_cfg_t display = {
        .io_handle = lcd_io, .panel_handle = panel,
        .buffer_size = BOARD_WIDTH * DRAW_BUFFER_ROWS, .double_buffer = double_buffer,
        .hres = BOARD_WIDTH, .vres = BOARD_HEIGHT,
        .rotation = {.swap_xy = true, .mirror_x = true},
        .flags = {.buff_dma = true},
    };
    lcd_panel = panel;
    lcd_transfer_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(lcd_transfer_done, ESP_ERR_NO_MEM, TAG, "LCD transfer semaphore");
    lvgl_port_lock(0);
    lv_disp_t *disp = lvgl_port_add_disp(&display);
    esp_err_t flush_result = ESP_FAIL;
    if (disp) {
        const esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = lcd_color_done};
        flush_result = esp_lcd_panel_io_register_event_callbacks(lcd_io, &callbacks, disp->driver);
        if (flush_result == ESP_OK) {
            disp->driver->flush_cb = lcd_flush;
            disp->driver->rounder_cb = lcd_round_area;
            disp->driver->wait_cb = lcd_flush_wait;
        }
    }
    lvgl_port_unlock();
    ESP_RETURN_ON_ERROR(flush_result, TAG, "LVGL display flush");

    const esp_lcd_touch_config_t touch_config = {
        .x_max = BOARD_HEIGHT, .y_max = BOARD_WIDTH,
        .rst_gpio_num = GPIO_NUM_NC, .int_gpio_num = GPIO_NUM_NC,
        .flags = {.swap_xy = true, .mirror_x = true},
    };
    const esp_lcd_panel_io_i2c_config_t touch_io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    esp_lcd_panel_io_handle_t touch_io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c((esp_lcd_i2c_bus_handle_t)BOARD_I2C,
        &touch_io_config, &touch_io), TAG, "FT6336 I/O");
    esp_lcd_touch_handle_t touch;
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_ft5x06(touch_io, &touch_config, &touch), TAG, "FT6336");
    const lvgl_port_touch_cfg_t touch_input = {.disp = disp, .handle = touch};
    touch_device = lvgl_port_add_touch(&touch_input);
    ESP_RETURN_ON_FALSE(touch_device, ESP_FAIL, TAG, "LVGL touch");

    ESP_RETURN_ON_ERROR(board_set_brightness(brightness), TAG, "Backlight enable");
    ESP_LOGI(TAG, "LCD brightness=%u%%", brightness);
    ESP_LOGI(TAG, "ready ST7789 %dx%d landscape, FT6336 touch", BOARD_WIDTH, BOARD_HEIGHT);
    return ESP_OK;
}

esp_err_t board_display_wait_idle(void)
{
    if (atomic_load(&lcd_transfer_pending) &&
        xSemaphoreTake(lcd_transfer_done, pdMS_TO_TICKS(40)) != pdTRUE &&
        atomic_load(&lcd_transfer_pending)) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t result = lcd_refresh_error;
    lcd_refresh_error = ESP_OK;
    return result;
}

bool board_display_transfer_pending(void)
{
    return atomic_load(&lcd_transfer_pending);
}

#ifdef SZPI_LOCAL_FC
esp_err_t board_game_draw(const uint16_t *pixels, int x, int y, int width, int height)
{
    lv_disp_t *display = lv_disp_get_default();
    lv_disp_draw_buf_t *buffer = lv_disp_get_draw_buf(display);
    const int rows_per_transfer = (int)buffer->size / width;
    esp_err_t result = board_display_wait_idle();
    if (result != ESP_OK || !rows_per_transfer) return result != ESP_OK ? result : ESP_ERR_INVALID_SIZE;

    for (int row = 0; row < height; row += rows_per_transfer) {
        const int rows = LV_MIN(rows_per_transfer, height - row);
        const lv_area_t area = {.x1 = x, .x2 = x + width - 1, .y1 = y + row, .y2 = y + row + rows - 1};
        memcpy(buffer->buf1, pixels + row * width, (size_t)width * rows * sizeof(*pixels));
        lcd_flush(display->driver, &area, buffer->buf1);
        result = board_display_wait_idle();
        if (result != ESP_OK) return result;
    }
    return ESP_OK;
}
#endif

lv_indev_t *board_touch_input(void)
{
    return touch_device;
}

esp_err_t board_camera_start(void)
{
    ESP_RETURN_ON_ERROR(expander_pin(CAMERA_PWDN, false), TAG, "Camera wake");
    const camera_config_t config = {
        .ledc_channel = LEDC_CHANNEL_1, .ledc_timer = LEDC_TIMER_1,
        .pin_d0 = 16, .pin_d1 = 18, .pin_d2 = 8, .pin_d3 = 17,
        .pin_d4 = 15, .pin_d5 = 6, .pin_d6 = 4, .pin_d7 = 9,
        .pin_xclk = 5, .pin_pclk = 7, .pin_vsync = 3, .pin_href = 46,
        .pin_sccb_sda = -1, .pin_sccb_scl = 2, .sccb_i2c_port = BOARD_I2C,
        .pin_pwdn = GPIO_NUM_NC, .pin_reset = GPIO_NUM_NC, .xclk_freq_hz = 24000000,
        .pixel_format = PIXFORMAT_RGB565, .frame_size = FRAMESIZE_QVGA,
        .jpeg_quality = 12, .fb_count = 2, .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };
    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        expander_pin(CAMERA_PWDN, true);
        return err;
    }
    const sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor || sensor->id.PID != GC2145_PID) {
        ESP_LOGE(TAG, "Unexpected camera PID 0x%04x", sensor ? sensor->id.PID : 0);
        board_camera_stop();
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

void board_camera_stop(void)
{
    esp_camera_deinit();
    expander_pin(CAMERA_PWDN, true);
}

// Register addresses and burst-read layout follow the official handheld BSP.
enum {
    QMI_ADDRESS = 0x6a, QMI_ID = 0x05, QMI_WHO_AM_I = 0x00,
    QMI_CTRL1 = 0x02, QMI_CTRL2 = 0x03, QMI_CTRL3 = 0x04, QMI_CTRL7 = 0x08,
    QMI_STATUS0 = 0x2e, QMI_AX_L = 0x35, QMI_BOTH_AXES = 0x03,
    IMU_TIMEOUT_MS = 20,
};

static esp_err_t imu_write(uint8_t reg, uint8_t value)
{
    const uint8_t bytes[] = {reg, value};
    return i2c_master_write_to_device(BOARD_I2C, QMI_ADDRESS, bytes, sizeof(bytes),
        pdMS_TO_TICKS(IMU_TIMEOUT_MS));
}

static esp_err_t imu_read(uint8_t reg, void *data, size_t length)
{
    return i2c_master_write_read_device(BOARD_I2C, QMI_ADDRESS, &reg, 1, data, length,
        pdMS_TO_TICKS(IMU_TIMEOUT_MS));
}

esp_err_t board_imu_start(void)
{
    uint8_t id;
    ESP_RETURN_ON_ERROR(imu_read(QMI_WHO_AM_I, &id, 1), TAG, "Read QMI8658 ID");
    ESP_RETURN_ON_FALSE(id == QMI_ID, ESP_ERR_NOT_FOUND, TAG, "Unexpected QMI8658 ID 0x%02x", id);
    ESP_RETURN_ON_ERROR(imu_write(QMI_CTRL7, 0), TAG, "Enter QMI8658 standby");
    // Enable address increment and little-endian reads, with self-tests disabled.
    ESP_RETURN_ON_ERROR(imu_write(QMI_CTRL1, 0x40), TAG, "Configure QMI8658 interface");
    ESP_RETURN_ON_ERROR(imu_write(QMI_CTRL2, 0x17), TAG, "Configure QMI8658 accel"); // ±4 g, 56 Hz in 6D mode.
    ESP_RETURN_ON_ERROR(imu_write(QMI_CTRL3, 0x57), TAG, "Configure QMI8658 gyro");  // ±512 °/s, 56 Hz.
    return imu_write(QMI_CTRL7, QMI_BOTH_AXES);
}

esp_err_t board_imu_read(board_imu_sample_t *sample)
{
    uint8_t status;
    esp_err_t err = imu_read(QMI_STATUS0, &status, 1);
    if (err != ESP_OK) return err;
    if ((status & QMI_BOTH_AXES) != QMI_BOTH_AXES) return ESP_ERR_NOT_FINISHED;

    int16_t raw[6];
    err = imu_read(QMI_AX_L, raw, sizeof(raw));
    if (err == ESP_OK) {
        memcpy(sample->accel, raw, sizeof(sample->accel));
        memcpy(sample->gyro, raw + 3, sizeof(sample->gyro));
    }
    return err;
}

esp_err_t board_imu_stop(void)
{
    uint8_t mode;
    esp_err_t err = imu_write(QMI_CTRL7, 0);
    if (err != ESP_OK) return err;
    err = imu_read(QMI_CTRL7, &mode, 1);
    if (err != ESP_OK) return err;
    return !(mode & QMI_BOTH_AXES) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
