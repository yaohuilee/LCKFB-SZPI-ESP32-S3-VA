#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    BT_DEVICE_LIMIT = 12,
    BT_NAME_SIZE = 48,
};

typedef struct {
    uint8_t addr[6];
    uint8_t type;
    int8_t rssi;
    char name[BT_NAME_SIZE];
    bool saved;
} bt_device_t;

typedef enum {
    BT_STARTING, BT_IDLE, BT_SCANNING, BT_CONNECTING, BT_PASSKEY,
    BT_CONNECTED, BT_DISCONNECTING, BT_FORGETTING, BT_FAILED, BT_UNAVAILABLE,
} bt_phase_t;

typedef struct {
    bt_phase_t phase;
    unsigned revision;
    uint32_t passkey;
    bool auto_waiting;
    bt_device_t active;
    size_t count;
    bt_device_t devices[BT_DEVICE_LIMIT];
} bt_view_t;

void bt_manager_start(void);
void bt_manager_snapshot(bt_view_t *view);
void bt_manager_scan(void);
void bt_manager_cancel_scan(void);
void bt_manager_connect(const bt_device_t *device);
void bt_manager_disconnect(void);
void bt_manager_forget(const bt_device_t *device);
