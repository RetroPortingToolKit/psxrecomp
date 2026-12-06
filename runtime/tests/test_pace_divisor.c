/*
 * test_pace_divisor.c — Unlocked presentation rate choice (PSX_X_VK_UNLOCKED).
 * pace_pick_divisor() is pure (frame_pacing.c, FRAME_PACING_PURE_ONLY part).
 */
#include <stdio.h>
#include <stdint.h>

#define FRAME_PACING_PURE_ONLY 1
#include "../src/frame_pacing.c"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
    else         { printf("ok:   %s\n", msg); } \
} while (0)

static void fill(double *v, int n, double a, double b) {
    for (int i = 0; i < n; i++) v[i] = (i & 1) ? b : a;
}

int main(void) {
    const double G = 1000.0 / 16.6833;   /* NTSC guest rate 59.94 */
    double c[64];

    CHECK(pace_max_divisor(240.0, G) == 4, "240 Hz: 4 refreshes per guest frame");
    CHECK(pace_max_divisor(60.0, G) == 1, "60 Hz: 1");
    CHECK(pace_max_divisor(144.0, G) == 2, "144 Hz: 2 (2.4 rounds to 2)");
    CHECK(pace_max_divisor(0.0, G) == 1, "unknown refresh: 1");

    fill(c, 30, 3.0, 3.0);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 0) == 1, "240 Hz + 3 ms -> 1 (240 fps)");
    fill(c, 30, 6.0, 6.0);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 0) == 2, "240 Hz + 6 ms -> 2 (120 fps)");
    fill(c, 30, 10.0, 10.0);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 0) == 4, "240 Hz + 10 ms -> 4 (60 fps; 3 = 80 fps is not allowed)");
    fill(c, 30, 30.0, 30.0);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 0) == 4, "240 Hz + 30 ms -> 4 (never below one present per guest frame)");

    /* Hysteresis: alternating 4.0/4.3 ms must settle, not flip every frame. */
    fill(c, 30, 4.0, 4.3);
    int d = 1, flips = 0;
    for (int frame = 0; frame < 200; frame++) {
        c[frame % 30] = (frame & 1) ? 4.3 : 4.0;
        const int nd = pace_pick_divisor(240.0, G, c, 30, d);
        if (nd != d) flips++;
        d = nd;
    }
    CHECK(d == 2 && flips == 1, "4.0/4.3 ms alternating: one step 1 -> 2, then steady");

    /* A few spikes (< 10 %) do not lower the rate. */
    fill(c, 30, 3.0, 3.0);
    c[5] = 9.0; c[17] = 9.0;
    CHECK(pace_pick_divisor(240.0, G, c, 30, 1) == 1, "2 spikes in 30 frames: stays at 1");

    /* Back to a faster rate only with clear headroom. */
    fill(c, 30, 3.5, 3.5);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 2) == 2, "3.5 ms at d=2: stays (needs <= 3.33 ms to go to 1)");
    fill(c, 30, 3.2, 3.2);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 2) == 1, "3.2 ms at d=2: back to 1");
    fill(c, 30, 3.0, 3.0);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 4) == 1, "3 ms at d=4: straight to 1");

    /* Rising cost steps the rate down at once. */
    fill(c, 30, 7.0, 7.0);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 1) == 2, "7 ms at d=1 -> 2");
    fill(c, 30, 8.2, 8.2);
    CHECK(pace_pick_divisor(240.0, G, c, 30, 2) == 4, "8.2 ms at d=2 -> 4");

    /* 60 Hz panel: always 1 (one present per guest frame). */
    fill(c, 30, 12.0, 12.0);
    CHECK(pace_pick_divisor(60.0, G, c, 30, 0) == 1, "60 Hz -> 1");

    /* No samples: keep a valid current, else the native rate. */
    CHECK(pace_pick_divisor(240.0, G, c, 0, 2) == 2, "no samples keeps current");
    CHECK(pace_pick_divisor(240.0, G, c, 0, 0) == 4, "no samples, no current -> native rate");

    printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
