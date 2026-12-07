/*
 * present_lag.h — auto lag of PSX_X_VK_PRESENT_THREAD (gpu_vk_renderer.c).
 *
 * The present thread issues each present at (pacer deadline + lag). The lag
 * absorbs vblanks whose guest work ends after their deadline, so presents keep
 * the deadline grid. Policy (pure, unit-tested in tests/test_present_lag.c):
 *   - lag is a whole number of refresh periods, min_refreshes .. max_refreshes
 *     (the floor: a guest spike right after a step down costs a hitch, sweep
 *     346c359 sushi_temple r2: lag 4.17 ms, native frame 12.4 ms late -> 24.9 ms;
 *     with a floor of 2 refreshes every later raise is a single +1 refresh step,
 *     which never makes an interval >= modal k + 2);
 *   - a submit late by `late` ms with late + margin > lag raises the lag at
 *     once to the smallest multiple covering late + margin (one schedule step
 *     instead of several);
 *   - a submit that no allowed lag could cover (late + margin > max lag) is a
 *     hitch: it changes nothing (it would only add latency);
 *   - after `quiet` presents in a row whose lateness would also fit one refresh
 *     less (evidence: the largest coverable lateness of that window + margin),
 *     the lag drops by one refresh, never below the floor.
 * Header-only (static inline) so the renderer and the test share it without a
 * new runtime source file.
 */
#ifndef PRESENT_LAG_H
#define PRESENT_LAG_H

#include <math.h>

typedef struct PresentLag {
    double lag_ms;      /* current lag */
    double quiet_max;   /* largest coverable lateness since the last change/check */
    int quiet_n;        /* presents since the last change/check */
} PresentLag;

/* Returns +1 when the lag was raised, -1 when lowered, 0 otherwise.
 * min_refreshes is clamped to 0..max_refreshes; a lag below the floor (first
 * call, or a floor raised live) is lifted to it (returns +1). */
static inline int present_lag_update(PresentLag *s, double late_ms, double refresh_ms,
                                     int min_refreshes, int max_refreshes, int quiet, double margin_ms) {
    if (refresh_ms <= 0.0) refresh_ms = 1.0;
    if (max_refreshes < 0) max_refreshes = 0;
    if (min_refreshes < 0) min_refreshes = 0;
    if (min_refreshes > max_refreshes) min_refreshes = max_refreshes;
    const double lag_max = max_refreshes * refresh_ms;
    const double lag_min = min_refreshes * refresh_ms;
    const double need = late_ms + margin_ms;
    const int coverable = need <= lag_max + 1e-6;
    double want = s->lag_ms < lag_min - 1e-9 ? lag_min : s->lag_ms;
    if (need > want + 1e-9 && coverable) {
        want = ceil(need / refresh_ms - 1e-9) * refresh_ms;
        if (want > lag_max) want = lag_max;
    }
    if (want > s->lag_ms + 1e-9) {
        s->lag_ms = want;
        s->quiet_max = 0.0;
        s->quiet_n = 0;
        return 1;
    }
    if (coverable && late_ms > s->quiet_max) s->quiet_max = late_ms;
    if (++s->quiet_n >= quiet) {
        int r = 0;
        if (s->lag_ms >= lag_min + refresh_ms - 1e-6 &&
            s->quiet_max + margin_ms <= s->lag_ms - refresh_ms + 1e-6) {
            s->lag_ms -= refresh_ms;
            if (s->lag_ms < 1e-6) s->lag_ms = 0.0;
            r = -1;
        }
        s->quiet_max = 0.0;
        s->quiet_n = 0;
        return r;
    }
    return 0;
}

/* PSX_X_VK_PRESENT_THREAD_FLOOR_MS: the floor as a time instead of a refresh
 * count. 2 refreshes is 8.3 ms at 240 Hz but 33.3 ms at 60 Hz (added input
 * latency on the most common panels). Returns the smallest whole number of
 * refreshes >= floor_ms, clamped to 1..max_refreshes (0 refreshes = no lag).
 * floor_ms <= 0 returns fallback_refreshes unchanged. */
static inline int present_lag_floor_from_ms(double floor_ms, double refresh_ms,
                                            int fallback_refreshes, int max_refreshes) {
    if (floor_ms <= 0.0 || refresh_ms <= 0.0) return fallback_refreshes;
    int n = (int)ceil(floor_ms / refresh_ms - 1e-6);
    if (n < 1) n = 1;
    if (n > max_refreshes) n = max_refreshes;
    return n;
}

#endif /* PRESENT_LAG_H */
