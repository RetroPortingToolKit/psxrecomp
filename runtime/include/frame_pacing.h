/*
 * frame_pacing.h — race-free wall-clock frame pacing.
 *
 * Replaces the open-coded pacing loops in main.cpp (sdl_vblank_present)
 * and beetle_main.cpp. The open-coded version read the performance
 * counter twice per iteration (once in the while-condition, once to
 * compute the remaining time); if the deadline was crossed between the
 * two reads — a preemption-sized window — the unsigned subtraction
 * underflowed and SDL_Delay received a ~24.7-day argument (2^64 ticks
 * * 1000 / 10 MHz, truncated to Uint32). That was the Bug B hard
 * freeze: the app parks in one SDL_Delay with every counter frozen,
 * wedged between `i_stat |= VBLANK` and exception delivery.
 *
 * Rules the implementation must keep:
 *   - exactly ONE counter read per decision; compare before subtract
 *   - the computed sleep is clamped to one frame period
 *   - a deadline already in the past never sleeps
 */
#ifndef FRAME_PACING_H
#define FRAME_PACING_H

#include <stdint.h>
#include <retro_presentation/pacing.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef RetroCatchupPacer FramePacer;

/* Bounded, in-memory pacer diagnostics (debug server "pacer_stats"). */
#define FRAME_PACER_EVENTS 64
typedef struct FramePacerEvent {
    uint64_t t_us;
    uint32_t us, kind; /* 0 late wake, 1 behind, 2 re-anchor */
} FramePacerEvent;
typedef struct FramePacerStats {
    uint64_t frames, behind, reanchors;
    uint32_t behind_max_us, late_max_us;
    uint64_t late_hist[4]; /* <=2, 2-5, 5-10, >10 ms */
    uint64_t nevents;
    FramePacerEvent events[FRAME_PACER_EVENTS];
} FramePacerStats;
void frame_pacer_stats(FramePacerStats *out, int reset);

/* Pure decision function (unit-testable, no SDL).
 * Given a single counter sample `now`, the current deadline, the counter
 * frequency and the frame period (both in ticks), returns the number of
 * milliseconds to sleep right now, or 0 if the caller should stop
 * sleeping (deadline reached / close enough to spin).
 * Never returns a value larger than one period's worth of ms + 1. */
uint32_t frame_pacing_sleep_ms(uint64_t now, uint64_t deadline,
                               uint64_t freq, uint64_t period);

/* Block until the pacer's next deadline (sleep + final sub-ms spin),
 * then advance the deadline by one period. If the pacer has not started,
 * or the caller fell beyond the implementation's bounded transient-catch-up
 * window, re-anchor to now + period without sleeping. period_ms is the frame
 * period in milliseconds (e.g. 1000.0 / 59.94). */
void frame_pacer_wait(FramePacer *p, double period_ms);

/* Move the next deadline by ns (phase alignment to the display's vblank,
 * main.cpp vblank lock). A started pacer only. */
void frame_pacer_nudge(FramePacer *p, int64_t ns);

/* 1 when the panel matches guest cadence and synchronized swaps can supply
 * the guest's VBlank clock (present_vsync_owns_cadence() in main.cpp). The
 * deadline pacer still caps speed if the driver does not actually block.
 * Faster panels can also synchronize swaps while the pacer owns guest timing;
 * this query then returns 0.
 *
 * A renderer that elides a redundant swap (unchanged front buffer) must
 * therefore retain it while this is 1 to preserve display-clock pacing. */
int psx_present_vsync_owns_cadence(void);

/* Sleep (+ final spin) until the perf-counter deadline; returns at once if it
 * passed. Same timer path as frame_pacer_wait; does not touch any pacer. */
void frame_pacer_wait_until(uint64_t deadline, double period_ms);

/* Unlocked presentation rate (PSX_X_VK_UNLOCKED). The display shows one
 * present every `d` refreshes (240 Hz: d=1 -> 240 fps, 2 -> 120, 4 -> 60).
 * pace_max_divisor: refreshes per guest frame (240/59.94 -> 4), at least 1.
 * pace_pick_divisor: cost_ms[0..n) = per guest frame, the time the emulation
 * thread is busy before its first extra present could start plus one extra's
 * cost (last n frames, oldest first; the newest 64 are used). Picks the
 * smallest allowed divisor whose period holds the 90th-percentile cost with
 * 10 % headroom. With a valid `current` it adds hysteresis: a slower rate as
 * soon as the cost exceeds 95 % of the current period, a faster one only when
 * the cost fits 80 % of that faster period. On a panel that is an integer
 * multiple of the guest rate only divisors of that multiple are allowed, so
 * every present spans the same number of refreshes. Pure; unit-tested. */
int pace_max_divisor(double refresh_hz, double guest_hz);
int pace_pick_divisor(double refresh_hz, double guest_hz, const double *cost_ms,
                      int n, int current);

/* PSX_X_VK_UNLOCKED_HOLD: divisor policy that only leaves 60 FPS when the
 * faster rate can be held. cost_ms[0..n) = per guest period (oldest first;
 * the caller records EVERY period, also those whose guest work overran the
 * deadline), the cost of the first extra slot. Starts at the native divisor.
 * Faster: only when the worst of a full PACE_HOLD_WINDOW fits 75 % of the
 * faster slot, for PACE_HOLD_STREAK consecutive periods, and not during the
 * back-off. Slower: when 2 of the newest 16 periods miss the current slot;
 * each step down doubles the back-off before the next step up
 * (PACE_HOLD_BACKOFF_MIN..MAX periods). Pure; unit-tested. */
enum { PACE_HOLD_WINDOW = 64, PACE_HOLD_STREAK = 120,
       PACE_HOLD_BACKOFF_MIN = 600, PACE_HOLD_BACKOFF_MAX = 7200 };
typedef struct PaceHold {
    int div, fit_streak;
    unsigned backoff, cooldown;
    int downs, ups;
} PaceHold;
void pace_hold_reset(PaceHold *h);
int pace_hold_step(PaceHold *h, double refresh_hz, double guest_hz,
                   const double *cost_ms, int n);

#ifdef __cplusplus
}
#endif

#endif /* FRAME_PACING_H */
