#pragma once

#include "face_tool.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { FACE_CONFIRM_FRAMES = 2 };

typedef struct {
    char confirmed[FACE_NAME_BYTES], candidate[FACE_NAME_BYTES];
    int16_t box[4];
    unsigned candidate_frames;
    int64_t candidate_us, last_seen_us, last_match_us;
    bool holding;
} face_stability_t;

// Returns a transition for the serial log, when the displayed identity changes or is held.
const char *face_stability_apply(face_stability_t *state, face_result_t *result, int64_t now_us);

#ifdef __cplusplus
}
#endif
