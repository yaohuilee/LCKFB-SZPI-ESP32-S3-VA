#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_camera.h"
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    BOARD_WIDTH = 320,
    BOARD_HEIGHT = 240,
};

esp_err_t board_display_init(unsigned brightness);
esp_err_t board_display_wait_idle(void);
bool board_display_transfer_pending(void);
#ifdef SZPI_LOCAL_FC
// Caller owns the LVGL lock. Reuses its DMA buffer for a full RGB565 viewport.
esp_err_t board_game_draw(const uint16_t *pixels, int x, int y, int width, int height);
#endif
esp_err_t board_camera_start(void);
void board_camera_stop(void);

typedef struct {
    int16_t accel[3];  // 8192 counts per g.
    int16_t gyro[3];   // 64 counts per degree per second.
} board_imu_sample_t;

esp_err_t board_imu_start(void);
esp_err_t board_imu_read(board_imu_sample_t *sample);
esp_err_t board_imu_stop(void);

esp_err_t board_set_brightness(unsigned percent);
esp_err_t board_speaker_enable(bool enabled);

lv_indev_t *board_touch_input(void);

#ifdef __cplusplus
}
#endif
