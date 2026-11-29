#pragma once

// Session boundary for the vendored xiaozhi-esp32 v2.6.0 transports (4de00ae).

#include <functional>
#include <string>

class NetworkInterface;

inline constexpr int OPUS_FRAME_DURATION_MS = 60;

struct VoiceIdentity {
    std::string mac;
    std::string uuid;
    std::string serial;
    std::string configuration_body;
};

struct MqttSettings {
    std::string endpoint, client_id, username, password, publish_topic;
    int keepalive = 240;
};

struct WebsocketSettings {
    std::string url, token;
    int version = 1;
};

NetworkInterface& voice_network();
void voice_defer(std::function<void()> action);
