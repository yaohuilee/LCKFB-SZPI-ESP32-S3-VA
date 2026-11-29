#include "binding.h"
#include "protocol/protocol.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string_view>

#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_crt_bundle.h"
#include "esp_efuse.h"
#include "esp_efuse_table.h"
#include "esp_flash.h"
#include "esp_hmac.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "nvs.h"

namespace {
constexpr char endpoint[] = "https://api.tenclass.net/xiaozhi/ota/";
constexpr char activate_endpoint[] = "https://api.tenclass.net/xiaozhi/ota/activate";
constexpr char version[] = "2.6.0";
constexpr char board[] = "lichuang-dev";
constexpr char tag[] = "XZ_BIND";
constexpr size_t max_response = 8192;
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;

template <size_t N>
std::string hex(const std::array<uint8_t, N>& bytes)
{
    constexpr char digits[] = "0123456789abcdef";
    std::string result(2 * N, '0');
    for (size_t i = 0; i < N; ++i) {
        result[2 * i] = digits[bytes[i] >> 4];
        result[2 * i + 1] = digits[bytes[i] & 15];
    }
    return result;
}

bool client_uuid(std::string& uuid)
{
    nvs_handle_t nvs;
    if (nvs_open("board", NVS_READWRITE, &nvs) != ESP_OK) return false;
    char saved[37];
    size_t size = sizeof(saved);
    auto result = nvs_get_str(nvs, "uuid", saved, &size);
    if (result == ESP_OK && size == sizeof(saved)) {
        uuid = saved;
    } else if (result == ESP_ERR_NVS_NOT_FOUND) {
        std::array<uint8_t, 16> random;
        esp_fill_random(random.data(), random.size());
        random[6] = (random[6] & 0x0f) | 0x40;
        random[8] = (random[8] & 0x3f) | 0x80;
        const auto digits = hex(random);
        uuid = digits.substr(0, 8) + "-" + digits.substr(8, 4) + "-" + digits.substr(12, 4) +
               "-" + digits.substr(16, 4) + "-" + digits.substr(20);
        result = nvs_set_str(nvs, "uuid", uuid.c_str());
        if (result == ESP_OK) result = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return result == ESP_OK && uuid.size() == 36;
}

std::string provisioned_serial()
{
    std::array<uint8_t, 32> serial{};
    if (esp_efuse_read_field_blob(ESP_EFUSE_USER_DATA, serial.data(), serial.size() * 8) != ESP_OK) return {};
    size_t length = 0;
    bool non_blank = false;
    for (; length < serial.size() && serial[length]; ++length) {
        if (serial[length] < ' ' || serial[length] > '~') return {};
        non_blank |= serial[length] != ' ';
    }
    for (size_t i = length; i < serial.size(); ++i) {
        if (serial[i]) return {};
    }
    return non_blank ? std::string(reinterpret_cast<const char*>(serial.data()), length) : std::string{};
}

std::string serialize(const cJSON* value)
{
    std::unique_ptr<char, decltype(&cJSON_free)> data(cJSON_PrintUnformatted(value), cJSON_free);
    return data ? data.get() : "";
}

std::string value_string(const cJSON* parent, const char* key)
{
    const auto* item = cJSON_GetObjectItemCaseSensitive(parent, key);
    return cJSON_IsString(item) ? item->valuestring : "";
}

int value_int(const cJSON* parent, const char* key, int fallback)
{
    const auto* item = cJSON_GetObjectItemCaseSensitive(parent, key);
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

int post(const char* url, const VoiceIdentity& id, const std::string& body, std::string& output)
{
    esp_http_client_config_t config{};
    config.url = url;
    config.timeout_ms = 12000;
    config.disable_auto_redirect = true;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.user_data = &output;
    config.event_handler = [](esp_http_client_event_t* event) -> esp_err_t {
        if (event->event_id != HTTP_EVENT_ON_DATA) return ESP_OK;
        auto& response = *static_cast<std::string*>(event->user_data);
        if (event->data_len < 0 || static_cast<size_t>(event->data_len) > max_response - response.size()) {
            return ESP_FAIL;
        }
        response.append(static_cast<const char*>(event->data), event->data_len);
        return ESP_OK;
    };
    auto http = esp_http_client_init(&config);
    if (!http) return -1;
    const std::string agent = std::string(board) + "/" + version;
    esp_http_client_set_method(http, HTTP_METHOD_POST);
    esp_http_client_set_header(http, "Device-Id", id.mac.c_str());
    esp_http_client_set_header(http, "Client-Id", id.uuid.c_str());
    esp_http_client_set_header(http, "Activation-Version", id.serial.empty() ? "1" : "2");
    if (!id.serial.empty()) esp_http_client_set_header(http, "Serial-Number", id.serial.c_str());
    esp_http_client_set_header(http, "User-Agent", agent.c_str());
    esp_http_client_set_header(http, "Accept-Language", "zh-CN");
    esp_http_client_set_header(http, "Content-Type", "application/json");
    esp_http_client_set_post_field(http, body.data(), body.size());
    const auto result = esp_http_client_perform(http);
    const int status = result == ESP_OK ? esp_http_client_get_status_code(http) : -1;
    if (result != ESP_OK) ESP_LOGW(tag, "HTTPS request failed: %s", esp_err_to_name(result));
    esp_http_client_cleanup(http);
    return status;
}

std::string query_body(const VoiceIdentity& id)
{
    Json root(cJSON_CreateObject(), cJSON_Delete);
    if (!root) return {};
    const auto app = esp_app_get_description();
    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    uint32_t flash = 0;
    esp_flash_get_size(nullptr, &flash);
    cJSON_AddNumberToObject(root.get(), "version", 2);
    cJSON_AddStringToObject(root.get(), "language", "zh-CN");
    cJSON_AddNumberToObject(root.get(), "flash_size", flash);
    cJSON_AddStringToObject(root.get(), "mac_address", id.mac.c_str());
    cJSON_AddStringToObject(root.get(), "uuid", id.uuid.c_str());
    cJSON_AddStringToObject(root.get(), "chip_model_name", CONFIG_IDF_TARGET);
    auto* chip_json = cJSON_AddObjectToObject(root.get(), "chip_info");
    cJSON_AddNumberToObject(chip_json, "model", chip.model);
    cJSON_AddNumberToObject(chip_json, "cores", chip.cores);
    cJSON_AddNumberToObject(chip_json, "revision", chip.revision);
    cJSON_AddNumberToObject(chip_json, "features", chip.features);
    auto* application = cJSON_AddObjectToObject(root.get(), "application");
    cJSON_AddStringToObject(application, "name", app->project_name);
    cJSON_AddStringToObject(application, "version", version);
    cJSON_AddStringToObject(application, "idf_version", app->idf_ver);
    auto* board_json = cJSON_AddObjectToObject(root.get(), "board");
    cJSON_AddStringToObject(board_json, "type", board);
    cJSON_AddStringToObject(board_json, "name", board);
    cJSON_AddStringToObject(board_json, "mac", id.mac.c_str());
    auto* ota = cJSON_AddObjectToObject(root.get(), "ota");
    if (const auto* running = esp_ota_get_running_partition()) cJSON_AddStringToObject(ota, "label", running->label);
    Protocol::AddClientCapabilities(cJSON_AddObjectToObject(root.get(), "protocol"), false);
    return serialize(root.get());
}
}

bool voice_identity(VoiceIdentity& id)
{
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK || !client_uuid(id.uuid)) return false;
    char address[18];
    snprintf(address, sizeof(address), "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    id.mac = address;
    id.serial = provisioned_serial();
    // The running partition lookup can disable the flash/PSRAM cache.
    // Collect these fixed fields on the same internal-stack task that creates the UUID.
    id.configuration_body = query_body(id);
    if (!id.configuration_body.empty()) {
        ESP_LOGI(tag, "Device identity prepared device_id=sta_mac client_id=nvs_uuid board=%s activation=%u",
            board, id.serial.empty() ? 1U : 2U);
    }
    return !id.configuration_body.empty();
}

bool voice_configuration(const VoiceIdentity& id, VoiceConfiguration& config)
{
    std::string response;
    if (id.configuration_body.empty()) return false;
    const int status = post(endpoint, id, id.configuration_body, response);
    if (status != 200) {
        ESP_LOGW(tag, "Configuration HTTP status %d", status);
        return false;
    }
    Json root(cJSON_ParseWithLength(response.c_str(), response.size() + 1), cJSON_Delete);
    if (!cJSON_IsObject(root.get())) return false;

    const auto* activation = cJSON_GetObjectItemCaseSensitive(root.get(), "activation");
    config.activation_code = value_string(activation, "code");
    config.challenge = value_string(activation, "challenge");
    if (config.activation_code.size() > 12 || config.activation_code.find_first_not_of("0123456789") != std::string::npos) {
        config.activation_code.clear();
    }
    if (config.challenge.size() > 256) return false;
    const auto* mqtt = cJSON_GetObjectItemCaseSensitive(root.get(), "mqtt");
    config.mqtt = {
        .endpoint = value_string(mqtt, "endpoint"),
        .client_id = value_string(mqtt, "client_id"),
        .username = value_string(mqtt, "username"),
        .password = value_string(mqtt, "password"),
        .publish_topic = value_string(mqtt, "publish_topic"),
        .keepalive = value_int(mqtt, "keepalive", 240),
    };
    const auto* websocket = cJSON_GetObjectItemCaseSensitive(root.get(), "websocket");
    config.websocket = {
        .url = value_string(websocket, "url"),
        .token = value_string(websocket, "token"),
        .version = value_int(websocket, "version", 1),
    };
    if (!config.websocket.url.starts_with("wss://") ||
        config.websocket.version < 1 || config.websocket.version > 3) config.websocket = {};
    ESP_LOGI(tag, "Configuration accepted binding=%s mqtt=%s wss=%s",
        config.activation_code.empty() && config.challenge.empty() ? "ready" : "required",
        config.mqtt.endpoint.empty() ? "no" : "yes", config.websocket.url.empty() ? "no" : "yes");
    return true;
}

Activation voice_activate(const VoiceIdentity& id, const std::string& challenge)
{
    std::string body = "{}";
    if (!id.serial.empty()) {
        std::array<uint8_t, 32> digest;
        if (esp_hmac_calculate(HMAC_KEY0, challenge.data(), challenge.size(), digest.data()) != ESP_OK) {
            return Activation::Failed;
        }
        Json root(cJSON_CreateObject(), cJSON_Delete);
        if (!root) return Activation::Failed;
        cJSON_AddStringToObject(root.get(), "algorithm", "hmac-sha256");
        cJSON_AddStringToObject(root.get(), "serial_number", id.serial.c_str());
        cJSON_AddStringToObject(root.get(), "challenge", challenge.c_str());
        cJSON_AddStringToObject(root.get(), "hmac", hex(digest).c_str());
        body = serialize(root.get());
        if (body.empty()) return Activation::Failed;
    }
    std::string response;
    switch (post(activate_endpoint, id, body, response)) {
    case 200: return Activation::Bound;
    case 202: return Activation::Pending;
    default: return Activation::Failed;
    }
}
