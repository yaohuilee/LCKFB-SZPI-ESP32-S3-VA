#include "preferences.h"

#include <stdint.h>

#include "nvs.h"
#include "nvs_flash.h"

static nvs_handle_t storage;

esp_err_t preferences_load(preferences_t *values)
{
    *values = (preferences_t){DEFAULT_BRIGHTNESS, DEFAULT_VOLUME};
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) return err;
    err = nvs_open("pocket_prefs", NVS_READWRITE, &storage);
    if (err != ESP_OK) return err;

    uint16_t packed;
    err = nvs_get_u16(storage, "levels", &packed);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    const unsigned brightness = packed >> 8;
    const unsigned volume = packed & 0xff;
    if (brightness >= MIN_BRIGHTNESS && brightness <= 100) values->brightness = brightness;
    if (volume <= 100) values->volume = volume;
    return ESP_OK;
}

esp_err_t preferences_save(const preferences_t *values)
{
    if (!storage) return ESP_ERR_INVALID_STATE;
    const uint16_t packed = (uint16_t)(values->brightness << 8 | values->volume);
    const esp_err_t err = nvs_set_u16(storage, "levels", packed);
    return err == ESP_OK ? nvs_commit(storage) : err;
}

