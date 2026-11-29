#pragma once

#include <stdint.h>

#ifdef __cplusplus
#include <string>
#include "cJSON.h"

std::string device_tools_handle(const cJSON* request, uint32_t session);
extern "C" {
#endif

void voice_device_tools_update(uint32_t session, unsigned brightness, unsigned volume,
    void (*apply)(unsigned, unsigned));

#ifdef __cplusplus
}
#endif
