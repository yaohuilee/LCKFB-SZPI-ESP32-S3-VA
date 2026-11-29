#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { AUDIO_SAMPLE_RATE = 48000, BOARD_AUDIO_VOICE_HZ = 24000 };

esp_err_t audio_output_init(void);
esp_err_t audio_output_begin(unsigned volume);
esp_err_t audio_output_set_volume(unsigned volume);
esp_err_t audio_output_write(void *pcm, size_t size);
esp_err_t audio_output_end(void);
esp_err_t audio_tts_begin(unsigned volume);
#ifdef SZPI_LOCAL_FC
esp_err_t audio_game_begin(unsigned volume);
#endif
esp_err_t audio_output_write_mono(const int16_t *pcm, size_t samples);
esp_err_t audio_tts_drain(void);
esp_err_t audio_play_tone(unsigned volume, bool (*requested)(void *), void *context);
esp_err_t audio_voice_begin(void);
esp_err_t audio_voice_read(int16_t *pcm, size_t frames, bool reference);
esp_err_t audio_voice_write(const int16_t *mono, size_t samples, unsigned volume);
esp_err_t audio_voice_drain(void);
esp_err_t audio_voice_mute_and_drain(void);
void audio_voice_end(void);

#ifdef __cplusplus
}
#endif

