#include "reminder_schedule.h"

int64_t reminder_next_once(int64_t now, unsigned local_minute, unsigned start)
{
    const unsigned distance = (start + DAY_MINUTES - local_minute) % DAY_MINUTES;
    return now + (distance ? distance : DAY_MINUTES);
}

bool reminder_is_due(const reminder_t *item, int64_t now, unsigned local_minute)
{
    if (!item->enabled) return false;
    if (item->mode == REMINDER_ONCE) return now == item->once_minute;
    if (item->mode == REMINDER_DAILY) return local_minute == item->start;
    if (item->mode != REMINDER_INTERVAL || !item->step || item->start == item->end) return false;

    const unsigned elapsed = (local_minute + DAY_MINUTES - item->start) % DAY_MINUTES;
    const unsigned window = (item->end + DAY_MINUTES - item->start) % DAY_MINUTES;
    return elapsed <= window && elapsed % item->step == 0;
}
