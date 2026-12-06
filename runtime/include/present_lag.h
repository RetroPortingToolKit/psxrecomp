/*
 * present_lag.h — auto lag of PSX_X_VK_PRESENT_THREAD (gpu_vk_renderer.c).
 *
 * The present thread issues each present at (pacer deadline + lag). The lag
 * absorbs vblanks whose guest work ends after their deadline, so presents keep
 * the deadline grid. Policy (pure, unit-tested in tests/test_present_lag.c):
 *   - lag is a whole number of refresh periods, 0 .. max_refreshes;
 *   - a submit late by `late` ms with late + margin > lag raises the lag at
 *     once to the smallest multiple covering late + margin (one schedule step
 *     instead of several);
 *   - a submit that no allowed lag could cover (late + margin > max lag) is a
 *     hitch: it changes nothing (it would only add latency);
 *   - after `quiet` presents in a row whose lateness would also fit one refresh
 *     less, the lag drops by one refresh.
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

/* Returns +1 when the lag was raised, -1 when lowered, 0 otherwise. */
static inline int present_lag_update(PresentLag *s, double late_ms, double refresh_ms,
                                     int max_refreshes, int quiet, double margin_ms) {
    if (refresh_ms <= 0.0) refresh_ms = 1.0;
    if (max_refreshes < 0) max_refreshes = 0;
    const double lag_max = max_refreshes * refresh_ms;
    const double need = late_ms + margin_ms;
    const int coverable = need <= lag_max + 1e-6;
    if (need > s->lag_ms + 1e-9 && coverable) {
        double want = ceil(need / refresh_ms - 1e-9) * refresh_ms;
        if (want > lag_max) want = lag_max;
        s->lag_ms = want;
        s->quiet_max = 0.0;
        s->quiet_n = 0;
        return 1;
    }
    if (coverable && late_ms > s->quiet_max) s->quiet_max = late_ms;
    if (++s->quiet_n >= quiet) {
        int r = 0;
        if (s->lag_ms >= refresh_ms - 1e-6 && s->quiet_max + margin_ms <= s->lag_ms - refresh_ms + 1e-6) {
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

#endif /* PRESENT_LAG_H */
