#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { FACE_NAME_BYTES = 25, FACE_FEATURE_LIMIT = 512, FACE_LIBRARY_LIMIT = 8 };

typedef enum { FACE_ENROLL = 1, FACE_RECOGNIZE } face_mode_t;
typedef enum {
    FACE_WAITING, FACE_NO_FACE, FACE_ONE_FACE, FACE_MULTIPLE, FACE_EMPTY_LIBRARY,
    FACE_MATCH, FACE_UNKNOWN, FACE_CAMERA_ERROR, FACE_MODEL_ERROR, FACE_CHECKING,
} face_status_t;

typedef struct {
    uint16_t length;
    int16_t values[FACE_FEATURE_LIMIT];
} face_feature_t;

typedef struct {
    uint16_t version;
    char name[FACE_NAME_BYTES];
    face_feature_t feature;
} face_record_t;

typedef struct {
    face_record_t records[FACE_LIBRARY_LIMIT];
    unsigned count;
} face_library_t;

typedef struct {
    face_status_t status;
    bool has_box, capture_attempted;
    int16_t box[4];
    char match[FACE_NAME_BYTES];
} face_result_t;

esp_err_t face_store_load(face_library_t *library);
esp_err_t face_store_save(face_library_t *library, const char *name, const face_feature_t *feature);

bool face_ui_open(lv_obj_t *screen, face_mode_t mode, lv_event_cb_t back);
bool face_ui_copy_library(face_library_t *library);
bool face_ui_take_capture(void);
void face_ui_present(const uint8_t *pixels, const face_result_t *result, const face_feature_t *sample);

void face_run_camera(unsigned session, face_mode_t mode, bool (*active)(unsigned));

#ifdef __cplusplus
}
#endif
