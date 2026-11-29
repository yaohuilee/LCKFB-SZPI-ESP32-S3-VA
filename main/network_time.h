#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

typedef enum { CLOCK_ALIYUN, CLOCK_TENCENT } clock_source_t;
typedef enum { CLOCK_OFFLINE, CLOCK_SYNCING, CLOCK_SYNCED, CLOCK_WAITING, CLOCK_ERROR } clock_status_t;

void network_time_init(void);
void network_time_link(bool online);
bool network_time_select(clock_source_t source);
bool network_time_sync(void);
clock_source_t network_time_source(void);
const char *network_time_server(clock_source_t source);
clock_status_t network_time_status(void);
bool network_time_local(struct tm *local);
bool network_time_local_at(time_t now, struct tm *local);
void network_time_format(char *text, size_t size);
