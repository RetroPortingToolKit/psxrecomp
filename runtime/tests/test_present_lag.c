/*
 * test_present_lag.c — auto lag of PSX_X_VK_PRESENT_THREAD (include/present_lag.h).
 */
#include <stdio.h>
#include "../include/present_lag.h"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
    else         { printf("ok:   %s\n", msg); } \
} while (0)

static int near(double a, double b) { return fabs(a - b) < 1e-6; }

int main(void) {
    const double r = 1000.0 / 240.0;   /* 4.1667 ms */
    PresentLag s = { 0.0, 0.0, 0 };

    /* On-time presents (submit 0.2-0.5 ms after the deadline, as measured) need one refresh. */
    CHECK(present_lag_update(&s, 0.3, r, 3, 1800, 0.5) == 1 && near(s.lag_ms, r), "0.3 ms late -> lag 1 refresh");
    CHECK(present_lag_update(&s, 3.0, r, 3, 1800, 0.5) == 0 && near(s.lag_ms, r), "3.0 ms late fits 1 refresh");
    CHECK(present_lag_update(&s, 3.8, r, 3, 1800, 0.5) == 1 && near(s.lag_ms, 2 * r), "3.8 ms (+0.5 margin) -> 2 refreshes");
    CHECK(present_lag_update(&s, 9.0, r, 3, 1800, 0.5) == 1 && near(s.lag_ms, 3 * r), "9 ms -> 3 refreshes in one step");
    CHECK(present_lag_update(&s, 40.0, r, 3, 1800, 0.5) == 0 && near(s.lag_ms, 3 * r), "40 ms stall: not coverable, unchanged");

    /* Quiet period: 1799 presents at 1 ms late keep the lag; the 1800th lowers it by one refresh. */
    s.quiet_max = 0.0; s.quiet_n = 0;   /* the stall above counted as one present */
    int changed = 0;
    for (int i = 0; i < 1799; i++) changed |= present_lag_update(&s, 1.0, r, 3, 1800, 0.5);
    CHECK(changed == 0 && near(s.lag_ms, 3 * r), "1799 quiet presents: unchanged");
    CHECK(present_lag_update(&s, 1.0, r, 3, 1800, 0.5) == -1 && near(s.lag_ms, 2 * r), "1800th quiet present: -1 refresh");
    for (int i = 0; i < 1800; i++) present_lag_update(&s, 1.0, r, 3, 1800, 0.5);
    CHECK(near(s.lag_ms, r), "another 30 s at 1 ms late: 1 refresh");
    for (int i = 0; i < 1800; i++) present_lag_update(&s, 1.0, r, 3, 1800, 0.5);
    CHECK(near(s.lag_ms, r), "1 ms late never drops below what it needs (1 refresh)");

    /* A stall that cannot be covered does not block the step down. */
    s.lag_ms = 2 * r; s.quiet_max = 0.0; s.quiet_n = 0;
    for (int i = 0; i < 1800; i++) present_lag_update(&s, i == 900 ? 50.0 : 1.0, r, 3, 1800, 0.5);
    CHECK(near(s.lag_ms, r), "one 50 ms stall in the quiet window: still steps down");

    /* A coverable 6 ms spike in the window keeps 2 refreshes. */
    s.lag_ms = 2 * r; s.quiet_max = 0.0; s.quiet_n = 0;
    for (int i = 0; i < 1800; i++) present_lag_update(&s, i == 900 ? 6.0 : 1.0, r, 3, 1800, 0.5);
    CHECK(near(s.lag_ms, 2 * r), "6 ms spike in the window: stays at 2 refreshes");

    /* Early submits (negative lateness) never raise the lag. */
    PresentLag e = { 0.0, 0.0, 0 };
    CHECK(present_lag_update(&e, -2.0, r, 3, 1800, 0.5) == 0 && near(e.lag_ms, 0.0), "early submit: lag stays 0");

    /* Max 0 refreshes: lag stays 0 whatever the lateness. */
    PresentLag z = { 0.0, 0.0, 0 };
    CHECK(present_lag_update(&z, 3.0, r, 0, 1800, 0.5) == 0 && near(z.lag_ms, 0.0), "max 0: lag stays 0");

    printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
