#include "psx_diagnostics_policy.h"
/* spu_shadow.c — see spu_shadow.h.
 *
 * Float, better-than-hardware re-render of the SPU voice mix, verified against
 * the canon spu.c output via ShadowVerifier and substituted only while proven.
 *
 * The enhancement vs the canon model:
 *   - 4-point cubic (Catmull-Rom) interpolation between decoded samples instead
 *     of the canon's PS1 Gaussian interpolation. The cubic preserves more
 *     high-frequency detail for supported voices.
 *   - everything stays in float through the per-voice envelope+volume scaling
 *     and the mix, with no int16 truncation until the final clamp — no
 *     intermediate requantization noise.
 *
 * ShadowVerifier attribution: see audio_shadow.h. */

#include "spu_shadow.h"
#include "spu.h"
#include "audio_shadow.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Clock for the "t=" of the transition log; the host sets it to the SDL tick
 * clock the other logs use (main.cpp). NULL (unit tests): clock(). */
double (*spu_shadow_clock_s)(void) = NULL;

/* Test-build diagnostics: one timestamped line whenever the OUTPUT source
 * changes (float shadow mix <-> canon mix, or CD/XA bypass on/off). These are
 * hard switches at block boundaries with no crossfade, so their times can be
 * matched against audible clicks/cuts reported by the player. Log only. */
static void shadow_log_switch(const char *what, int tap_n, int frames) {
    PSX_DIAGNOSTIC_LOG("[spu_shadow] t=%.3fs %s (block %d/%d frames)\n",
            spu_shadow_clock_s ? spu_shadow_clock_s()
                               : (double)clock() / CLOCKS_PER_SEC,
            what, tap_n, frames);
    PSX_DIAGNOSTIC_FLUSH();
}

/* Same normalization the SNES/GBA shadows use: map int16 full-scale to ~1.0. */
#define SHADOW_NORM (1.0f / 32768.0f)

static int            s_enabled = -1;   /* -1 = not yet resolved */
static int            s_cfg     = 0;    /* config/launcher gate (env overrides) */
static ShadowVerifier s_verifier;
static int s_cd_bypass;
static uint64_t s_cd_consumed;
static SpuShadowInfo  s_info;

void spu_shadow_set_enabled(int on) {
    s_cfg     = on ? 1 : 0;
    s_enabled = -1;  /* force re-resolution against env + new config */
}

bool spu_shadow_enabled(void) {
    if (s_enabled < 0) {
        /* Env (debug override) wins when present; else the config value. */
        const char* e = getenv("PSX_AUDIO_SHADOW");
        if (e) {
            s_enabled = (e[0] == '1' || e[0] == 'y' || e[0] == 'Y' ||
                         e[0] == 't' || e[0] == 'T' || e[0] == 'o' ||
                         e[0] == 'O') ? 1 : 0;
        } else {
            s_enabled = s_cfg ? 1 : 0;
        }
    }
    return s_enabled != 0;
}

void spu_shadow_reset(void) {
    s_cd_bypass = 0;
    s_cd_consumed = 0;
    shadow_verifier_init(&s_verifier);
    memset(&s_info, 0, sizeof(s_info));
    s_info.enabled = spu_shadow_enabled() ? 1 : 0;
    s_info.gain = 1.0f;
}

/* Catmull-Rom cubic through s1,s2 with neighbours s0,s3 at fraction t. */
static float catmull_rom(const int16_t s[4], float t) {
    float s0 = (float)s[0], s1 = (float)s[1], s2 = (float)s[2], s3 = (float)s[3];
    float a0 = -0.5f * s0 + 1.5f * s1 - 1.5f * s2 + 0.5f * s3;
    float a1 = s0 - 2.5f * s1 + 2.0f * s2 - 0.5f * s3;
    float a2 = -0.5f * s0 + 0.5f * s2;
    float a3 = s1;
    return ((a0 * t + a1) * t + a2) * t + a3;
}

void spu_shadow_process(int16_t* canon, int frames) {
    if (!spu_shadow_enabled() || !canon || frames <= 0) return;

    /* This shadow models voices only, not the CD/XA bus. A previously proven
     * voice mix must not hide the first seconds of newly starting movie audio
     * while the windowed verifier gathers strikes. Preserve the complete
     * canonical mix immediately, and require fresh proof when CD is disabled. */
    SpuGlobalState global;
    spu_get_global_state(&global);
    /* A game may leave CD mixing enabled throughout voice-only gameplay.
     * Gate on actual queued/consumed CD samples, including the LAST block
     * draining the FIFO. push_frames - queued includes dropped frames too;
     * treating an overflow/reset as activity is a conservative extra bypass. */
    SpuDebugInfo cd;
    spu_debug_info(&cd);
    const uint64_t consumed = cd.cd_push_frames - cd.cd_frames;
    const int cd_active = cd.cd_frames != 0 || consumed != s_cd_consumed;
    s_cd_consumed = consumed;
    if ((global.ctrl & 1u) && cd_active) {
        if (!s_cd_bypass) {
            shadow_verifier_init(&s_verifier);
            s_info.proven = 0;
            s_info.last_r = s_info.last_ratio = 0.0f;
            s_info.gain = 1.0f;
            snprintf(s_info.last_revert, sizeof(s_info.last_revert),
                     "CD/XA input uses the complete canonical mix");
            PSX_DIAGNOSTIC_LOG("[spu_shadow] CD/XA input: canonical mix immediately\n");
            shadow_log_switch("cd bypass ON (output=canon, verifier reset)", 0, frames);
        }
        s_cd_bypass = 1;
        return;
    }
    if (s_cd_bypass) shadow_log_switch("cd bypass OFF (output=canon until re-proven)", 0, frames);
    s_cd_bypass = 0;

    const SpuShadowFrameTapPub* tap =
        (const SpuShadowFrameTapPub*)spu_shadow_tap_buffer();
    int tap_n = spu_shadow_tap_count();
    if (!tap || tap_n <= 0) return;
    if (tap_n > frames) tap_n = frames;

    /* Render the float mix into a scratch buffer first; substitute only after
     * the verifier (fed the whole block) is still proven. Cap matches the
     * tap buffer cap in spu.c (2048). */
    static float shadow_l[2048];
    static float shadow_r[2048];

    const float gain = shadow_verifier_gain(&s_verifier);

    for (int f = 0; f < tap_n; ++f) {
        const SpuShadowFrameTapPub* fr = &tap[f];
        float ml = 0.0f, mr = 0.0f;
        if (fr->enabled) {
            for (int v = 0; v < SPU_SHADOW_MAX_VOICES; ++v) {
                const SpuShadowVoiceTapPub* t = &fr->voice[v];
                if (!t->active) continue;
                /* Cubic-interpolated decoded sample (float), then the canon's
                 * own envelope + per-voice volume, kept in float. */
                float s = catmull_rom(t->s, t->frac);
                float env = (float)t->env * (1.0f / 32768.0f);
                float sv = s * env;
                ml += sv * (float)t->vol_l * (1.0f / 16384.0f);
                mr += sv * (float)t->vol_r * (1.0f / 16384.0f);
            }
            ml *= (float)fr->main_l * (1.0f / 16384.0f);
            mr *= (float)fr->main_r * (1.0f / 16384.0f);
        }
        /* Decoded tap samples are int16-scale, just like canon. The verifier
         * and output below both consume normalized floats; omitting this
         * conversion left the level ratio near 32768 and could never prove. */
        shadow_l[f] = ml * gain * SHADOW_NORM;
        shadow_r[f] = mr * gain * SHADOW_NORM;
    }

    /* Feed (canon, shadow) to the verifier per output frame, in the canon's
     * normalized domain. The verifier owns prove/strike/pause + auto-gain. */
    bool was_proven = shadow_verifier_proven(&s_verifier);
    for (int f = 0; f < tap_n; ++f) {
        float cl = (float)canon[f * 2 + 0] * SHADOW_NORM;
        float cr = (float)canon[f * 2 + 1] * SHADOW_NORM;
        shadow_verifier_judge(&s_verifier, cl, cr, shadow_l[f], shadow_r[f]);
    }

    s_info.enabled    = 1;
    s_info.proven     = shadow_verifier_proven(&s_verifier) ? 1 : 0;
    s_info.pauses     = s_verifier.pauses;
    s_info.last_r     = s_verifier.last_r;
    s_info.last_ratio = s_verifier.last_ratio;
    s_info.gain       = shadow_verifier_gain(&s_verifier);
    if (!was_proven && s_info.proven)
        shadow_log_switch("PROVEN: output switches canon -> float shadow mix", tap_n, frames);
    else if (was_proven && !s_info.proven)
        shadow_log_switch("UNPROVEN: output switches float shadow -> canon mix", tap_n, frames);

    /* Revert LOUD: if we were proven and just paused, log DEGRADED once. */
    if (was_proven && !s_info.proven && s_verifier.reverted[0]) {
        snprintf(s_info.last_revert, sizeof(s_info.last_revert), "%s",
                 s_verifier.reverted);
        PSX_DIAGNOSTIC_LOG("[spu_shadow] DEGRADED: reverting to canon SPU mix — %s\n",
                s_verifier.reverted);
        s_verifier.reverted[0] = '\0';
    }

    /* Substitute the float mix ONLY while proven. Otherwise leave the canon
     * output untouched (it is the authoritative output). */
    if (!s_info.proven) return;

    for (int f = 0; f < tap_n; ++f) {
        float l = shadow_l[f] * 32768.0f;
        float r = shadow_r[f] * 32768.0f;
        if (l > 32767.0f) l = 32767.0f; else if (l < -32768.0f) l = -32768.0f;
        if (r > 32767.0f) r = 32767.0f; else if (r < -32768.0f) r = -32768.0f;
        canon[f * 2 + 0] = (int16_t)l;
        canon[f * 2 + 1] = (int16_t)r;
    }
}

void spu_shadow_get_info(SpuShadowInfo* out) {
    if (!out) return;
    *out = s_info;
}
