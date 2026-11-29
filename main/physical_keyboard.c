#include "physical_keyboard.h"

#include <string.h>
#ifdef SZPI_LOCAL_FC
#include <stdatomic.h>
#endif

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static QueueHandle_t events;
static uint8_t previous[6];
static bool caps_lock;
#ifdef SZPI_LOCAL_FC
static atomic_uchar pad_state;

uint8_t physical_keyboard_pad_state(void)
{
    return atomic_load(&pad_state);
}

static void update_pad_state(const uint8_t *codes)
{
    static const uint8_t bindings[] = {
        [0x1d] = PAD_JUMP, [0x1b] = PAD_FIRE, [0x2b] = PAD_SELECT, [0x28] = PAD_START,
        [0x58] = PAD_START, [0x52] = PAD_UP, [0x51] = PAD_DOWN,
        [0x50] = PAD_LEFT, [0x4f] = PAD_RIGHT,
    };
    uint8_t held = 0;
    for (size_t i = 0; i < sizeof(previous); ++i) {
        if (codes[i] < sizeof(bindings)) held |= bindings[codes[i]];
    }
    atomic_store(&pad_state, held);
}
#endif

bool physical_keyboard_init(void)
{
    events = xQueueCreate(32, sizeof(physical_key_t));
    return events != NULL;
}

void physical_keyboard_reset(void)
{
    memset(previous, 0, sizeof(previous));
    caps_lock = false;
#ifdef SZPI_LOCAL_FC
    atomic_store(&pad_state, 0);
#endif
    if (events) xQueueReset(events);
}

static void send_key(uint8_t code, bool shift)
{
    static const char normal[] = "1234567890\r\x1b\b\t -=[]\\#;'\x60,./";
    static const char shifted[] = "!@#$%^&*()\r\x1b\b\t _+{}|~:\"~<>?";
    physical_key_t key = {.shift = shift};
    switch (code) {
    case 0x28: case 0x58: key.kind = KEY_ENTER; break;
    case 0x29: key.kind = KEY_ESCAPE; break;
    case 0x2a: key.kind = KEY_BACKSPACE; break;
    case 0x2b: key.kind = KEY_TAB; break;
    case 0x39: caps_lock = !caps_lock; return;
    case 0x4a: key.kind = KEY_HOME; break;
    case 0x4c: key.kind = KEY_DELETE; break;
    case 0x4d: key.kind = KEY_END; break;
    case 0x4f: key.kind = KEY_RIGHT; break;
    case 0x50: key.kind = KEY_LEFT; break;
    case 0x51: key.kind = KEY_DOWN; break;
    case 0x52: key.kind = KEY_UP; break;
    default:
        if (code >= 0x04 && code <= 0x1d) {
            key.character = (shift != caps_lock ? 'A' : 'a') + code - 0x04;
        } else if (code >= 0x1e && code <= 0x38) {
            key.character = (shift ? shifted : normal)[code - 0x1e];
        } else {
            return;
        }
        break;
    }
    xQueueSend(events, &key, 0);
}

void physical_keyboard_report(const uint8_t *report, size_t length)
{
    if (!events || (length != 7 && length != 8)) return;
    const uint8_t *codes = report + length - sizeof(previous);
    for (size_t i = 0; i < sizeof(previous); ++i) {
        if (codes[i] >= 1 && codes[i] <= 3) return; // HID rollover/error report.
    }
#ifdef SZPI_LOCAL_FC
    update_pad_state(codes);
#endif

    const bool shift = (report[0] & 0x22) != 0;
    // Ctrl, Alt, and GUI chords must not insert characters into secure fields.
    if (!(report[0] & 0xdd)) {
        for (size_t i = 0; i < sizeof(previous); ++i) {
            if (codes[i] && !memchr(previous, codes[i], sizeof(previous)) && !memchr(codes, codes[i], i)) {
                send_key(codes[i], shift);
            }
        }
    }
    memcpy(previous, codes, sizeof(previous));
}

bool physical_keyboard_read(physical_key_t *key)
{
    return events && xQueueReceive(events, key, 0) == pdTRUE;
}

