/* fast_resume_ms (PSX_X_AUDIO_FAST_RESUME) in the audio bridge: after an
 * underrun only, playback restarts at the small reserve instead of the full
 * target; startup and a depleted sink still prime at target; the restart is a
 * fade-in (no step); OFF (0) keeps the old re-prime-at-target behaviour. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#define RECOMP_AUDIO_DRC_IMPL
#include "recomp_audio_drc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#define RATE 44100
static int16_t pcm[RATE * 2];
static int16_t out[RATE * 2];

static void fill_pcm(int16_t v) { for (int i = 0; i < RATE * 2; i++) pcm[i] = v; }

static void init(rab_bridge *b, double fast_ms) {
    rab_config c; rab_config_defaults(&c);
    c.source_rate = c.host_rate = RATE; c.target_ms = 80; c.fast_resume_ms = fast_ms;
    assert(!rab_init(b, &c));
}

/* Prime, play, then starve until one underrun. */
static void prime_then_underrun(rab_bridge *b) {
    fill_pcm(12000);
    rab_push(b, pcm, 4410);                 /* 100 ms */
    for (int i = 0; i < 12 && b->stats.underrun_events == 0; i++) rab_pull(b, out, 441);
    assert(b->stats.underrun_events == 1 && !b->primed);
}

static void test_off_is_old_behaviour(void) {
    rab_bridge b; init(&b, 0.0);
    prime_then_underrun(&b);
    rab_push(&b, pcm, 1323);                /* 30 ms: not enough without fast resume */
    rab_pull(&b, out, 441); assert(!b.primed);
    rab_push(&b, pcm, 2646);                /* now >= 80 ms */
    rab_pull(&b, out, 441); assert(b.primed);
    rab_free(&b);
}

static void test_on_resumes_at_reserve_with_fade(void) {
    rab_bridge b; init(&b, 25.0);
    /* Startup still needs the full target. */
    fill_pcm(12000);
    rab_push(&b, pcm, 1323);
    rab_pull(&b, out, 441); assert(!b.primed);
    rab_free(&b);

    init(&b, 25.0);
    prime_then_underrun(&b);
    for (int i = 0; i < 4; i++) rab_pull(&b, out, 441);   /* silent while empty */
    assert(b.gain == 0.0 && b.stats.underrun_events == 1);
    rab_push(&b, pcm, 882);                 /* 20 ms < 25 ms reserve */
    rab_pull(&b, out, 441); assert(!b.primed);
    rab_push(&b, pcm, 441);                 /* 30 ms buffered */
    rab_pull(&b, out, 441); assert(b.primed && !b.rearm_fast);
    /* Fade-in: starts near 0, no sample step bigger than a 3 ms ramp, ends at level. */
    assert(abs(out[0]) < 400);
    for (int i = 1; i < 441; i++) assert(abs(out[2 * i] - out[2 * (i - 1)]) < 200);
    assert(out[2 * 440] > 11000);
    /* Re-arm is one-shot: a later depleted sink goes back to the full target. */
    for (int i = 0; i < 6; i++) rab_pull(&b, out, 441);
    assert(b.stats.underrun_events == 2 && !b.primed && b.rearm_fast);
    rab_resume_after_sink(&b); assert(!b.rearm_fast);
    rab_push(&b, pcm, 1323);
    rab_pull(&b, out, 441); assert(!b.primed);
    rab_free(&b);
}

/* Silence after a producer stall (producer at 90% of real time afterwards):
 * frames of output between underrun begin and resume. */
static int silence_frames(double fast_ms) {
    rab_bridge b; init(&b, fast_ms);
    prime_then_underrun(&b);
    int silent = 0; double owed = 0.0;
    for (int i = 0; i < 100 && !b.primed; i++) {
        owed += 441 * 0.9;
        const int n = (int)owed; owed -= n;
        rab_push(&b, pcm, n);
        rab_pull(&b, out, 441);
        if (!b.primed) silent += 441;
    }
    assert(b.primed);
    rab_free(&b);
    return silent;
}

int main(void) {
    test_off_is_old_behaviour();
    test_on_resumes_at_reserve_with_fade();
    const int off = silence_frames(0.0), on = silence_frames(25.0);
    printf("silence after underrun at 0.9x producer: OFF %.0f ms, ON(25 ms) %.0f ms\n",
           off * 1000.0 / RATE, on * 1000.0 / RATE);
    assert(on < off && on * 1000.0 / RATE < 50.0);
    puts("PASS fast resume: underrun-only reserve re-prime, fade-in, sink/startup keep target, OFF unchanged");
    return 0;
}
