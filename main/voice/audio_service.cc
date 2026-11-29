#include "audio_service.h"
#include "transport.h"
#include "audio.h"

#include "esp_opus_dec.h"
#include "esp_opus_enc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_afe_sr_models.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"

namespace {
constexpr int uplink_hz = 16000;
constexpr int wake_capture_ms = 30;
srmodel_list_t* wake_models;
char* wake_model_name;

struct SignalLevel {
    uint64_t sum = 0;
    unsigned samples = 0, peak = 0, clipped = 0;

    void add(const int16_t* data, size_t count, size_t stride)
    {
        for (size_t i = 0; i < count; ++i, data += stride) {
            const auto level = static_cast<unsigned>(std::abs(static_cast<int>(*data)));
            sum += level;
            if (level > peak) peak = level;
            if (level >= 32760) ++clipped;
        }
        samples += count;
    }
    unsigned average() const { return samples ? sum / samples : 0; }
};

esp_ae_rate_cvt_cfg_t RateConfig(unsigned from, unsigned to, unsigned channels = 1)
{
    return {.src_rate = from, .dest_rate = to, .channel = static_cast<uint8_t>(channels), .bits_per_sample = 16,
            .complexity = 2, .perf_type = ESP_AE_RATE_CVT_PERF_TYPE_SPEED};
}

bool Resample(esp_ae_rate_cvt_handle_t converter, std::vector<int16_t>& input,
              std::vector<int16_t>& output, unsigned channels = 1)
{
    uint32_t samples = 0;
    const auto frames = input.size() / channels;
    if (esp_ae_rate_cvt_get_max_out_sample_num(converter, frames, &samples) != ESP_AE_ERR_OK) {
        return false;
    }
    output.resize(samples * channels);
    if (esp_ae_rate_cvt_process(converter, input.data(), frames, output.data(), &samples) != ESP_AE_ERR_OK) {
        return false;
    }
    output.resize(samples * channels);
    return true;
}

esp_opus_dec_frame_duration_t FrameDuration(int ms)
{
    switch (ms) {
    case 5: return ESP_OPUS_DEC_FRAME_DURATION_5_MS;
    case 10: return ESP_OPUS_DEC_FRAME_DURATION_10_MS;
    case 20: return ESP_OPUS_DEC_FRAME_DURATION_20_MS;
    case 40: return ESP_OPUS_DEC_FRAME_DURATION_40_MS;
    case 60: return ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    case 80: return ESP_OPUS_DEC_FRAME_DURATION_80_MS;
    case 100: return ESP_OPUS_DEC_FRAME_DURATION_100_MS;
    case 120: return ESP_OPUS_DEC_FRAME_DURATION_120_MS;
    default: return ESP_OPUS_DEC_FRAME_DURATION_INVALID;
    }
}
}

void prepare_voice_wake_model()
{
    if (wake_models) return;
    const auto* partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "model");
    uint32_t count = 0;
    if (!partition || esp_partition_read(partition, 0, &count, sizeof(count)) != ESP_OK || count != 1) {
        ESP_LOGW("XIAOZHI", "AFE wake model missing or invalid");
        return;
    }
    wake_models = esp_srmodel_init("model");
    if (wake_models)
        wake_model_name = esp_srmodel_filter(wake_models, ESP_WN_PREFIX, "nihaoxiaozhi");
}

AudioService::~AudioService()
{
    Stop();
    if (wake_detector_) {
        afe_->destroy(wake_detector_);
        ESP_LOGI("XIAOZHI", "AFE wake released");
    }
    if (wake_resampler_) esp_ae_rate_cvt_close(wake_resampler_);
    if (encoder_) esp_opus_enc_close(encoder_);
    if (decoder_) esp_opus_dec_close(decoder_);
    if (input_resampler_) esp_ae_rate_cvt_close(input_resampler_);
    if (output_resampler_) esp_ae_rate_cvt_close(output_resampler_);
}

void AudioService::StartWakeDetector()
{
    if (!wake_model_name) return;
    // Match the upstream frequency-domain AFE with one mic and one reference.
    // WakeNet runs only when fed during a reply.
    auto* config = afe_config_init("MR", wake_models, AFE_TYPE_FD, AFE_MODE_LOW_COST);
    if (!config) return;
    config->aec_init = true;
    config->aec_mode = AEC_MODE_FD_LOW_COST;
    // The strongest setting attenuated near-end speech during playback on this board.
    config->aec_nlp_level = AEC_NLP_LEVEL_NORMAL;
    config->ns_init = false;
    config->vad_init = false;
    config->agc_init = false;
    config->wakenet_init = true;
    config->wakenet_model_name = wake_model_name;
    config->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    config->afe_perferred_core = 1;
    config->afe_perferred_priority = 5;
    auto rate = RateConfig(BOARD_AUDIO_VOICE_HZ, uplink_hz, 2);
    if (esp_ae_rate_cvt_open(&rate, &wake_resampler_) == ESP_AE_ERR_OK) {
        afe_ = esp_afe_handle_from_config(config);
        if (afe_) wake_detector_ = afe_->create_from_config(config);
    }
    afe_config_free(config);
    if (wake_detector_) {
        // Retain AEC while allowing quieter wake words near the end of a reply.
        constexpr float threshold = 0.58f;
        const bool tuned = afe_->set_wakenet_threshold(wake_detector_, 1, threshold) == 1;
        ESP_LOGI("XIAOZHI", "AFE wake ready model=%s AEC=MR threshold=%s",
            wake_model_name, tuned ? "0.58" : "default");
    } else {
        ESP_LOGW("XIAOZHI", "AFE wake initialization failed");
    }
}

template <AudioService::Task run>
bool AudioService::StartTask(const char* name, uint32_t stack, unsigned priority)
{
    const std::lock_guard lock(mutex_);
    const auto entry = [](void* context) {
        auto& service = *static_cast<AudioService*>(context);
        (service.*run)();
        {
            const std::lock_guard lock(service.mutex_);
            --service.running_tasks_;
            service.ready_.notify_all();
        }
        vTaskSuspend(nullptr);
    };
    // These workers use the codec and I2S driver without accessing flash.
    // Keep their stacks out of the internal heap shared by Wi-Fi and I2S DMA.
    const auto created = xTaskCreateWithCaps(entry, name, stack, this, priority,
        &tasks_[task_count_], MALLOC_CAP_SPIRAM);
    if (created == pdPASS) {
        ++task_count_;
        ++running_tasks_;
    } else {
        ESP_LOGE("XIAOZHI", "Audio task allocation failed name=%s stack=%lu psram_largest=%u internal_largest=%u",
            name, static_cast<unsigned long>(stack),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)),
            static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
    }
    return created == pdPASS;
}

bool AudioService::Start(AudioServiceCallbacks callbacks)
{
    callbacks_ = std::move(callbacks);
    esp_opus_enc_config_t encoder{
        .sample_rate = uplink_hz, .channel = 1, .bits_per_sample = 16,
        .bitrate = ESP_OPUS_BITRATE_AUTO, .frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS,
        .application_mode = ESP_OPUS_ENC_APPLICATION_AUDIO, .complexity = 0,
        .enable_fec = false, .enable_dtx = true, .enable_vbr = true,
    };
    auto resampler = RateConfig(BOARD_AUDIO_VOICE_HZ, uplink_hz);
    const auto encoder_result = esp_opus_enc_open(&encoder, sizeof(encoder), &encoder_);
    if (encoder_result != ESP_AUDIO_ERR_OK ||
        esp_opus_enc_get_frame_size(encoder_, &encoder_bytes_, &encoded_capacity_) != ESP_AUDIO_ERR_OK ||
        encoder_bytes_ <= 0 || encoder_bytes_ % sizeof(int16_t) || encoded_capacity_ <= 0) {
        ESP_LOGE("XIAOZHI", "Opus encoder setup failed result=%d frame_bytes=%d capacity=%d",
            encoder_result, encoder_bytes_, encoded_capacity_);
        return false;
    }
    const auto rate_result = esp_ae_rate_cvt_open(&resampler, &input_resampler_);
    if (rate_result != ESP_AE_ERR_OK) {
        ESP_LOGE("XIAOZHI", "Input resampler setup failed result=%d", rate_result);
        return false;
    }

    stopped_ = false;
    if (!StartTask<&AudioService::AudioInputTask>("audio_input", 6144, 8) ||
        !StartTask<&AudioService::AudioOutputTask>("audio_output", 4096, 4) ||
        !StartTask<&AudioService::OpusCodecTask>("opus_codec", 24 * 1024, 2)) return false;
    StartWakeDetector();
    return true;
}

void AudioService::Stop()
{
    std::unique_lock lock(mutex_);
    stopped_ = true;
    ready_.notify_all();
    // All tasks must finish before the ES8311 claim or callbacks are destroyed.
    ready_.wait(lock, [this] { return running_tasks_ == 0; });
    lock.unlock();
    // Reap workers from the owner. Self-deleting a PSRAM task requires a
    // temporary internal-RAM task in ESP-IDF.
    for (unsigned i = 0; i < task_count_; ++i) vTaskDeleteWithCaps(tasks_[i]);
}

void AudioService::SetCapture(VoiceCapture mode)
{
    const std::lock_guard lock(mutex_);
    if (mode == VoiceCapture::WakeWord && !wake_detector_) mode = VoiceCapture::Off;
    if (capture_ == mode) return;
    capture_ = mode;
    ++input_generation_;
    encode_queue_.clear();
    send_queue_.clear();
    wake_tail_ = false;
    if (mode != VoiceCapture::Speech) wake_tail_pcm_.clear();
    if (mode == VoiceCapture::Speech) reset_decoder_ = true;
    ready_.notify_all();
}

bool AudioService::BeginWakeTail()
{
    const std::lock_guard lock(mutex_);
    if (capture_ != VoiceCapture::WakeWord) return false;
    wake_tail_pcm_.clear();
    wake_tail_pcm_.reserve(uplink_hz * voice_wake_tail_ms / 1000);
    wake_tail_ = true;
    return true;
}

void AudioService::CancelWakeTail()
{
    const std::lock_guard lock(mutex_);
    wake_tail_ = false;
    wake_tail_pcm_.clear();
}

esp_err_t AudioService::DiscardPlayback()
{
    std::unique_lock lock(mutex_);
    ++playback_generation_;
    decode_queue_.clear();
    playback_queue_.clear();
    reset_decoder_ = true;
    ready_.notify_all();
    ready_.wait(lock, [this] { return !decode_in_flight_ && !output_in_flight_; });
    lock.unlock();
    return audio_voice_mute_and_drain();
}

void AudioService::AudioInputTask()
{
    constexpr size_t capture_frames = BOARD_AUDIO_VOICE_HZ * wake_capture_ms / 1000;
    std::vector<int16_t> input;
    input.reserve(capture_frames * 2);
    std::vector<int16_t> resampled, pending;
    uint32_t last_generation = 0;
    bool detected = false, afe_started = false;
    SignalLevel mic, reference, clean;
    unsigned fed = 0, fetched = 0;
    int64_t window = 0;
    const size_t frame_samples = encoder_bytes_ / sizeof(int16_t);
    for (;;) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return stopped_ || capture_ != VoiceCapture::Off; });
        if (stopped_) return;
        const auto generation = input_generation_;
        const bool waking = capture_ == VoiceCapture::WakeWord;
        if (last_generation != generation) {
            pending.clear();
            if (!waking) pending.swap(wake_tail_pcm_);
        }
        lock.unlock();
        auto converter = waking ? wake_resampler_ : input_resampler_;
        if (last_generation != generation) {
            detected = false;
            afe_started = false;
            if (esp_ae_rate_cvt_reset(converter) != ESP_AE_ERR_OK) break;
            if (waking) {
                afe_->reset_buffer(wake_detector_);
                mic = reference = clean = {};
                fed = fetched = 0;
                window = esp_timer_get_time();
            }
            last_generation = generation;
        }
        input.resize(capture_frames * (waking ? 2 : 1));
        if (audio_voice_read(input.data(), capture_frames, waking) != ESP_OK ||
            !Resample(converter, input, resampled, waking ? 2 : 1)) break;
        pending.insert(pending.end(), resampled.begin(), resampled.end());
        if (waking) {
            lock.lock();
            if (stopped_) return;
            if (generation != input_generation_) continue;
            if (wake_tail_) {
                constexpr size_t max_tail_samples = uplink_hz * voice_wake_tail_ms / 1000;
                for (size_t i = 0; i < resampled.size() && wake_tail_pcm_.size() < max_tail_samples; i += 2)
                    wake_tail_pcm_.push_back(resampled[i]);
            }
            lock.unlock();
            mic.add(input.data(), capture_frames, 2);
            reference.add(input.data() + 1, capture_frames, 2);
            const auto chunk = static_cast<size_t>(afe_->get_feed_chunksize(wake_detector_)) * 2;
            while (pending.size() >= chunk) {
                if (!detected) {
                    afe_->feed(wake_detector_, pending.data());
                    ++fed;
                    const auto* result = afe_->fetch_with_delay(wake_detector_, pdMS_TO_TICKS(10));
                    if (result && result->ret_value != ESP_FAIL) {
                        ++fetched;
                        if (result->data && result->data_size > 0)
                            clean.add(result->data, result->data_size / sizeof(int16_t), 1);
                        if (!afe_started) {
                            afe_started = true;
                            ESP_LOGI("XIAOZHI", "AFE wake monitoring playback");
                        }
                        if (result->wakeup_state == WAKENET_DETECTED) {
                            lock.lock();
                            detected = true;
                            if (!stopped_ && generation == input_generation_) callbacks_.on_wake_word();
                            lock.unlock();
                        }
                    }
                }
                pending.erase(pending.begin(), pending.begin() + chunk);
            }
            const auto now = esp_timer_get_time();
            if (now - window >= 1000000) {
                ESP_LOGI("XIAOZHI", "Wake levels ms=%u src_samples=%u mic=%u/%u/%u ref=%u/%u/%u afe=%u/%u feed=%u fetch=%u",
                    static_cast<unsigned>((now - window) / 1000), mic.samples, mic.average(), mic.peak, mic.clipped,
                    reference.average(), reference.peak, reference.clipped, clean.average(), clean.peak, fed, fetched);
                mic = reference = clean = {};
                fed = fetched = 0;
                window = now;
            }
            continue;
        }
        lock.lock();
        if (stopped_) return;
        if (generation != input_generation_) continue;
        while (pending.size() >= frame_samples) {
            CaptureFrame frame{{pending.begin(), pending.begin() + frame_samples}, generation};
            pending.erase(pending.begin(), pending.begin() + frame_samples);
            // Match upstream behavior under congestion: drop the oldest mic frame.
            if (encode_queue_.full()) encode_queue_.pop_front();
            encode_queue_.push_back(std::move(frame));
            ready_.notify_all();
        }
    }
    callbacks_.on_error();
}

void AudioService::AudioOutputTask()
{
    for (;;) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] { return stopped_ || !playback_queue_.empty(); });
        if (stopped_) return;
        auto pcm = std::move(playback_queue_.front());
        playback_queue_.pop_front();
        output_in_flight_ = true;
        ready_.notify_all();
        lock.unlock();

        const bool written = audio_voice_write(pcm.data(), pcm.size(), callbacks_.output_volume()) == ESP_OK;
        lock.lock();
        output_in_flight_ = false;
        if (!written) {
            ready_.notify_all();
            lock.unlock();
            callbacks_.on_error();
            return;
        }
        callbacks_.on_playback();

        const bool drained = MarkPlaybackDrainedLocked();
        ready_.notify_all();
        lock.unlock();
        if (drained) callbacks_.on_playback_drained();
    }
}

void AudioService::OpusCodecTask()
{
    uint32_t encoder_generation = 0;
    for (;;) {
        std::unique_lock lock(mutex_);
        ready_.wait(lock, [this] {
            return stopped_ || !encode_queue_.empty() || (!decode_queue_.empty() && !playback_queue_.full());
        });
        if (stopped_) return;
        if (!decode_queue_.empty() && !playback_queue_.full()) {
            auto packet = std::move(decode_queue_.front());
            decode_queue_.pop_front();
            decode_in_flight_ = true;
            const auto generation = playback_generation_;
            const bool reset = std::exchange(reset_decoder_, false);
            lock.unlock();
            std::vector<int16_t> pcm;
            const bool decoded = Decode(*packet, reset, pcm);
            lock.lock();
            const bool current = !stopped_ && generation == playback_generation_;
            if (decoded && !pcm.empty() && current) playback_queue_.push_back(std::move(pcm));
            decode_in_flight_ = false;
            const bool drained = MarkPlaybackDrainedLocked();
            ready_.notify_all();
            lock.unlock();
            if (!decoded && current) {
                callbacks_.on_error();
                return;
            }
            if (drained) callbacks_.on_playback_drained();
            lock.lock();
        }
        if (stopped_) return;
        if (!encode_queue_.empty()) {
            auto frame = std::move(encode_queue_.front());
            encode_queue_.pop_front();
            lock.unlock();
            if (encoder_generation != frame.generation) {
                if (esp_opus_enc_reset(encoder_) != ESP_AUDIO_ERR_OK) break;
                encoder_generation = frame.generation;
            }
            auto packet = Encode(frame);
            if (!packet) break;
            lock.lock();
            if (!stopped_ && frame.generation == input_generation_ && !packet->payload.empty()) {
                if (send_queue_.full()) send_queue_.pop_front();
                send_queue_.push_back(std::move(packet));
                lock.unlock();
                callbacks_.on_send_queue_available();
            }
        }
    }
    callbacks_.on_error();
}

std::unique_ptr<AudioStreamPacket> AudioService::Encode(CaptureFrame& frame)
{
    auto packet = std::make_unique<AudioStreamPacket>();
    packet->frame_duration = OPUS_FRAME_DURATION_MS;
    packet->sample_rate = uplink_hz;
    packet->timestamp = esp_timer_get_time() / 1000;
    packet->payload.resize(encoded_capacity_);
    esp_audio_enc_in_frame_t input{};
    input.buffer = reinterpret_cast<uint8_t*>(frame.pcm.data());
    input.len = encoder_bytes_;
    esp_audio_enc_out_frame_t output{};
    output.buffer = packet->payload.data();
    output.len = packet->payload.size();
    if (esp_opus_enc_process(encoder_, &input, &output) != ESP_AUDIO_ERR_OK) return {};
    packet->payload.resize(output.encoded_bytes);
    return packet;
}

bool AudioService::SetDecodeSampleRate(int rate, int duration)
{
    if (decoder_ && rate == decoder_hz_ && duration == decoder_ms_) return true;
    if (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) return false;
    const auto frame_duration = FrameDuration(duration);
    if (frame_duration == ESP_OPUS_DEC_FRAME_DURATION_INVALID) return false;
    if (decoder_) esp_opus_dec_close(decoder_);
    if (output_resampler_) esp_ae_rate_cvt_close(output_resampler_);
    decoder_ = nullptr;
    output_resampler_ = nullptr;
    esp_opus_dec_cfg_t config{.sample_rate = static_cast<uint32_t>(rate), .channel = 1,
                             .frame_duration = frame_duration, .self_delimited = false};
    if (esp_opus_dec_open(&config, sizeof(config), &decoder_) != ESP_AUDIO_ERR_OK) return false;
    if (rate != BOARD_AUDIO_VOICE_HZ) {
        auto resampler = RateConfig(rate, BOARD_AUDIO_VOICE_HZ);
        if (esp_ae_rate_cvt_open(&resampler, &output_resampler_) != ESP_AE_ERR_OK) return false;
    }
    decoder_hz_ = rate;
    decoder_ms_ = duration;
    return true;
}

bool AudioService::Decode(AudioStreamPacket& packet, bool reset, std::vector<int16_t>& pcm)
{
    if (!SetDecodeSampleRate(packet.sample_rate, packet.frame_duration)) return false;
    if (reset && (esp_opus_dec_reset(decoder_) != ESP_AUDIO_ERR_OK ||
                  (output_resampler_ && esp_ae_rate_cvt_reset(output_resampler_) != ESP_AE_ERR_OK))) return false;
    pcm.resize(decoder_hz_ * 120 / 1000);
    esp_audio_dec_in_raw_t input{};
    input.buffer = packet.payload.data();
    input.len = packet.payload.size();
    esp_audio_dec_out_frame_t output{};
    output.buffer = reinterpret_cast<uint8_t*>(pcm.data());
    output.len = pcm.size() * sizeof(int16_t);
    esp_audio_dec_info_t info{};
    if (esp_opus_dec_decode(decoder_, &input, &output, &info) != ESP_AUDIO_ERR_OK) return false;
    pcm.resize(output.decoded_size / sizeof(int16_t));
    if (output_resampler_ && !pcm.empty()) {
        std::vector<int16_t> resampled;
        if (!Resample(output_resampler_, pcm, resampled)) return false;
        pcm.swap(resampled);
    }
    return true;
}

bool AudioService::PushPacketToDecodeQueue(std::unique_ptr<AudioStreamPacket>& packet)
{
    const std::lock_guard lock(mutex_);
    if (stopped_ || decode_queue_.full()) return false;
    playback_drained_notified_ = false;
    decode_queue_.push_back(std::move(packet));
    ready_.notify_all();
    return true;
}

std::unique_ptr<AudioStreamPacket> AudioService::PopPacketFromSendQueue()
{
    const std::lock_guard lock(mutex_);
    if (send_queue_.empty()) return {};
    auto packet = std::move(send_queue_.front());
    send_queue_.pop_front();
    return packet;
}

bool AudioService::IsPlaybackIdle()
{
    const std::lock_guard lock(mutex_);
    return IsPlaybackDrainedLocked();
}

bool AudioService::IsPlaybackDrainedLocked() const
{
    return decode_queue_.empty() && playback_queue_.empty() && !decode_in_flight_ && !output_in_flight_;
}

bool AudioService::MarkPlaybackDrainedLocked()
{
    if (!IsPlaybackDrainedLocked() || playback_drained_notified_) return false;
    playback_drained_notified_ = true;
    return true;
}
