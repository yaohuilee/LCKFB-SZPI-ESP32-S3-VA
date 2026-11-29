#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    TIMER_READY,
    TIMER_RUNNING,
    TIMER_PAUSED,
    TIMER_FINISHED,
} timer_phase_t;

typedef struct {
    timer_phase_t phase;
    int64_t accumulated_us;
    int64_t started_us;
} timer_clock_t;

int64_t timer_clock_elapsed(const timer_clock_t *clock, int64_t now_us);
bool timer_clock_finish_at(timer_clock_t *clock, int64_t now_us, int64_t limit_us);
void timer_clock_start(timer_clock_t *clock, int64_t now_us);
void timer_clock_pause(timer_clock_t *clock, int64_t now_us);
