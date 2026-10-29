/* Host unit test for the pure off-hours backlight policy. Builds with native gcc
 * (no ESP-IDF), so the logic can be exercised off-target. See Makefile. */
#include "backlight_policy.h"
#include <stdio.h>

static int fails = 0;

#define CHECK(expr, expect) do {                                             \
    int got = (int)(expr);                                                   \
    if (got != (int)(expect)) {                                              \
        printf("FAIL: %s = %d, expected %d\n", #expr, got, (int)(expect));   \
        fails++;                                                             \
    } else {                                                                 \
        printf("ok:   %s = %d\n", #expr, got);                               \
    }                                                                        \
} while (0)

int main(void)
{
    /* Window that wraps midnight: 22:00 -> 07:00 */
    CHECK(backlight_in_off_hours(22, 22, 7), 1);
    CHECK(backlight_in_off_hours(23, 22, 7), 1);
    CHECK(backlight_in_off_hours(0, 22, 7), 1);
    CHECK(backlight_in_off_hours(6, 22, 7), 1);
    CHECK(backlight_in_off_hours(7, 22, 7), 0);   /* end is exclusive */
    CHECK(backlight_in_off_hours(21, 22, 7), 0);
    CHECK(backlight_in_off_hours(12, 22, 7), 0);

    /* Same-day window: 01:00 -> 05:00 */
    CHECK(backlight_in_off_hours(1, 1, 5), 1);
    CHECK(backlight_in_off_hours(4, 1, 5), 1);
    CHECK(backlight_in_off_hours(5, 1, 5), 0);
    CHECK(backlight_in_off_hours(0, 1, 5), 0);

    /* start == end disables off hours */
    CHECK(backlight_in_off_hours(3, 3, 3), 0);

    /* Daytime: configured brightness */
    CHECK(backlight_target_pct(true, 12, 22, 7, 100, 15, false), 100);
    CHECK(backlight_target_pct(true, 12, 22, 7, 60, 15, true), 60);

    /* Off hours: fully off, not dimmed */
    CHECK(backlight_target_pct(true, 23, 22, 7, 100, 15, false), 0);
    CHECK(backlight_target_pct(true, 3, 22, 7, 100, 15, false), 0);

    /* Off hours + touch wake: wake brightness, with a visible fallback */
    CHECK(backlight_target_pct(true, 23, 22, 7, 100, 15, true), 15);
    CHECK(backlight_target_pct(true, 23, 22, 7, 100, 0, true), BACKLIGHT_WAKE_FALLBACK_PCT);

    /* Clock not synced yet: never go dark on a guess */
    CHECK(backlight_target_pct(false, 23, 22, 7, 100, 15, false), 100);

    printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "PASSED", fails, fails == 1 ? "" : "s");
    return fails ? 1 : 0;
}
