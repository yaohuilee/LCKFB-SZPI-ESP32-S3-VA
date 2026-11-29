#include "face_stability.h"

#include <string.h>

enum {
    ABSENCE_US = 650000,
    UNKNOWN_US = 2000000,
    CONFIRM_GAP_US = 1250000,
};

static bool boxes_overlap(const int16_t a[4], const int16_t b[4])
{
    const int left = LV_MAX(a[0], b[0]);
    const int top = LV_MAX(a[1], b[1]);
    const int right = LV_MIN(a[2], b[2]);
    const int bottom = LV_MIN(a[3], b[3]);
    if (left >= right || top >= bottom) return false;
    const int overlap = (right - left) * (bottom - top);
    const int area = (a[2] - a[0]) * (a[3] - a[1]) + (b[2] - b[0]) * (b[3] - b[1]);
    return overlap * 5 >= area - overlap;
}

const char *face_stability_apply(face_stability_t *state, face_result_t *result, int64_t now_us)
{
    const bool visible = result->has_box && (result->status == FACE_MATCH || result->status == FACE_UNKNOWN);
    const bool matched = visible && result->status == FACE_MATCH;
    const char *event = NULL;

    if (result->status == FACE_MULTIPLE || result->status == FACE_MODEL_ERROR ||
        result->status == FACE_CAMERA_ERROR || result->status == FACE_EMPTY_LIBRARY) {
        if (state->confirmed[0]) event = result->status == FACE_MULTIPLE ? "cleared reason=multiple" : "cleared reason=unavailable";
        *state = (face_stability_t){0};
        return event;
    }

    if (state->confirmed[0]) {
        if (!visible && now_us - state->last_seen_us >= ABSENCE_US) event = "cleared reason=no_face";
        else if (visible && !boxes_overlap(state->box, result->box)) event = "cleared reason=track_changed";
        else if (matched && strcmp(state->confirmed, result->match)) event = "cleared reason=different_match";
        else if (visible && !matched && now_us - state->last_match_us >= UNKNOWN_US) event = "cleared reason=unconfirmed";
        if (event) *state = (face_stability_t){0};
    }

    if (state->confirmed[0]) {
        if (visible) {
            memcpy(state->box, result->box, sizeof(state->box));
            state->last_seen_us = now_us;
        }
        if (matched) {
            state->last_match_us = now_us;
            if (state->holding) event = "recovered";
        } else if (!state->holding) {
            event = visible ? "held reason=unconfirmed" : "held reason=no_face";
        }
        state->holding = !matched;
        result->status = FACE_MATCH;
        memcpy(result->match, state->confirmed, sizeof(result->match));
        return event;
    }

    if (!matched) {
        state->candidate_frames = 0;
        if (result->status == FACE_MATCH) result->status = FACE_UNKNOWN;
        return event;
    }

    const bool consecutive = state->candidate_frames && now_us - state->candidate_us <= CONFIRM_GAP_US &&
        !strcmp(state->candidate, result->match) && boxes_overlap(state->box, result->box);
    state->candidate_frames = consecutive ? state->candidate_frames + 1 : 1;
    state->candidate_us = now_us;
    memcpy(state->candidate, result->match, sizeof(state->candidate));
    memcpy(state->box, result->box, sizeof(state->box));
    if (state->candidate_frames < FACE_CONFIRM_FRAMES) {
        result->status = FACE_CHECKING;
        return event;
    }

    memcpy(state->confirmed, result->match, sizeof(state->confirmed));
    state->last_seen_us = state->last_match_us = now_us;
    return "confirmed";
}
