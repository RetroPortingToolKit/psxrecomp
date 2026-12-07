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
static const double r = 1000.0 / 240.0;   /* 4.1667 ms */
#define UPD(s, late, floor) present_lag_update(&(s), (late), r, (floor), 3, 1800, 0.5)

/* Present interval (ms) when the second present's submit is `late` ms after its deadline and the lag was
 * `before` for the first present and is `after` for the second (the thread presents at max(lag, late)). */
static double interval(double before, double after, double late) {
    const double p = 1000.0 / 59.94;
    return p + (late > after ? late : after) - before;
}

int main(void) {
    /* ---- floor 0 (the merged policy, behaviour unchanged) ---- */
    PresentLag s = { 0.0, 0.0, 0 };
    CHECK(UPD(s, 0.3, 0) == 1 && near(s.lag_ms, r), "floor 0: 0.3 ms late -> lag 1 refresh");
    CHECK(UPD(s, 3.0, 0) == 0 && near(s.lag_ms, r), "floor 0: 3.0 ms late fits 1 refresh");
    CHECK(UPD(s, 3.8, 0) == 1 && near(s.lag_ms, 2 * r), "floor 0: 3.8 ms (+0.5 margin) -> 2 refreshes");
    CHECK(UPD(s, 9.0, 0) == 1 && near(s.lag_ms, 3 * r), "floor 0: 9 ms -> 3 refreshes in one step");
    CHECK(UPD(s, 40.0, 0) == 0 && near(s.lag_ms, 3 * r), "40 ms stall: not coverable, unchanged");
    s.quiet_max = 0.0; s.quiet_n = 0;   /* the stall above counted as one present */
    int changed = 0;
    for (int i = 0; i < 1799; i++) changed |= UPD(s, 1.0, 0);
    CHECK(changed == 0 && near(s.lag_ms, 3 * r), "1799 quiet presents: unchanged");
    CHECK(UPD(s, 1.0, 0) == -1 && near(s.lag_ms, 2 * r), "1800th quiet present: -1 refresh");
    for (int i = 0; i < 1800; i++) UPD(s, 1.0, 0);
    CHECK(near(s.lag_ms, r), "floor 0: another 30 s at 1 ms late -> 1 refresh");

    /* ---- floor 2 (default) ---- */
    PresentLag f = { 0.0, 0.0, 0 };
    CHECK(UPD(f, 0.3, 2) == 1 && near(f.lag_ms, 2 * r), "floor 2: first present lifts the lag to 2 refreshes");
    for (int i = 0; i < 3 * 1800; i++) UPD(f, 0.3, 2);
    CHECK(near(f.lag_ms, 2 * r), "floor 2: 90 s on time never goes below 2 refreshes");
    CHECK(UPD(f, 9.0, 2) == 1 && near(f.lag_ms, 3 * r), "floor 2: 9 ms late -> 3 refreshes (+1 refresh step)");
    for (int i = 0; i < 1800; i++) UPD(f, 1.0, 2);
    CHECK(near(f.lag_ms, 2 * r), "floor 2: 30 s quiet -> back to 2, not lower");
    for (int i = 0; i < 1800; i++) UPD(f, 1.0, 2);
    CHECK(near(f.lag_ms, 2 * r), "floor 2: stays at 2");

    /* Sweep 346c359 sushi_temple r2: the lag had stepped down to 1 refresh, then a native frame 12.40 ms
     * late -> 24.9 ms interval; hitch_2r = interval >= (modal 4 + 2) refreshes - 1 ms = 24.0 ms. */
    {
        const double lim = 6 * r - 1.0;
        CHECK(interval(r, 3 * r, 12.40) >= lim, "sushi case, merged policy (lag 4.17 -> 12.5 ms): >= 24 ms = hitch");
        PresentLag q = { 0.0, 0.0, 0 };
        UPD(q, 0.3, 2);
        for (int i = 0; i < 4000; i++) UPD(q, 0.3, 2);   /* long quiet stretch first */
        const double before = q.lag_ms;
        UPD(q, 12.40, 2);
        CHECK(near(before, 2 * r) && near(q.lag_ms, 2 * r), "sushi case, floor 2: lag 8.33; 12.4 + 0.5 > 12.5 is not coverable, lag unchanged");
        CHECK(interval(before, q.lag_ms, 12.40) < lim, "sushi case, floor 2: interval < 24 ms (no hitch)");
    }
    /* With the floor every raise is at most +1 refresh, so no raise alone makes a hitch. */
    {
        PresentLag q = { 0.0, 0.0, 0 };
        UPD(q, 0.0, 2);
        int worst_step = 0;
        for (double late = 0.0; late < 30.0; late += 0.25) {
            const double b = q.lag_ms;
            UPD(q, late, 2);
            const int step = (int)((q.lag_ms - b) / r + 0.5);
            if (step > worst_step) worst_step = step;
        }
        CHECK(worst_step == 1, "floor 2: largest single raise is 1 refresh");
    }

    /* Evidence-based step down: the largest coverable lateness of the 30 s window must fit one refresh less. */
    PresentLag e = { 3 * r, 0.0, 0 };
    for (int i = 0; i < 1800; i++) UPD(e, i == 900 ? 6.0 : 1.0, 2);
    CHECK(near(e.lag_ms, 2 * r), "6 ms spike fits 2 refreshes: steps 3 -> 2");
    PresentLag g = { 3 * r, 0.0, 0 };
    for (int i = 0; i < 1800; i++) UPD(g, i == 900 ? 8.0 : 1.0, 2);
    CHECK(near(g.lag_ms, 3 * r), "8 ms spike (+0.5 > 8.33) in the window: stays at 3");
    PresentLag h = { 3 * r, 0.0, 0 };
    for (int i = 0; i < 1800; i++) UPD(h, i == 900 ? 50.0 : 1.0, 2);
    CHECK(near(h.lag_ms, 2 * r), "uncoverable 50 ms stall does not block the step down");

    /* Clamps. */
    PresentLag c = { 0.0, 0.0, 0 };
    CHECK(present_lag_update(&c, -2.0, r, 5, 3, 1800, 0.5) == 1 && near(c.lag_ms, 3 * r), "floor 5 > max 3: clamped to 3");
    PresentLag z = { 0.0, 0.0, 0 };
    CHECK(present_lag_update(&z, -2.0, r, 0, 3, 1800, 0.5) == 0 && near(z.lag_ms, 0.0), "floor 0, early submit: lag stays 0");
    PresentLag m = { 0.0, 0.0, 0 };
    CHECK(present_lag_update(&m, 3.0, r, 0, 0, 1800, 0.5) == 0 && near(m.lag_ms, 0.0), "max 0: lag stays 0");

    /* PSX_X_VK_PRESENT_THREAD_FLOOR_MS: floor as a time. */
    CHECK(present_lag_floor_from_ms(8.0, 1000.0 / 240.0, 2, 3) == 2, "8 ms at 240 Hz -> 2 refreshes (8.3 ms)");
    CHECK(present_lag_floor_from_ms(8.0, 1000.0 / 120.0, 2, 3) == 1, "8 ms at 120 Hz -> 1 refresh");
    CHECK(present_lag_floor_from_ms(8.0, 1000.0 / 144.0, 2, 3) == 2, "8 ms at 144 Hz -> 2 refreshes (13.9 ms)");
    CHECK(present_lag_floor_from_ms(8.0, 1000.0 / 60.0, 2, 3) == 1, "8 ms at 60 Hz -> 1 refresh (not 2 = 33 ms)");
    CHECK(present_lag_floor_from_ms(8.34, 1000.0 / 240.0, 2, 3) == 3, "8.34 ms at 240 Hz -> 3 refreshes");
    CHECK(present_lag_floor_from_ms(100.0, 1000.0 / 60.0, 2, 3) == 3, "clamped to max");
    CHECK(present_lag_floor_from_ms(0.0, 1000.0 / 60.0, 2, 3) == 2, "0 = OFF: fallback refresh count");
    CHECK(present_lag_floor_from_ms(-1.0, 1000.0 / 60.0, 2, 3) == 2, "negative = OFF");

    printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
