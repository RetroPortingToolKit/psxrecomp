/*
 * frame_pacing.c — race-free wall-clock frame pacing.
 * See frame_pacing.h for the Bug B history this replaces.
 */
#include "frame_pacing.h"
#include <math.h>

/* FRAME_PACING_PURE_ONLY: tests compile only the SDL-free decision
 * function (tests/test_frame_pacing.c includes this file directly). */
#ifndef FRAME_PACING_PURE_ONLY
#ifndef PSX_HOST_DEADLINE_TESTING
#include "psx_sdl.h"
#endif
#include "host_time.h"
#include "host_deadline.h"
#endif

uint32_t frame_pacing_sleep_ms(uint64_t now, uint64_t deadline,
                               uint64_t freq, uint64_t period) {
    if (now >= deadline) return 0;            /* compare BEFORE subtract */
    uint64_t remaining = deadline - now;       /* cannot underflow */
    if (remaining > period) remaining = period;/* hard cap: one frame max */
    if (freq == 0) return 0;
    /* remaining <= period (~one frame of ticks), so *1000 cannot overflow. */
    uint64_t ms = (remaining * 1000u) / freq;
    if (ms < 2) return 0;                      /* sub-2ms: spin instead */
    return (uint32_t)(ms - 1);                 /* undershoot; spin covers rest */
}

/* Unlocked presentation rate (PSX_X_VK_UNLOCKED). See frame_pacing.h. */
static double pace_p90(const double *v, int n) {
    double a[64];
    if (n > 64) { v += n - 64; n = 64; }
    for (int i = 0; i < n; i++) a[i] = v[i];
    for (int i = 1; i < n; i++) {               /* insertion sort, n <= 64 */
        double x = a[i]; int j = i - 1;
        while (j >= 0 && a[j] > x) { a[j + 1] = a[j]; j--; }
        a[j + 1] = x;
    }
    int idx = (n * 9) / 10;
    if (idx >= n) idx = n - 1;
    return a[idx];
}

int pace_max_divisor(double refresh_hz, double guest_hz) {
    if (refresh_hz <= 0.0 || guest_hz <= 0.0) return 1;
    const double ratio = refresh_hz / guest_hz;
    int m = (int)(ratio + 0.5);
    return m < 1 ? 1 : m;
}

static int pace_divisor_allowed(int d, double refresh_hz, double guest_hz) {
    const int m = pace_max_divisor(refresh_hz, guest_hz);
    if (d < 1 || d > m) return 0;
    const double ratio = refresh_hz / guest_hz;
    /* Panel an integer multiple of the guest rate (240 Hz / 59.94): only
     * divisors that give a whole number of presents per guest frame keep every
     * present on the same number of refreshes (240 -> 1, 2, 4 = 240/120/60). */
    if (fabs(ratio - m) <= 0.05 * m) return (m % d) == 0;
    return 1;
}

int pace_pick_divisor(double refresh_hz, double guest_hz, const double *cost_ms,
                      int n, int current) {
    const int m = pace_max_divisor(refresh_hz, guest_hz);
    if (!cost_ms || n <= 0 || refresh_hz <= 0.0)
        return (current >= 1 && current <= m) ? current : m;
    const double r = 1000.0 / refresh_hz;
    const double cost = pace_p90(cost_ms, n);
    int fit = m;                                   /* smallest divisor that fits */
    for (int d = 1; d <= m; d++)
        if (pace_divisor_allowed(d, refresh_hz, guest_hz) && cost <= 0.90 * d * r) { fit = d; break; }
    if (current < 1 || current > m || !pace_divisor_allowed(current, refresh_hz, guest_hz))
        return fit;                                /* first pick: no hysteresis */
    if (cost > 0.95 * current * r)                 /* too slow now: step down the rate */
        return fit;                                /* fit > current here */
    for (int d = 1; d < current; d++)              /* faster only with clear headroom */
        if (pace_divisor_allowed(d, refresh_hz, guest_hz) && cost <= 0.80 * d * r) return d;
    return current;
}

/* PSX_X_VK_UNLOCKED_HOLD. See frame_pacing.h. */
void pace_hold_reset(PaceHold *h) {
    h->div = 0; h->fit_streak = 0; h->backoff = 0; h->cooldown = 0; h->downs = 0; h->ups = 0;
}

int pace_hold_step(PaceHold *h, double refresh_hz, double guest_hz,
                   const double *cost_ms, int n) {
    const int m = pace_max_divisor(refresh_hz, guest_hz);
    if (h->div < 1 || h->div > m || !pace_divisor_allowed(h->div, refresh_hz, guest_hz)) {
        h->div = m;                                 /* always start at one present per guest frame */
        h->fit_streak = 0;
    }
    if (h->cooldown) h->cooldown--;
    if (!cost_ms || n <= 0 || refresh_hz <= 0.0) return h->div;
    const double r = 1000.0 / refresh_hz;
    const int w = n > PACE_HOLD_WINDOW ? PACE_HOLD_WINDOW : n;
    const double *v = cost_ms + (n - w);
    /* Down: two of the newest 16 periods did not fit the current slot (one
     * miss is a spike; two means the rate cannot be held). */
    if (h->div < m) {
        const int recent = w < 16 ? w : 16;
        int over = 0;
        for (int i = w - recent; i < w; i++)
            if (v[i] > h->div * r) over++;
        if (over >= 2) {
            int d = h->div + 1;
            while (d < m && !pace_divisor_allowed(d, refresh_hz, guest_hz)) d++;
            /* the slowest divisor still holding the newest samples' max */
            double mx = 0.0;
            for (int i = w - recent; i < w; i++) if (v[i] > mx) mx = v[i];
            while (d < m && (!pace_divisor_allowed(d, refresh_hz, guest_hz) || mx > 0.9 * d * r)) d++;
            h->div = d;
            h->fit_streak = 0;
            h->downs++;
            h->backoff = h->backoff ? h->backoff * 2 : PACE_HOLD_BACKOFF_MIN;
            if (h->backoff > PACE_HOLD_BACKOFF_MAX) h->backoff = PACE_HOLD_BACKOFF_MAX;
            h->cooldown = h->backoff;
            return h->div;
        }
    }
    /* Up: only with a full window whose WORST period fits the faster slot with
     * 25 % margin, for PACE_HOLD_STREAK consecutive periods, and not during
     * the back-off after a step down. */
    if (w < PACE_HOLD_WINDOW || h->div == 1) { h->fit_streak = 0; return h->div; }
    double mx = 0.0;
    for (int i = 0; i < w; i++) if (v[i] > mx) mx = v[i];
    int best = h->div;
    for (int d = 1; d < h->div; d++)
        if (pace_divisor_allowed(d, refresh_hz, guest_hz) && mx <= 0.75 * d * r) { best = d; break; }
    if (best == h->div) { h->fit_streak = 0; return h->div; }
    if (++h->fit_streak < PACE_HOLD_STREAK || h->cooldown) return h->div;
    h->div = best;
    h->fit_streak = 0;
    h->ups++;
    return h->div;
}

#ifndef FRAME_PACING_PURE_ONLY

/* Bounded catch-up window, in periods. A transient stall (heavy frame, CD
 * burst) leaves next_deadline in the past; KEEPING that debt and running
 * unpaced until it is repaid preserves the long-term rate at exactly one
 * period per frame — which the audio pipeline depends on (the SPU produces
 * 768 guest cycles per output sample; every re-anchor that forgives debt
 * permanently starves the audio ring by the forgiven amount. Measured on
 * MMX5: forgiving all >1-period debt averaged 59.80 Hz against a 59.94
 * target = -0.4% chronic audio underrun). Only debt beyond this window —
 * sustained sub-realtime emulation, not a hiccup — is forgiven, else the
 * pacer would demand unbounded catch-up. */
/* Vigilante 8's streamed FMV transitions have measured host stalls near
 * 140 ms. Eight 60 Hz periods are only 133.3 ms, so the old bound classified
 * those finite transitions as sustained slowness and permanently forgave the
 * guest/audio debt. Keep a bounded 12-period (200 ms at 60 Hz) window: enough
 * to repay the observed transition without turning a real hang, suspend, or
 * sub-realtime workload into an unbounded catch-up burst. */
#define FRAME_PACER_CATCHUP_MAX_PERIODS 12u

/* Diagnostics (debug server "pacer_stats"): how late the pacer's own sleep
 * woke past the deadline, and how far behind a frame arrived (work + every
 * other wait since the previous deadline). Written by the pacing thread only. */
#ifndef PSX_NO_DEBUG_TOOLS
static FramePacerStats s_pstats;
static void pstat_event(uint64_t now, uint64_t freq, uint32_t us, uint32_t kind) {
    FramePacerEvent *e = &s_pstats.events[s_pstats.nevents++ % FRAME_PACER_EVENTS];
    e->t_us = freq ? (uint64_t)((double)now * 1e6 / (double)freq) : 0;
    e->us = us; e->kind = kind;
}
static uint32_t ticks_us(uint64_t t, uint64_t freq) {
    double us = freq ? (double)t * 1e6 / (double)freq : 0;
    return us > 4e9 ? 4000000000u : (uint32_t)us;
}
void frame_pacer_stats(FramePacerStats *out, int reset) {
    if (out) *out = s_pstats;
    if (reset) s_pstats = (FramePacerStats){0};
}
#else
void frame_pacer_stats(FramePacerStats *out, int reset) {
    (void)reset;
    if (out) *out = (FramePacerStats){0};
}
#endif

void frame_pacer_nudge(FramePacer *p, int64_t ns) {
    if (!p->next_deadline || !ns) return;
    const double ticks = (double)ns * (double)SDL_GetPerformanceFrequency() / 1e9;
    p->next_deadline = (uint64_t)((int64_t)p->next_deadline + (int64_t)ticks);
}

void frame_pacer_wait(FramePacer *p, double period_ms) {
    uint64_t freq = SDL_GetPerformanceFrequency();
    uint64_t period = (uint64_t)((double)freq * (period_ms / 1000.0));
    uint64_t now = SDL_GetPerformanceCounter();

#ifndef PSX_NO_DEBUG_TOOLS
    const uint64_t prior = p->next_deadline;
#endif
    const uint64_t deadline = retro_catchup_frame_deadline(p, now, period,
        FRAME_PACER_CATCHUP_MAX_PERIODS);
    if (!deadline) {
#ifndef PSX_NO_DEBUG_TOOLS
        if (prior && now >= prior) {
            const uint32_t behind = ticks_us(now - prior, freq);
            if (now - prior >= period * FRAME_PACER_CATCHUP_MAX_PERIODS) {
                ++s_pstats.reanchors;
                pstat_event(now, freq, behind, 2);
            } else {
                ++s_pstats.frames;
                ++s_pstats.behind;
                if (behind > s_pstats.behind_max_us) s_pstats.behind_max_us = behind;
                if (behind > 2000) pstat_event(now, freq, behind, 1);
            }
        }
#endif
        return;
    }
#ifndef PSX_NO_DEBUG_TOOLS
    ++s_pstats.frames;
#endif

#if PSX_NATIVE_HOST_PACING
    (void)psx_host_wait_until(deadline, freq, period);
#else
    for (;;) {
        now = SDL_GetPerformanceCounter();     /* ONE read per iteration */
        uint32_t ms = frame_pacing_sleep_ms(now, deadline, freq, period);
        if (ms == 0) break;
        /* Waitable timer on Win32; usleep on Unix — not coarse Sleep/SDL_Delay. */
        psx_host_sleep_ms(ms);
    }
    while (SDL_GetPerformanceCounter() < deadline) {
        /* final sub-ms spin */
    }
#endif
#ifndef PSX_NO_DEBUG_TOOLS
    now = SDL_GetPerformanceCounter();
    if (now > deadline) {
        const uint32_t late = ticks_us(now - deadline, freq);
        if (late > s_pstats.late_max_us) s_pstats.late_max_us = late;
        ++s_pstats.late_hist[late > 10000 ? 3 : late > 5000 ? 2 : late > 2000 ? 1 : 0];
        if (late > 2000) pstat_event(now, freq, late, 0);
    }
#endif
}
void frame_pacer_wait_until(uint64_t deadline, double period_ms) {
    const uint64_t freq = SDL_GetPerformanceFrequency();
    const uint64_t period = (uint64_t)((double)freq * (period_ms / 1000.0));
    if (!deadline || SDL_GetPerformanceCounter() >= deadline) return;
#if PSX_NATIVE_HOST_PACING
    (void)psx_host_wait_until(deadline, freq, period);
#else
    for (;;) {
        const uint64_t now = SDL_GetPerformanceCounter();
        const uint32_t ms = frame_pacing_sleep_ms(now, deadline, freq, period);
        if (ms == 0) break;
        psx_host_sleep_ms(ms);
    }
    while (SDL_GetPerformanceCounter() < deadline) {
    }
#endif
}
#endif /* FRAME_PACING_PURE_ONLY */
