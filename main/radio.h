#pragma once

#include <stdbool.h>

typedef enum {
    RADIO_IDLE, RADIO_BUFFERING, RADIO_PLAYING, RADIO_OFFLINE, RADIO_FAILED,
} radio_state_t;

unsigned radio_station_count(void);
const char *radio_station_name(unsigned station);
const char *radio_station_key_name(unsigned station);
void radio_init(void);
void radio_start(unsigned station, unsigned volume);
void radio_stop(void);
void radio_set_volume(unsigned volume);
radio_state_t radio_state(void);
