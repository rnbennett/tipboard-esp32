#include "backlight_policy.h"

bool backlight_in_off_hours(int hour, int start_hour, int end_hour)
{
    if (start_hour == end_hour) return false;
    if (start_hour > end_hour) {
        /* Wraps midnight, e.g. 22 -> 7 */
        return hour >= start_hour || hour < end_hour;
    }
    return hour >= start_hour && hour < end_hour;
}

uint8_t backlight_target_pct(bool time_valid, int hour,
                             int start_hour, int end_hour,
                             uint8_t day_pct, uint8_t wake_pct, bool woken)
{
    if (!time_valid || !backlight_in_off_hours(hour, start_hour, end_hour)) {
        return day_pct;
    }
    if (woken) {
        return wake_pct ? wake_pct : BACKLIGHT_WAKE_FALLBACK_PCT;
    }
    return 0;
}
