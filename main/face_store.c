#include "face_tool.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "nvs.h"

enum { RECORD_VERSION = 1 };
static const char storage_namespace[] = "pocket_faces";

static size_t record_size(const face_record_t *record)
{
    return offsetof(face_record_t, feature.values) + record->feature.length * sizeof(int16_t);
}

esp_err_t face_store_load(face_library_t *library)
{
    memset(library, 0, sizeof(*library));
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(storage_namespace, NVS_READONLY, &nvs);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;

    for (unsigned slot = 0; slot < FACE_LIBRARY_LIMIT; ++slot) {
        char key[8];
        snprintf(key, sizeof(key), "face%u", slot);
        face_record_t *record = &library->records[slot];
        size_t size = sizeof(*record);
        err = nvs_get_blob(nvs, key, record, &size);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
            continue;
        }
        if (err != ESP_OK) break;
        if (record->version != RECORD_VERSION || !record->name[0] ||
            !memchr(record->name, 0, sizeof(record->name)) || !record->feature.length ||
            record->feature.length > FACE_FEATURE_LIMIT || size != record_size(record)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        ++library->count;
    }
    nvs_close(nvs);
    return err;
}

esp_err_t face_store_save(face_library_t *library, const char *name, const face_feature_t *feature)
{
    const size_t length = strlen(name);
    if (!length || length >= FACE_NAME_BYTES || !feature->length || feature->length > FACE_FEATURE_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned available = FACE_LIBRARY_LIMIT;
    for (unsigned slot = 0; slot < FACE_LIBRARY_LIMIT; ++slot) {
        const face_record_t *record = &library->records[slot];
        if (record->version == 0) {
            if (available == FACE_LIBRARY_LIMIT) available = slot;
        } else if (!strcmp(name, record->name)) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (available == FACE_LIBRARY_LIMIT) return ESP_ERR_NOT_FOUND;

    char key[8];
    snprintf(key, sizeof(key), "face%u", available);
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(storage_namespace, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    face_record_t *record = &library->records[available];
    record->version = RECORD_VERSION;
    record->feature = *feature;
    memcpy(record->name, name, length + 1);
    err = nvs_set_blob(nvs, key, record, record_size(record));
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    if (err == ESP_OK) ++library->count;
    else memset(record, 0, sizeof(*record));
    return err;
}
