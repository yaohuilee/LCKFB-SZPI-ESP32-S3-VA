#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { WIFI_LIST_MAX = 20, WIFI_SAVED_MAX = 8, WIFI_NAME_BYTES = 33, WIFI_PASS_BYTES = 65 };

typedef enum { NET_OPEN, NET_PERSONAL, NET_UNSUPPORTED } net_security_t;
typedef enum { NET_IDLE, NET_SCANNING, NET_JOINING, NET_ONLINE, NET_ERROR } net_stage_t;
typedef enum { NET_NO_ERROR, NET_SCAN_ERROR, NET_JOIN_ERROR, NET_AUTH_ERROR, NET_DHCP_ERROR,
    NET_STORE_ERROR, NET_PROFILES_FULL, NET_INIT_ERROR } net_error_t;

typedef struct {
    char name[WIFI_NAME_BYTES];
    uint8_t bssid[6];
    int8_t rssi;
    net_security_t security;
} net_ap_t;

typedef struct {
    net_ap_t nearby[WIFI_LIST_MAX];
    net_ap_t saved[WIFI_SAVED_MAX];
    unsigned nearby_count, saved_count;
    unsigned list_revision, revision;
    net_stage_t stage;
    net_error_t error;
    bool connected;
    char joined[WIFI_NAME_BYTES];
} net_snapshot_t;

void wifi_manager_start(void);
void wifi_snapshot(net_snapshot_t *out);
bool wifi_is_connected(void);
bool wifi_signal_dbm(int *rssi);
bool wifi_request_scan(void);
void wifi_cancel_scan(void);
bool wifi_request_join(const net_ap_t *ap, const char *password, bool use_saved);
bool wifi_request_forget(const net_ap_t *ap);

