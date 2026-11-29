#include "voice.h"
#include "binding.h"
#include "audio_service.h"
#include "device_tools.h"
#include "protocol/mqtt_protocol.h"
#include "protocol/websocket_protocol.h"
#include "audio.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <deque>
#include <mutex>

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_network.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

namespace {
constexpr char tag[] = "XIAOZHI";
constexpr size_t max_packets = 80;
// AudioService has a separate 24 KiB Opus task.
constexpr size_t voice_stack_bytes = 16 * 1024;
struct Command {
    uint32_t session = 0;
    UiVoiceAction action = UI_VOICE_NONE;
};
struct Status {
    uint32_t session = 0;
    UiDialogue state = AI_IDLE;
    char code[UI_VOICE_CODE_SIZE]{};
};
std::mutex mailbox;
Command command;
bool page_open;
uint32_t page_generation;
Status status;
UiVoiceMessage* history;
uint32_t message_count;
std::deque<std::function<void()>> deferred;
std::atomic<unsigned> volume{50};
TaskHandle_t worker;
VoiceIdentity board_identity;

TickType_t elapsed(TickType_t since)
{
    return xTaskGetTickCount() - since;
}

void wait_ms(unsigned ms)
{
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ms));
}

Command current_command()
{
    const std::lock_guard lock(mailbox);
    return command;
}

bool active(uint32_t session)
{
    const auto current = current_command();
    return current.session == session && current.action != UI_VOICE_CANCEL;
}

bool page_active(uint32_t generation)
{
    const std::lock_guard lock(mailbox);
    return page_open && page_generation == generation;
}

bool take_action(uint32_t session, UiVoiceAction action)
{
    const std::lock_guard lock(mailbox);
    if (command.session != session || command.action != action) return false;
    command.action = UI_VOICE_NONE;
    return true;
}

void publish(uint32_t session, UiDialogue state, const std::string& code = {})
{
    const std::lock_guard lock(mailbox);
    if (command.session != session || command.action == UI_VOICE_CANCEL) return;
    if (status.session != session || status.state != state) {
        constexpr const char* names[] = {"idle", "connecting", "binding", "listening",
                                         "thinking", "reply", "offline", "error", "interrupted", "reply_timeout"};
        ESP_LOGI(tag, "Session %lu: %s", static_cast<unsigned long>(session), names[state]);
    }
    if (status.session != session) status = {};
    status.session = session;
    status.state = state;
    memset(status.code, 0, sizeof(status.code));
    memcpy(status.code, code.data(), std::min(code.size(), sizeof(status.code) - 1));
}

void publish_caption(uint32_t session, const std::string& text, bool assistant)
{
    const std::lock_guard lock(mailbox);
    if (status.session != session || command.session != session || command.action == UI_VOICE_CANCEL) return;
    auto& message = history[message_count % UI_VOICE_HISTORY_SIZE];
    message.assistant = assistant;
    memcpy(message.text, text.c_str(), text.size() + 1);
    ++message_count;
}

void run_deferred()
{
    std::deque<std::function<void()>> actions;
    {
        const std::lock_guard lock(mailbox);
        actions.swap(deferred);
    }
    for (auto& action : actions) action();
}

bool get_configuration(uint32_t session, VoiceIdentity& id, VoiceConfiguration& config)
{
    id = board_identity;
    const auto start = xTaskGetTickCount();
    // HTTPS certificate validation needs the clock set by the existing SNTP service.
    while (time(nullptr) < 1700000000 && active(session) && elapsed(start) < pdMS_TO_TICKS(15000)) wait_ms(250);
    bool waiting_for_binding = false;
    auto code_updated = xTaskGetTickCount();
    while (active(session)) {
        if (waiting_for_binding && elapsed(code_updated) > pdMS_TO_TICKS(300000)) return false;
        VoiceConfiguration fresh;
        if (!active(session) || !voice_configuration(id, fresh)) return false;
        config = std::move(fresh);
        if (config.activation_code.empty() && config.challenge.empty()) return true;
        if (!waiting_for_binding) {
            waiting_for_binding = true;
            code_updated = xTaskGetTickCount();
        }
        publish(session, AI_BINDING, config.activation_code);
        if (!active(session)) return false;
        if (!config.challenge.empty()) {
            const auto result = voice_activate(id, config.challenge);
            if (result == Activation::Bound) {
                publish(session, AI_CONNECTING);
                wait_ms(250);
                continue;
            }
        }
        wait_ms(2000);
    }
    return false;
}

enum class EventKind { Transcript, ReplyStart, Sentence, ReplyStop, Llm, Closed, Failed, Mcp };
struct Event {
    EventKind kind;
    std::string text;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> payload{nullptr, cJSON_Delete};
};

std::string caption_text(const cJSON* json)
{
    const auto* item = cJSON_GetObjectItemCaseSensitive(json, "text");
    if (!cJSON_IsString(item)) return {};
    const auto* value = item->valuestring;
    size_t length = strnlen(value, UI_VOICE_TEXT_SIZE);
    const bool truncated = length == UI_VOICE_TEXT_SIZE;
    if (truncated) {
        length -= sizeof("…");
        while ((static_cast<unsigned char>(value[length]) & 0xc0) == 0x80) --length;
    }
    std::string text(value, length);
    for (auto& ch : text) if (static_cast<unsigned char>(ch) < 32) ch = ' ';
    if (truncated) text += "…";
    const auto start = text.find_first_not_of(' ');
    return start == std::string::npos ? std::string{} : text.substr(start, text.find_last_not_of(' ') - start + 1);
}

class Inbox {
public:
    void event(EventKind kind, std::string text = {})
    {
        const std::lock_guard lock(mutex_);
        if (kind == EventKind::ReplyStart) discard_reply_ = false;
        if (discard_reply_ && (kind == EventKind::Sentence || kind == EventKind::ReplyStop)) return;
        const size_t limit = kind == EventKind::Sentence ? 12 : 16;
        if (events_.size() < limit) events_.push_back({kind, std::move(text)});
        xTaskNotifyGive(worker);
    }

    void mcp(const cJSON* payload, const cJSON* session)
    {
        const std::lock_guard lock(mutex_);
        if (events_.size() >= 16) return;
        Event request{.kind = EventKind::Mcp, .text = {}};
        if (cJSON_IsString(session)) request.text = session->valuestring;
        request.payload.reset(cJSON_Duplicate(payload, true));
        if (!request.payload) return;
        events_.push_back(std::move(request));
        xTaskNotifyGive(worker);
    }

    void audio(std::unique_ptr<AudioStreamPacket> packet)
    {
        const std::lock_guard lock(mutex_);
        if (discard_reply_ || packets_.size() >= max_packets) return;
        packets_.push_back(std::move(packet));
        xTaskNotifyGive(worker);
    }

    std::deque<Event> events()
    {
        std::deque<Event> output;
        const std::lock_guard lock(mutex_);
        output.swap(events_);
        return output;
    }

    std::unique_ptr<AudioStreamPacket> packet()
    {
        const std::lock_guard lock(mutex_);
        if (packets_.empty()) return {};
        auto output = std::move(packets_.front());
        packets_.pop_front();
        return output;
    }

    bool has_audio()
    {
        const std::lock_guard lock(mutex_);
        return !packets_.empty();
    }

    void clear()
    {
        const std::lock_guard lock(mutex_);
        std::erase_if(events_, [](const Event& event) {
            return event.kind != EventKind::Mcp || !event.text.empty();
        });
        packets_.clear();
        discard_reply_ = false;
    }

    void discard_reply()
    {
        const std::lock_guard lock(mutex_);
        discard_reply_ = true;
        packets_.clear();
        std::erase_if(events_, [](const Event& event) {
            return event.kind == EventKind::Sentence || event.kind == EventKind::ReplyStop;
        });
    }

private:
    std::mutex mutex_;
    std::deque<Event> events_;
    std::deque<std::unique_ptr<AudioStreamPacket>> packets_;
    bool discard_reply_ = false;
};

void attach(Protocol& protocol, Inbox& inbox)
{
    protocol.OnIncomingAudio([&inbox](auto packet) { inbox.audio(std::move(packet)); });
    protocol.OnIncomingJson([&inbox](const cJSON* json) {
        const auto* type = cJSON_GetObjectItemCaseSensitive(json, "type");
        if (!cJSON_IsString(type)) return;
        if (strcmp(type->valuestring, "error") == 0) {
            inbox.event(EventKind::Failed);
        } else if (strcmp(type->valuestring, "llm") == 0) {
            inbox.event(EventKind::Llm);
        } else if (strcmp(type->valuestring, "stt") == 0) {
            inbox.event(EventKind::Transcript, caption_text(json));
        } else if (strcmp(type->valuestring, "mcp") == 0) {
            const auto* payload = cJSON_GetObjectItemCaseSensitive(json, "payload");
            if (cJSON_IsObject(payload)) inbox.mcp(payload, cJSON_GetObjectItemCaseSensitive(json, "session_id"));
        } else if (strcmp(type->valuestring, "tts") == 0) {
            const auto* state = cJSON_GetObjectItemCaseSensitive(json, "state");
            if (!cJSON_IsString(state)) return;
            if (strcmp(state->valuestring, "start") == 0) inbox.event(EventKind::ReplyStart);
            else if (strcmp(state->valuestring, "stop") == 0) inbox.event(EventKind::ReplyStop);
            else if (strcmp(state->valuestring, "sentence_start") == 0) {
                auto text = caption_text(json);
                if (!text.empty()) inbox.event(EventKind::Sentence, std::move(text));
            }
        }
    });
    protocol.OnAudioChannelClosed([&inbox] { inbox.event(EventKind::Closed); });
    protocol.OnDisconnected([&inbox] { inbox.event(EventKind::Failed); });
    protocol.OnNetworkError([&inbox](const std::string&) { inbox.event(EventKind::Failed); });
}

void handle_mcp(Protocol& protocol, const Event& event, uint32_t session)
{
    if ((!event.text.empty() && (!session || event.text != protocol.session_id())) ||
        (session && !active(session))) return;
    const auto response = device_tools_handle(event.payload.get(), session);
    if (!response.empty() && (!session || active(session))) protocol.SendMcpMessage(response, event.text);
}

class AudioClaim {
public:
    ~AudioClaim() { if (held_) audio_voice_end(); }
    bool start(uint32_t session)
    {
        const auto since = xTaskGetTickCount();
        while (active(session) && elapsed(since) < pdMS_TO_TICKS(2000)) {
            const auto result = audio_voice_begin();
            if (result == ESP_OK) return held_ = true;
            if (result != ESP_ERR_TIMEOUT) return false;
            wait_ms(25);
        }
        return false;
    }

private:
    bool held_ = false;
};

enum class Attempt { Unavailable, Completed, Interrupted, ReplyTimeout };

Attempt exchange(uint32_t session, Protocol& protocol, Inbox& inbox)
{
    AudioClaim claim;
    std::atomic_bool audio_error{false}, first_output{false}, playback_drained{true}, wake_detected{false};
    AudioService audio;
    if (!claim.start(session) || !audio.Start({
        .on_send_queue_available = [] { xTaskNotifyGive(worker); },
        .on_playback = [&first_output] {
            if (!first_output.exchange(true)) xTaskNotifyGive(worker);
        },
        .on_playback_drained = [&playback_drained] {
            playback_drained.store(true);
            xTaskNotifyGive(worker);
        },
        .on_wake_word = [&wake_detected] {
            wake_detected.store(true);
            xTaskNotifyGive(worker);
        },
        .on_error = [&audio_error] {
            audio_error.store(true);
            xTaskNotifyGive(worker);
        },
        .output_volume = [] { return volume.load(); },
    })) return Attempt::Interrupted;
    if (!protocol.SendStartListening(kListeningModeAutoStop)) return Attempt::Interrupted;
    audio.SetCapture(VoiceCapture::Speech);
    UiDialogue state = AI_LISTEN;
    publish(session, state);
    auto changed = xTaskGetTickCount();
    TickType_t tail_started = 0;
    bool reply_tail = false, wake_reply = false;
    bool finished = false, closed = false, played_reply = false;
    std::string reply_sentence;
    std::unique_ptr<AudioStreamPacket> pending;
    const auto change = [&](UiDialogue next) {
        state = next;
        changed = xTaskGetTickCount();
        audio.SetCapture(next == AI_LISTEN ? VoiceCapture::Speech : VoiceCapture::Off);
        publish(session, next);
    };
    const auto resume = [&] {
        if (!protocol.SendStartListening(kListeningModeAutoStop)) return false;
        finished = played_reply = false;
        reply_tail = false;
        wake_reply = false;
        reply_sentence.clear();
        first_output.store(false);
        playback_drained.store(true);
        change(AI_LISTEN);
        return true;
    };
    while (active(session)) {
        if (audio_error.load()) return Attempt::Interrupted;
        run_deferred();
        protocol.ProcessPending();
        for (auto& event : inbox.events()) {
            switch (event.kind) {
            case EventKind::Transcript:
                if (state != AI_REPLY && !event.text.empty()) {
                    ESP_LOGI(tag, "Speech recognized bytes=%u", static_cast<unsigned>(event.text.size()));
                    publish_caption(session, event.text, false);
                    if (state == AI_LISTEN) change(AI_THINK);
                }
                break;
            case EventKind::ReplyStart:
                finished = false;
                if (reply_tail) audio.CancelWakeTail();
                reply_tail = false;
                // TTS start can arrive with the transcript. Keep the display
                // on thinking until decoded speech is sent to the speaker.
                if (state == AI_LISTEN) change(AI_THINK);
                state = AI_REPLY;
                if (!wake_reply) audio.SetCapture(VoiceCapture::WakeWord);
                changed = xTaskGetTickCount();
                break;
            case EventKind::Sentence:
                reply_sentence = std::move(event.text);
                if (played_reply) publish_caption(session, reply_sentence, true);
                break;
            case EventKind::ReplyStop:
                if (state == AI_REPLY) finished = true;
                break;
            case EventKind::Llm:
                if (wake_reply) ESP_LOGI(tag, "Wake reply LLM event received");
                break;
            case EventKind::Closed:
                closed = true;
                break;
            case EventKind::Failed:
                return Attempt::Interrupted;
            case EventKind::Mcp:
                if (!closed) handle_mcp(protocol, event, session);
                break;
            }
        }
        const bool finish_requested = take_action(session, UI_VOICE_FINISH);
        const bool touch_interrupt = take_action(session, UI_VOICE_INTERRUPT);
        const bool wake_interrupt = wake_detected.exchange(false);
        if (state == AI_LISTEN) {
            // Auto-stop lets the server detect the end of speech or close the session.
            if (closed) return Attempt::Completed;
            if (!protocol.IsAudioChannelOpened()) {
                return protocol.IsTimeout() ? Attempt::Completed : Attempt::Interrupted;
            }
            while (active(session)) {
                auto packet = audio.PopPacketFromSendQueue();
                if (!packet) break;
                if (!protocol.SendAudio(std::move(packet))) return Attempt::Interrupted;
            }
            if (!active(session)) break;
            if (finish_requested) {
                if (!protocol.SendStopListening()) return Attempt::Interrupted;
                ESP_LOGI(tag, "Manual end of speech sent");
                change(AI_THINK);
            }
        } else if (state == AI_REPLY) {
            if (touch_interrupt || wake_interrupt) {
                const char* source = wake_interrupt ? "wake_word" : "touch";
                if (wake_interrupt) ESP_LOGI(tag, "AFE wake detected: 你好小智 phase=%s", reply_tail ? "tail" : "playback");
                audio.SetCapture(VoiceCapture::Off);
                inbox.discard_reply();
                pending.reset();
                if (!reply_tail) {
                    protocol.SendAbortSpeaking(wake_interrupt ? kAbortReasonWakeWordDetected : kAbortReasonNone);
                    if (audio.DiscardPlayback() != ESP_OK) return Attempt::Interrupted;
                }
                if (!active(session)) break;
                if (closed || !protocol.IsAudioChannelOpened()) return Attempt::Completed;
                if (wake_interrupt) {
                    if (!protocol.SendWakeWordDetected("你好小智")) return Attempt::Interrupted;
                    finished = played_reply = reply_tail = false;
                    reply_sentence.clear();
                    first_output.store(false);
                    playback_drained.store(true);
                    wake_reply = true;
                    change(AI_THINK);
                    ESP_LOGI(tag, "Wake request sent to Xiaozhi");
                    continue;
                }
                if (!resume()) return Attempt::Interrupted;
                ESP_LOGI(tag, "Reply interrupted source=%s; listening resumed", source);
                continue;
            }
            if (!played_reply && first_output.load()) {
                played_reply = true;
                if (!reply_sentence.empty()) publish_caption(session, reply_sentence, true);
                publish(session, AI_REPLY);
                ESP_LOGI(tag, "%s", wake_reply ? "Wake reply audio written to ES8311" :
                    "First reply audio written to ES8311");
            }
            while (active(session)) {
                if (!pending) pending = inbox.packet();
                if (!pending) break;
                if (reply_tail) {
                    audio.CancelWakeTail();
                    reply_tail = false;
                }
                playback_drained.store(false);
                if (!audio.PushPacketToDecodeQueue(pending)) break;
                changed = xTaskGetTickCount();
            }
            if ((finished || closed) && !pending && !inbox.has_audio() &&
                playback_drained.load() && audio.IsPlaybackIdle()) {
                if (!played_reply && closed) return Attempt::Completed;
                if (played_reply) {
                    if (!active(session)) break;
                    if (closed || !protocol.IsAudioChannelOpened()) return Attempt::Completed;
                    if (!reply_tail) {
                        if (audio_voice_drain() != ESP_OK) return Attempt::Interrupted;
                        // MQTT control and UDP audio arrive on separate callbacks.
                        run_deferred();
                        if (inbox.has_audio()) continue;
                        if (!active(session)) break;
                        reply_tail = audio.BeginWakeTail();
                        tail_started = xTaskGetTickCount();
                        if (reply_tail) ESP_LOGI(tag, "Playback drained; wake tail started");
                    }
                    if (!reply_tail || elapsed(tail_started) >= pdMS_TO_TICKS(voice_wake_tail_ms)) {
                        if (wake_detected.load()) continue;
                        take_action(session, UI_VOICE_FINISH);
                        const bool was_wake_reply = wake_reply;
                        if (!resume()) return Attempt::Interrupted;
                        ESP_LOGI(tag, "%s", was_wake_reply ? "Wake reply drained; listening resumed" :
                            "Reply playback drained; listening resumed");
                        continue;
                    }
                }
            }
            if (elapsed(changed) > pdMS_TO_TICKS(20000)) {
                ESP_LOGW(tag, "Reply timed out waiting for audio or playback completion");
                return Attempt::ReplyTimeout;
            }
        } else {
            if (closed) return Attempt::Completed;
            if (wake_reply && elapsed(changed) > pdMS_TO_TICKS(7000)) {
                inbox.discard_reply();
                ESP_LOGW(tag, "Wake reply timed out; resuming listening");
                if (!resume()) return Attempt::Interrupted;
                continue;
            }
            if (elapsed(changed) > pdMS_TO_TICKS(20000)) {
                ESP_LOGW(tag, "Reply timed out waiting for TTS start");
                return Attempt::ReplyTimeout;
            }
        }
        wait_ms(20);
    }
    if (state == AI_REPLY && !reply_tail) {
        protocol.SendAbortSpeaking(kAbortReasonNone);
        ESP_LOGI(tag, "Reply interrupted; closing audio session");
    }
    return Attempt::Completed;
}

Attempt connect_and_exchange(uint32_t session, Protocol& connection, Inbox& inbox)
{
    inbox.clear();
    if (!active(session)) return Attempt::Unavailable;
    if (!connection.OpenAudioChannel()) {
        connection.CloseAudioChannel(false);
        return Attempt::Unavailable;
    }
    const auto result = active(session) ? exchange(session, connection, inbox) : Attempt::Completed;
    connection.CloseAudioChannel();
    return result;
}

void run_page(uint32_t generation)
{
    // Transport callbacks must finish before the page's inbox is destroyed.
    Inbox inbox;
    VoiceIdentity identity;
    VoiceConfiguration config;
    std::unique_ptr<MqttProtocol> mqtt;
    const auto prepare_mqtt = [&] {
        if (mqtt || config.mqtt.endpoint.empty() || config.mqtt.publish_topic.empty()) return;
        mqtt = std::make_unique<MqttProtocol>(config.mqtt);
        attach(*mqtt, inbox);
        if (!mqtt->Start()) mqtt.reset();
    };

    // Wait for the existing Wi-Fi clock service before verifying the HTTPS certificate.
    const auto opened_at = xTaskGetTickCount();
    while (time(nullptr) < 1700000000 && page_active(generation) &&
        current_command().action != UI_VOICE_START && elapsed(opened_at) < pdMS_TO_TICKS(12000)) wait_ms(250);
    // Establish the control connection on entry without opening the microphone.
    identity = board_identity;
    bool configured = page_active(generation) && time(nullptr) >= 1700000000 &&
                      voice_configuration(identity, config) &&
                      config.activation_code.empty() && config.challenge.empty();
    if (configured && page_active(generation)) prepare_mqtt();

    uint32_t handled = 0;
    while (page_active(generation)) {
        run_deferred();
        if (mqtt) {
            for (const auto& event : inbox.events()) {
                if (event.kind == EventKind::Mcp) handle_mcp(*mqtt, event, 0);
            }
        }
        const auto next = current_command();
        if (!page_active(generation)) break;
        if (next.action != UI_VOICE_START || next.session == handled) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        const uint32_t session = handled = next.session;
        Attempt result = Attempt::Unavailable;
        if (!configured) configured = get_configuration(session, identity, config);
        if (configured && active(session)) {
            publish(session, AI_CONNECTING);
            prepare_mqtt();
            if (mqtt) result = connect_and_exchange(session, *mqtt, inbox);
            if (result == Attempt::Unavailable && active(session) && !config.websocket.url.empty()) {
                Inbox websocket_inbox;
                WebsocketProtocol websocket(config.websocket, identity);
                attach(websocket, websocket_inbox);
                result = connect_and_exchange(session, websocket, websocket_inbox);
            }
        }
        run_deferred();
        ESP_LOGI(tag, "Voice task stack remaining at low water: %u bytes",
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
        if (active(session)) {
            if (result == Attempt::Unavailable) {
                mqtt.reset();
                configured = false;
            }
            switch (result) {
            case Attempt::Unavailable: publish(session, AI_ERROR); break;
            case Attempt::Completed: publish(session, AI_IDLE); break;
            case Attempt::Interrupted: publish(session, AI_INTERRUPTED); break;
            case Attempt::ReplyTimeout: publish(session, AI_REPLY_TIMEOUT); break;
            }
        }
    }
}

void voice_task(void*)
{
    for (;;) {
        uint32_t generation = 0;
        bool open;
        {
            const std::lock_guard lock(mailbox);
            generation = page_generation;
            open = page_open;
        }
        if (open) run_page(generation);
        else ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
}
}

NetworkInterface& voice_network()
{
    static EspNetwork network;
    return network;
}

void voice_defer(std::function<void()> action)
{
    const std::lock_guard lock(mailbox);
    if (deferred.size() < 16) deferred.push_back(std::move(action));
    xTaskNotifyGive(worker);
}

esp_err_t voice_init(void)
{
    // Generate and persist the UUID on the calling task's internal stack.
    // The network task has no flash writes and uses PSRAM to leave DMA RAM for the camera.
    if (!voice_identity(board_identity)) return ESP_FAIL;
    prepare_voice_wake_model();
    history = static_cast<UiVoiceMessage*>(heap_caps_calloc(UI_VOICE_HISTORY_SIZE,
        sizeof(*history), MALLOC_CAP_SPIRAM));
    if (!history) return ESP_ERR_NO_MEM;
    if (xTaskCreateWithCaps(voice_task, "xiaozhi", voice_stack_bytes, nullptr, 5,
        &worker, MALLOC_CAP_SPIRAM) == pdPASS) return ESP_OK;
    heap_caps_free(history);
    history = nullptr;
    return ESP_ERR_NO_MEM;
}

void voice_page(bool open)
{
    const std::lock_guard lock(mailbox);
    if (page_open == open) return;
    page_open = open;
    ++page_generation;
    command = {};
    if (worker) xTaskNotifyGive(worker);
}

void voice_command(uint32_t session, UiVoiceAction action)
{
    const std::lock_guard lock(mailbox);
    command = {.session = session, .action = action};
    if (worker) {
        xTaskNotifyGive(worker);
    } else {
        status = {.session = session, .state = AI_ERROR, .code = {}};
    }
}

void voice_volume(unsigned percent)
{
    volume.store(percent);
}

bool voice_status(uint32_t session, UiDialogue *state, char code[UI_VOICE_CODE_SIZE])
{
    const std::lock_guard lock(mailbox);
    if (status.session != session) return false;
    *state = status.state;
    memcpy(code, status.code, sizeof(status.code));
    return true;
}

uint32_t voice_message_cursor(void)
{
    const std::lock_guard lock(mailbox);
    return message_count;
}

bool voice_read_message(uint32_t *cursor, UiVoiceMessage *message)
{
    const std::lock_guard lock(mailbox);
    const uint32_t pending = message_count - *cursor;
    if (!pending) return false;
    if (pending > UI_VOICE_HISTORY_SIZE) *cursor = message_count - UI_VOICE_HISTORY_SIZE;
    *message = history[*cursor % UI_VOICE_HISTORY_SIZE];
    ++*cursor;
    return true;
}
