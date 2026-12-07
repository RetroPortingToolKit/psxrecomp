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

    /* ---- PSX_X_VK_UNLOCKED_HOLD (pace_hold_step) ---- */
    {
        double h64[64]; PaceHold h; int changes, dd;
        /* Sweep Dark Ruins pattern: light 5-7 ms / heavy 17-19 ms alternating.
         * Old policy dropped to 2 because overrun periods were never recorded;
         * the hold policy sees every period and must stay at 4. */
        pace_hold_reset(&h); changes = 0; dd = 4;
        for (int f = 0; f < 2000; f++) {
            for (int i = 0; i < 63; i++) h64[i] = h64[i + 1];
            h64[63] = (f & 1) ? 18.5 : 6.0;
            const int nd = pace_hold_step(&h, 240.0, G, h64, f + 1 < 64 ? f + 1 : 64);
            if (nd != dd) changes++;
            dd = nd;
        }
        CHECK(dd == 4 && changes == 0, "hold: light/heavy alternation stays at 4, 0 changes");

        /* Steady 3 ms for 10 s: goes up (once to 1) only after window + streak. */
        pace_hold_reset(&h); changes = 0; dd = 4; int first_up = -1;
        for (int f = 0; f < 600; f++) {
            for (int i = 0; i < 63; i++) h64[i] = h64[i + 1];
            h64[63] = 3.0;
            const int nd = pace_hold_step(&h, 240.0, G, h64, f + 1 < 64 ? f + 1 : 64);
            if (nd != dd) { changes++; if (first_up < 0) first_up = f; }
            dd = nd;
        }
        CHECK(dd == 1 && changes == 1, "hold: steady 3 ms -> one step 4 -> 1");
        CHECK(first_up >= 64 + PACE_HOLD_STREAK - 2, "hold: no step up before a full window + streak");

        /* One spike does not step down; two in 16 do. */
        pace_hold_reset(&h); h.div = 2;
        for (int i = 0; i < 64; i++) h64[i] = 5.0;
        h64[60] = 12.0;
        CHECK(pace_hold_step(&h, 240.0, G, h64, 64) == 2, "hold: 1 miss in 16 keeps 2");
        h64[62] = 12.0;
        CHECK(pace_hold_step(&h, 240.0, G, h64, 64) == 4, "hold: 2 misses in 16 -> 4");
        CHECK(h.cooldown == PACE_HOLD_BACKOFF_MIN, "hold: back-off armed after a step down");

        /* Cost wanders 5..9 ms (sometimes fits 120, sometimes not): over 60 s
         * at most a few changes, never flip-flop each second. */
        pace_hold_reset(&h); changes = 0; dd = 4;
        uint32_t seed = 12345;
        for (int f = 0; f < 3600; f++) {
            seed = seed * 1103515245u + 12345u;
            const double phase = (f / 400) & 1 ? 8.8 : 4.5;   /* 6.7 s calm / 6.7 s busy */
            for (int i = 0; i < 63; i++) h64[i] = h64[i + 1];
            h64[63] = phase + (double)((seed >> 16) % 100) / 100.0;
            const int nd = pace_hold_step(&h, 240.0, G, h64, f + 1 < 64 ? f + 1 : 64);
            if (nd != dd) changes++;
            dd = nd;
        }
        CHECK(changes <= 6, "hold: calm/busy 6.7 s phases over 60 s: <= 6 divisor changes (back-off doubles)");
        printf("      (calm/busy: %d changes, downs=%d ups=%d)\n", changes, h.downs, h.ups);

        /* 60 Hz panel: always 1. */
        pace_hold_reset(&h);
        for (int i = 0; i < 64; i++) h64[i] = 1.0;
        CHECK(pace_hold_step(&h, 60.0, G, h64, 64) == 1, "hold: 60 Hz -> 1");
    }

    printf("%s (%d failure(s))\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
