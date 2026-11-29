#include "timer_clock.h"

int64_t timer_clock_elapsed(const timer_clock_t *clock, int64_t now_us)
{
    const int64_t running_us = clock->phase == TIMER_RUNNING ? now_us - clock->started_us : 0;
    return clock->accumulated_us + running_us;
}

bool timer_clock_finish_at(timer_clock_t *clock, int64_t now_us, int64_t limit_us)
{
    if (clock->phase != TIMER_RUNNING || timer_clock_elapsed(clock, now_us) < limit_us) return false;
    clock->accumulated_us = limit_us;
    clock->phase = TIMER_FINISHED;
    return true;
}

void timer_clock_start(timer_clock_t *clock, int64_t now_us)
{
    if (clock->phase == TIMER_RUNNING) return;
    if (clock->phase == TIMER_FINISHED) clock->accumulated_us = 0;
    clock->started_us = now_us;
    clock->phase = TIMER_RUNNING;
}

void timer_clock_pause(timer_clock_t *clock, int64_t now_us)
{
    if (clock->phase != TIMER_RUNNING) return;
    clock->accumulated_us = timer_clock_elapsed(clock, now_us);
    clock->phase = TIMER_PAUSED;
}
