#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool bt_mouse_init(void);
void bt_mouse_reset(void);
bool bt_mouse_add_report(uint8_t map_index, uint8_t report_id, const uint8_t *map, size_t len);
void bt_mouse_report(uint8_t map_index, uint16_t report_id, const uint8_t *data, size_t len);
