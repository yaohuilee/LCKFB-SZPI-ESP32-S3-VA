idf_component_register(SRCS "main.c" "ui_layout.c" "board.c" "ui_font.c" "audio.c" "preferences.c"
    "wifi_manager.c" "wifi_ui.c" "touch_keyboard.c" "wifi_name_font.c"
    "bt_manager.c" "bt_ui.c" "physical_keyboard.c" "bt_mouse.c" "radio.c" "radio_ui.c" "level_ui.c"
    "timer_clock.c" "timer_ui.c"
    "face_engine.cpp" "face_store.c" "face_ui.c" "face_stability.c"
    "voiceprint.c" "voiceprint_features.c"
    "voice_ui.c" "voice/voice.cc" "voice/binding.cc" "voice/audio_service.cc" "voice/device_tools.cc"
    "voice/protocol/protocol.cc" "voice/protocol/mqtt_protocol.cc" "voice/protocol/websocket_protocol.cc"
    INCLUDE_DIRS "." PRIV_INCLUDE_DIRS "voice"
    REQUIRES driver esp_lcd esp_timer nvs_flash esp_event esp_netif esp_wifi bt esp_hid esp_http_client
    PRIV_REQUIRES esp_app_format app_update spi_flash efuse esp_security mbedtls json)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_23)

