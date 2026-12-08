/*
 * frame_pacing.c — race-free wall-clock frame pacing.
 * See frame_pacing.h for the Bug B history this replaces.
 */
#include "frame_pacing.h"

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
#endif /* FRAME_PACING_PURE_ONLY */
