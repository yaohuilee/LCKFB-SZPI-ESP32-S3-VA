#include "protocol.h"


#include <esp_log.h>

#define TAG "Protocol"

void Protocol::AddClientCapabilities(cJSON* root, bool include_text_font) {
    (void)include_text_font;
    auto features = cJSON_AddObjectToObject(root, "features");
    if (features) {
        cJSON_AddBoolToObject(features, "udp_probe", true);
        cJSON_AddBoolToObject(features, "mcp", true);
        cJSON_AddBoolToObject(features, "mcp_20260728", true);
    }
}

void Protocol::OnIncomingJson(std::function<void(const cJSON* root)> callback) {
    on_incoming_json_ = callback;
}

void Protocol::OnIncomingAudio(
    std::function<void(std::unique_ptr<AudioStreamPacket> packet)> callback) {
    on_incoming_audio_ = callback;
}

void Protocol::OnAudioChannelOpened(std::function<void()> callback) {
    on_audio_channel_opened_ = callback;
}

void Protocol::OnAudioChannelClosed(std::function<void()> callback) {
    on_audio_channel_closed_ = callback;
}

void Protocol::OnNetworkError(std::function<void(const std::string& message)> callback) {
    on_network_error_ = callback;
}

void Protocol::OnConnected(std::function<void()> callback) { on_connected_ = callback; }

void Protocol::OnDisconnected(std::function<void()> callback) { on_disconnected_ = callback; }

void Protocol::SetError(const std::string& message) {
    error_occurred_ = true;
    if (on_network_error_ != nullptr) {
        on_network_error_(message);
    }
}

void Protocol::SetError(const std::string& message, const std::string& detail) {
    if (detail.empty()) {
        SetError(message);
        return;
    }
    SetError(message + "\n" + detail);
}

void Protocol::SendAbortSpeaking(AbortReason reason) {
    std::string message = "{\"session_id\":\"" + session_id_ + "\",\"type\":\"abort\"";
    if (reason == kAbortReasonWakeWordDetected) {
        message += ",\"reason\":\"wake_word_detected\"";
    }
    message += "}";
    SendText(message);
}

bool Protocol::SendWakeWordDetected(const std::string& wake_word) {
    std::string json = "{\"session_id\":\"" + session_id_ +
                       "\",\"type\":\"listen\",\"state\":\"detect\",\"text\":\"" + wake_word +
                       "\"}";
    return SendText(json);
}

bool Protocol::SendStartListening(ListeningMode mode) {
    std::string message = "{\"session_id\":\"" + session_id_ + "\"";
    message += ",\"type\":\"listen\",\"state\":\"start\"";
    if (mode == kListeningModeRealtime) {
        message += ",\"mode\":\"realtime\"";
    } else if (mode == kListeningModeAutoStop) {
        message += ",\"mode\":\"auto\"";
    } else {
        message += ",\"mode\":\"manual\"";
    }
    message += "}";
    return SendText(message);
}

bool Protocol::SendStopListening() {
    std::string message =
        "{\"session_id\":\"" + session_id_ + "\",\"type\":\"listen\",\"state\":\"stop\"}";
    return SendText(message);
}

void Protocol::SendMcpMessage(const std::string& payload, const std::string& routing_session) {
    std::string message = "{\"type\":\"mcp\",\"payload\":" + payload;
    if (!routing_session.empty()) {
        std::unique_ptr<cJSON, decltype(&cJSON_Delete)> id(cJSON_CreateString(routing_session.c_str()), cJSON_Delete);
        std::unique_ptr<char, decltype(&cJSON_free)> encoded(cJSON_PrintUnformatted(id.get()), cJSON_free);
        if (!encoded) return;
        message += ",\"session_id\":";
        message += encoded.get();
    }
    message += '}';
    SendText(message);
}

bool Protocol::IsTimeout() const {
    const int kTimeoutSeconds = 120;
    return xTaskGetTickCount() - last_incoming_time_.load() > pdMS_TO_TICKS(kTimeoutSeconds * 1000);
}
