#include "audio.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "board.h"
#include "driver/i2c.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

enum { BLOCK_FRAMES = 128, TONE_FRAMES = AUDIO_SAMPLE_RATE * 180 / 1000, RAMP_FRAMES = AUDIO_SAMPLE_RATE / 100,
    VOICE_DMA_DESCRIPTORS = 5, VOICE_DMA_FRAMES = 144 };
static esp_codec_dev_handle_t speaker, microphone;
static i2s_chan_handle_t speaker_tx, microphone_rx;
static const audio_codec_data_if_t *speaker_data;
static const audio_codec_ctrl_if_t *speaker_control;
static const audio_codec_gpio_if_t *speaker_gpio;
static const audio_codec_if_t *speaker_codec;
static const audio_codec_ctrl_if_t *mic_control;
static const audio_codec_if_t *mic_codec;
static SemaphoreHandle_t output_lock;
static bool amplifier_enabled;
static bool speaker_enabled, mic_enabled, speaker_opened, mic_opened;
static unsigned voice_applied_volume;

static esp_err_t speaker_close(void)
{
    if (microphone) esp_codec_dev_delete(microphone);
    if (speaker) esp_codec_dev_delete(speaker);
    if (mic_codec) audio_codec_delete_codec_if(mic_codec);
    if (mic_control) audio_codec_delete_ctrl_if(mic_control);
    if (speaker_codec) audio_codec_delete_codec_if(speaker_codec);
    if (speaker_control) audio_codec_delete_ctrl_if(speaker_control);
    if (speaker_gpio) audio_codec_delete_gpio_if(speaker_gpio);
    if (speaker_data) audio_codec_delete_data_if(speaker_data);
    if (mic_enabled && !mic_opened) i2s_channel_disable(microphone_rx);
    if (speaker_enabled && !speaker_opened) i2s_channel_disable(speaker_tx);
    const esp_err_t rx_result = microphone_rx ? i2s_del_channel(microphone_rx) : ESP_OK;
    const esp_err_t tx_result = speaker_tx ? i2s_del_channel(speaker_tx) : ESP_OK;
    microphone = speaker = NULL;
    microphone_rx = speaker_tx = NULL;
    mic_codec = speaker_codec = NULL;
    mic_control = speaker_control = NULL;
    speaker_gpio = NULL;
    speaker_data = NULL;
    speaker_enabled = mic_enabled = speaker_opened = mic_opened = false;
    return rx_result == ESP_OK ? tx_result : rx_result;
}

static esp_err_t microphone_init(unsigned rate)
{
    // Official v2.6.0 lckfb/szpi-esp32s3 uses GPIO12 and ES7210 at 0x41 (0x82 in codec-dev).
    const i2s_tdm_config_t config = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
            I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {.mclk = GPIO_NUM_38, .bclk = GPIO_NUM_14, .ws = GPIO_NUM_13,
            .din = GPIO_NUM_12, .dout = GPIO_NUM_NC},
    };
    return i2s_channel_init_tdm_mode(microphone_rx, &config);
}

static esp_err_t microphone_open(unsigned rate)
{
    audio_codec_i2c_cfg_t control = {.port = I2C_NUM_0, .addr = 0x82};
    mic_control = audio_codec_new_i2c_ctrl(&control);
    if (!mic_control) return ESP_ERR_NO_MEM;
    es7210_codec_cfg_t cfg = {.ctrl_if = mic_control,
        .mic_selected = ES7120_SEL_MIC1 | ES7120_SEL_MIC2 | ES7120_SEL_MIC3 | ES7120_SEL_MIC4};
    mic_codec = es7210_codec_new(&cfg);
    if (!mic_codec) return ESP_FAIL;
    esp_codec_dev_cfg_t device = {.dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = mic_codec, .data_if = speaker_data};
    microphone = esp_codec_dev_new(&device);
    if (!microphone) return ESP_ERR_NO_MEM;
    esp_codec_dev_sample_info_t format = {.sample_rate = rate, .channel = 4, .channel_mask = 0xf, .bits_per_sample = 16};
    if (esp_codec_dev_open(microphone, &format) != ESP_CODEC_DEV_OK) return ESP_FAIL;
    mic_opened = true;
    if (esp_codec_dev_set_in_channel_gain(microphone, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), 34) != ESP_CODEC_DEV_OK)
        return ESP_FAIL;
    return esp_codec_dev_set_in_channel_gain(microphone, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(2), 0) ==
        ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t speaker_init(bool voice, unsigned rate)
{
    const i2s_port_t port = voice ? I2S_NUM_0 : I2S_NUM_1;
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(port, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    if (rate != AUDIO_SAMPLE_RATE || voice) {
        channel.dma_desc_num = VOICE_DMA_DESCRIPTORS;
        channel.dma_frame_num = VOICE_DMA_FRAMES;
    }
    esp_err_t err = i2s_new_channel(&channel, &speaker_tx, voice ? &microphone_rx : NULL);
    if (err != ESP_OK) return err;

    const i2s_std_config_t i2s = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = GPIO_NUM_38, .bclk = GPIO_NUM_14, .ws = GPIO_NUM_13,
            .dout = GPIO_NUM_45, .din = GPIO_NUM_NC,
        },
    };
    err = i2s_channel_init_std_mode(speaker_tx, &i2s);
    if (err != ESP_OK) return err;
    if (voice && (err = microphone_init(rate)) != ESP_OK) return err;
    err = i2s_channel_enable(speaker_tx);
    if (err != ESP_OK) return err;
    speaker_enabled = true;
    if (voice) {
        err = i2s_channel_enable(microphone_rx);
        if (err != ESP_OK) return err;
        mic_enabled = true;
    }

    audio_codec_i2s_cfg_t data_config = {.port = port, .tx_handle = speaker_tx, .rx_handle = microphone_rx};
    audio_codec_i2c_cfg_t control_config = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR};
    speaker_data = audio_codec_new_i2s_data(&data_config);
    speaker_control = audio_codec_new_i2c_ctrl(&control_config);
    speaker_gpio = audio_codec_new_gpio();
    if (!speaker_data || !speaker_control || !speaker_gpio) return ESP_ERR_NO_MEM;

    es8311_codec_cfg_t codec_config = {
        .ctrl_if = speaker_control, .gpio_if = speaker_gpio, .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = GPIO_NUM_NC, .use_mclk = true,
        .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
    };
    speaker_codec = es8311_codec_new(&codec_config);
    if (!speaker_codec) return ESP_FAIL;
    esp_codec_dev_cfg_t device = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = speaker_codec, .data_if = speaker_data};
    speaker = esp_codec_dev_new(&device);
    if (!speaker) return ESP_ERR_NO_MEM;

    esp_codec_dev_sample_info_t format = {.sample_rate = rate, .channel = 2, .bits_per_sample = 16};
    if (esp_codec_dev_open(speaker, &format) != ESP_CODEC_DEV_OK) return ESP_FAIL;
    speaker_opened = true;
    return voice ? microphone_open(rate) : ESP_OK;
}

esp_err_t audio_output_init(void)
{
    output_lock = xSemaphoreCreateMutex();
    return output_lock ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t begin_output(unsigned volume, bool voice, unsigned rate, TickType_t wait)
{
    if (!output_lock) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(output_lock, wait) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = speaker_init(voice, rate);
    if (err == ESP_OK) err = audio_output_set_volume(volume);
    if (err != ESP_OK) {
        speaker_close();
        xSemaphoreGive(output_lock);
    }
    return err;
}

esp_err_t audio_output_begin(unsigned volume)
{
    return begin_output(volume, false, AUDIO_SAMPLE_RATE, portMAX_DELAY);
}

esp_err_t audio_tts_begin(unsigned volume)
{
    return begin_output(volume, false, 16000, pdMS_TO_TICKS(100));
}

#ifdef SZPI_LOCAL_FC
esp_err_t audio_game_begin(unsigned volume)
{
    return begin_output(volume, false, BOARD_AUDIO_VOICE_HZ, pdMS_TO_TICKS(50));
}
#endif

esp_err_t audio_output_set_volume(unsigned volume)
{
    if (esp_codec_dev_set_out_vol(speaker, (int)volume) != ESP_CODEC_DEV_OK) return ESP_FAIL;
    const bool enabled = volume != 0;
    if (enabled == amplifier_enabled) return ESP_OK;
    const esp_err_t err = board_speaker_enable(enabled);
    if (err == ESP_OK) amplifier_enabled = enabled;
    return err;
}

esp_err_t audio_output_write(void *pcm, size_t size)
{
    if (size > INT_MAX) return ESP_ERR_INVALID_SIZE;
    return esp_codec_dev_write(speaker, pcm, (int)size) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t audio_output_end(void)
{
    const esp_err_t result = amplifier_enabled ? board_speaker_enable(false) : ESP_OK;
    if (result == ESP_OK) amplifier_enabled = false;
    const esp_err_t closed = speaker_close();
    multi_heap_info_t dma;
    heap_caps_get_info(&dma, MALLOC_CAP_DMA);
    ESP_LOGI("AUDIO", "I2S closed result=%s dma_free=%u dma_largest=%u", esp_err_to_name(closed),
        (unsigned)dma.total_free_bytes, (unsigned)dma.largest_free_block);
    xSemaphoreGive(output_lock);
    return result == ESP_OK ? closed : result;
}

esp_err_t audio_voice_begin(void)
{
    const esp_err_t result = begin_output(0, true, BOARD_AUDIO_VOICE_HZ, pdMS_TO_TICKS(50));
    if (result == ESP_OK) voice_applied_volume = 0;
    else if (result != ESP_ERR_TIMEOUT)
        ESP_LOGE("AUDIO", "Voice I2S start failed: %s dma_free=%u dma_largest=%u", esp_err_to_name(result),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
            (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    return result;
}

esp_err_t audio_voice_read(int16_t *pcm, size_t samples, bool reference)
{
    int16_t slots[BLOCK_FRAMES * 4];
    while (samples) {
        const size_t frames = samples < BLOCK_FRAMES ? samples : BLOCK_FRAMES;
        const size_t bytes = frames * 4 * sizeof(*slots);
        size_t received = 0;
        if (i2s_channel_read(microphone_rx, slots, bytes, &received, 150) != ESP_OK || received != bytes) return ESP_FAIL;
        // The official ES7210 routing feeds MIC1 and the MIC3 playback
        // reference to the AFE. Only MIC1 is sent to the speech service.
        for (size_t i = 0; i < frames; ++i) {
            *pcm++ = slots[4 * i];
            if (reference) *pcm++ = slots[4 * i + 1];
        }
        samples -= frames;
    }
    return ESP_OK;
}

esp_err_t audio_voice_write(const int16_t *mono, size_t samples, unsigned volume)
{
    if (voice_applied_volume != volume) {
        if (audio_output_set_volume(volume) != ESP_OK) return ESP_FAIL;
        voice_applied_volume = volume;
    }
    return audio_output_write_mono(mono, samples);
}

esp_err_t audio_output_write_mono(const int16_t *mono, size_t samples)
{
    int16_t stereo[BLOCK_FRAMES * 2];
    while (samples) {
        const size_t frames = samples < BLOCK_FRAMES ? samples : BLOCK_FRAMES;
        for (size_t i = 0; i < frames; ++i) stereo[2 * i] = stereo[2 * i + 1] = mono[i];
        if (audio_output_write(stereo, frames * 2 * sizeof(*stereo)) != ESP_OK) return ESP_FAIL;
        samples -= frames;
        mono += frames;
    }
    return ESP_OK;
}

static esp_err_t short_output_drain(void)
{
    int16_t silence[VOICE_DMA_FRAMES * 2] = {0};
    for (int i = 0; i <= VOICE_DMA_DESCRIPTORS; ++i) {
        if (audio_output_write(silence, sizeof(silence)) != ESP_OK) return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t audio_tts_drain(void)
{
    return short_output_drain();
}

esp_err_t audio_voice_drain(void)
{
    return short_output_drain();
}

esp_err_t audio_voice_mute_and_drain(void)
{
    const esp_err_t result = audio_output_set_volume(0);
    if (result != ESP_OK) return result;
    voice_applied_volume = 0;
    return audio_voice_drain();
}

void audio_voice_end(void)
{
    audio_output_end();
}

esp_err_t audio_play_tone(unsigned volume, bool (*requested)(void *), void *context)
{
    if (!requested(context)) return ESP_ERR_INVALID_STATE;
    if (volume == 0) return ESP_OK;
    esp_err_t err = audio_output_begin(volume);
    if (err != ESP_OK) return err;
    int16_t pcm[BLOCK_FRAMES * 2];
    const float step = 6.28318531f * 880.0f / AUDIO_SAMPLE_RATE;
    for (int start = 0; start < TONE_FRAMES; start += BLOCK_FRAMES) {
        if (!requested(context)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        const int frames = TONE_FRAMES - start < BLOCK_FRAMES ? TONE_FRAMES - start : BLOCK_FRAMES;
        for (int i = 0; i < frames; ++i) {
            const int t = start + i;
            const int edge = t < TONE_FRAMES - 1 - t ? t : TONE_FRAMES - 1 - t;
            const float gain = edge < RAMP_FRAMES ? (float)edge / RAMP_FRAMES : 1.0f;
            const int16_t sample = (int16_t)(11000.0f * gain * sinf(step * t));
            pcm[2 * i] = pcm[2 * i + 1] = sample;
        }
        if (audio_output_write(pcm, frames * 2 * sizeof(*pcm)) != ESP_OK) {
            err = ESP_FAIL;
            break;
        }
    }
    // Push silence through the DMA queue before disabling the amplifier.
    memset(pcm, 0, sizeof(pcm));
    if (err == ESP_OK) {
        for (int i = 0; i < 42; ++i) {
            if (!requested(context)) {
                err = ESP_ERR_INVALID_STATE;
                break;
            }
            if (audio_output_write(pcm, sizeof(pcm)) != ESP_OK) {
                err = ESP_FAIL;
                break;
            }
        }
    }
    const esp_err_t disabled = audio_output_end();
    return disabled == ESP_OK ? err : disabled;
}

