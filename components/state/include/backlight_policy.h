#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Brightness used when the screen is woken by touch during off hours and the
 * configured dim_brightness is 0 (so a wake tap is never invisible). */
#define BACKLIGHT_WAKE_FALLBACK_PCT 15

/* True when `hour` (0-23) falls inside the off-hours window [start, end).
 * Handles windows that wrap midnight (e.g. 22 -> 7). start == end means the
 * window is disabled. */
bool backlight_in_off_hours(int hour, int start_hour, int end_hour);

/* Backlight percent the screen should show right now.
 *   time_valid  - false until NTP has synced; off hours are never applied then
 *   woken       - a touch woke the screen during off hours (temporary)
 * Off hours turn the backlight fully off (0); a wake shows wake_pct
 * (falling back to BACKLIGHT_WAKE_FALLBACK_PCT when wake_pct is 0).
 *
 * Pure — no ESP-IDF dependencies, unit-tested on the host (tools/hosttest/). */
uint8_t backlight_target_pct(bool time_valid, int hour,
                             int start_hour, int end_hour,
                             uint8_t day_pct, uint8_t wake_pct, bool woken);
