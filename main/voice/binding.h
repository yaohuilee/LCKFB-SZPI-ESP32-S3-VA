#pragma once

#include "transport.h"

struct VoiceConfiguration {
    MqttSettings mqtt;
    WebsocketSettings websocket;
    std::string activation_code;
    std::string challenge;
};

bool voice_identity(VoiceIdentity& identity);
bool voice_configuration(const VoiceIdentity& id, VoiceConfiguration& config);
enum class Activation { Bound, Pending, Failed };
Activation voice_activate(const VoiceIdentity& id, const std::string& challenge);
