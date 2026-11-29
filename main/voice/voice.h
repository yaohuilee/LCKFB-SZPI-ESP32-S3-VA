#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    AI_IDLE, AI_CONNECTING, AI_BINDING, AI_LISTEN, AI_THINK, AI_REPLY, AI_OFFLINE, AI_ERROR,
    AI_INTERRUPTED, AI_REPLY_TIMEOUT,
} UiDialogue;
typedef enum { UI_VOICE_NONE, UI_VOICE_START, UI_VOICE_FINISH, UI_VOICE_INTERRUPT, UI_VOICE_CANCEL } UiVoiceAction;
enum { UI_VOICE_CODE_SIZE = 13, UI_VOICE_TEXT_SIZE = 241, UI_VOICE_HISTORY_SIZE = 16 };
typedef struct {
    bool assistant;
    char text[UI_VOICE_TEXT_SIZE];
} UiVoiceMessage;

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t voice_init(void);
void voice_page(bool open);
void voice_command(uint32_t session, UiVoiceAction action);
void voice_volume(unsigned volume);
bool voice_status(uint32_t session, UiDialogue *state, char code[UI_VOICE_CODE_SIZE]);
uint32_t voice_message_cursor(void);
bool voice_read_message(uint32_t *cursor, UiVoiceMessage *message);

#ifdef __cplusplus
}
#endif
