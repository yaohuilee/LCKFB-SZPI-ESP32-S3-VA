idf_component_register(SRCS "main.c" "ui_layout.c" "board.c" "ui_font.c" "audio.c" "preferences.c"
    "wifi_manager.c" "wifi_ui.c" "touch_keyboard.c" "wifi_name_font.c"
    "bt_manager.c" "bt_ui.c" "physical_keyboard.c" "bt_mouse.c" "radio.c" "radio_ui.c" "level_ui.c"
    "timer_clock.c" "timer_ui.c"
    "face_engine.cpp" "face_store.c" "face_ui.c" "face_stability.c"
    "voiceprint.c" "voiceprint_features.c"
    "network_time.c" "clock_ui.c"
    "reminders.c" "reminder_schedule.c" "reminders_ui.c"
    "system_status_ui.c"
    "voice_ui.c" "voice/voice.cc" "voice/binding.cc" "voice/audio_service.cc" "voice/device_tools.cc"
    "voice/protocol/protocol.cc" "voice/protocol/mqtt_protocol.cc" "voice/protocol/websocket_protocol.cc"
    INCLUDE_DIRS "." PRIV_INCLUDE_DIRS "voice"
    REQUIRES driver esp_lcd esp_timer nvs_flash esp_event esp_netif esp_wifi bt esp_hid esp_http_client
    PRIV_REQUIRES esp_app_format app_update bootloader_support esp_psram spi_flash esp_partition
        esp_driver_usb_serial_jtag efuse esp_security mbedtls json)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_23)

idf_component_get_property(esp_sr_dir espressif__esp-sr COMPONENT_DIR)
set(reminder_voice "${esp_sr_dir}/esp-tts/esp_tts_chinese/esp_tts_voice_data_xiaole.dat")
file(SIZE "${reminder_voice}" reminder_voice_size)
partition_table_get_partition_info(reminder_partition_size "--partition-name tts_voice" "size")
if(NOT reminder_partition_size OR reminder_voice_size GREATER reminder_partition_size)
    message(FATAL_ERROR "The tts_voice partition must hold the ESP-SR Xiaole voice set")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE REMINDER_MODEL_BYTES=${reminder_voice_size})
esptool_py_flash_to_partition(flash "tts_voice" "${reminder_voice}")

option(SZPI_LOCAL_FC "Include the two locally supplied FC cartridges" OFF)
if(SZPI_LOCAL_FC)
    include(local_fc.cmake)
endif()
