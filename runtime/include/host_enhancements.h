#ifndef PSXRECOMP_HOST_ENHANCEMENTS_H
#define PSXRECOMP_HOST_ENHANCEMENTS_H

/*
 * The player's host enhancement settings (settings.toml, player_settings.h,
 * the launcher's Display and General pages):
 *
 *   Internal resolution  [video] internal_resolution: Game default or a fixed
 *                        1x..32x; title scale (normally 4x) when unset. Automatic
 *                        resolution, its floor and supersample are the
 *                        [video] dynamic_resolution* and supersample keys.
 *   CRT filter           [video] crt_filter, scanlines, scanline_strength
 *   Image filtering      [video] antialiasing (smooth scaling),
 *                        texture_filtering, fmv_filter, dithering,
 *                        upscaler and fsr_sharpness
 *   Post-processing      [video] antialiasing_mode, bloom, post_shader
 *   Enhanced audio       [audio] spu_hq
 *   Rewind               [video] rewind, rewind_depth, rewind_interval
 *
 * These are player settings, not mods. The title's game.toml [video] /
 * [audio] keys stay its BASELINE: each saved setting replaces its part, and a
 * setting the player never saved keeps the baseline value, except Internal
 * resolution, which uses the initial scale until the player saves another choice.
 *
 * Lifecycle:
 *
 *   settings load (startup, launcher write-back)
 *                                   -> psx_host_enh_player_clear() and one
 *                                      psx_host_enh_player_set() per saved key
 *   reset_mod_owned_presentation()  -> psx_host_enh_reset(): this session's
 *                                      requests start from the player's
 *   renderer setup (session_reboot) -> main.cpp resolves the baseline and the
 *                                      requests (psx_host_enh_resolve) and
 *                                      applies the result
 *
 * They change what this machine shows, plays or keeps, never guest
 * execution, so each player keeps their own in netplay.
 */

#include "internal_resolution.h"

#ifdef __cplusplus
extern "C" {
#endif

/* An option at "Game default": keep the title's baseline value. */
#define PSX_HOST_ENH_DEFAULT (-1)

/* What these player settings can change, in the title's [video] / [audio]
 * terms. */
typedef struct PsxHostLook {
    int screen_kind;            /* 0 raw, 1 crt, 2 composite, 3 trinitron */
    int scanlines;              /* 0/1 */
    int scanline_strength_pct;  /* 0..100 */
    int present_linear;         /* [video] antialiasing: linear present 0/1 */
    int texture_filter;         /* PSX_TEXTURE_FILTER_* (video_texture_filter.h) */
    int fmv_filter;             /* VIDEO_FMV_FILTER_* (config value) */
    int spu_hq;                 /* [audio] spu_hq: SPU float shadow 0/1 */
    int dithering;              /* 0 off, 1 native PS1 grid, 2 fine (OpenGL) */
    int upscaler;               /* [video] upscaler: 0 off, 1 FSR 1 (OpenGL) */
    int fsr_sharpness_pct;      /* [video] fsr_sharpness 0..100 */
} PsxHostLook;

typedef struct PsxHostPostLook {
    int antialiasing;           /* 0 off, 1 FXAA, 2 FXAA HQ */
    float bloom;               /* 0..2 */
    const char* shader;        /* post-effect preset path, empty for none */
} PsxHostPostLook;

/* This session's requests: zero-initialized means the title's baseline. */
typedef struct PsxHostEnhRequests {
    int crt;                    /* a CRT filter setting is saved */
    int crt_screen_kind;        /* PSX_HOST_ENH_DEFAULT or 1..3 */
    int crt_scanlines;          /* PSX_HOST_ENH_DEFAULT, 0 or 1 */
    int crt_strength_pct;       /* 1..100; applies while crt_scanlines is 1 */
    int image;                  /* an image filtering setting is saved */
    int image_smoothing;        /* PSX_HOST_ENH_DEFAULT, 0 sharp or 1 smooth */
    int image_texture_filter;   /* PSX_HOST_ENH_DEFAULT or PSX_TEXTURE_FILTER_* */
    int image_fmv_filter;       /* PSX_HOST_ENH_DEFAULT or VIDEO_FMV_FILTER_* */
    int image_dithering;        /* PSX_HOST_ENH_DEFAULT or 0..2 */
    int image_upscaler;         /* PSX_HOST_ENH_DEFAULT, 0 off or 1 FSR 1 */
    int image_fsr_sharpness;    /* 0..100; applies while FSR 1 is chosen */
    int audio;                  /* 0 baseline, 1 on, 2 off */
    int rewind;                 /* Rewind on */
    int rewind_depth;           /* 50 / 100 / 150 / 200 */
    int rewind_interval;        /* 1 / 4 / 8 / 12 / 15 */
    int resolution;             /* Internal resolution applies (always, from
                                 * the player's settings) */
    int resolution_value;       /* PSX_IR_UNSET (Game default) or a PSX_IR_*
                                 * value (internal_resolution.h), Auto included;
                                 * not PSX_HOST_ENH_DEFAULT, which is
                                 * PSX_IR_DISPLAY's encoding */
    int resolution_min;         /* PSX_IR_UNSET keeps the title's floor */
    int resolution_supersample; /* 0 keeps the title's factor, else milli */
    int resolution_dynamic;     /* 0 follows resolution, 1 off, 2 on */
    int post;                   /* a post-processing setting is saved */
    int post_antialiasing;      /* PSX_HOST_ENH_DEFAULT or 0..2 */
    int post_bloom;             /* Game default, off or on */
    int post_bloom_pct;         /* 1..200 */
    int post_shader_mode;       /* Game default, off or custom */
    char post_shader[4096];
} PsxHostEnhRequests;

/* The session's internal resolution in main.cpp's terms: the value
 * (PSX_IR_UNSET: the legacy [video] supersampling factor stands) and whether
 * dynamic resolution steps under it. */
typedef struct PsxHostResolution {
    int internal_resolution;
    int dynamic_resolution;
    int dynamic_resolution_min;
    int supersample_milli;
} PsxHostResolution;

#define PSX_HOST_ENH_STRENGTH_DEFAULT 50
#define PSX_HOST_ENH_FSR_SHARPNESS_DEFAULT 90
#define PSX_HOST_ENH_REWIND_DEPTH_DEFAULT 50
#define PSX_HOST_ENH_REWIND_INTERVAL_DEFAULT 15
/* Optional title.toml [build] definitions entry, e.g. PSX_TITLE_DEFAULT_SCALE=3.
 * Only seeds an unset player preference. Explicit choices still win. */
#ifndef PSX_TITLE_DEFAULT_SCALE
#define PSX_TITLE_DEFAULT_SCALE 4
#endif
#if PSX_TITLE_DEFAULT_SCALE < 1 || PSX_TITLE_DEFAULT_SCALE > 32
#error "PSX_TITLE_DEFAULT_SCALE must be an integer from 1 to 32"
#endif
#define PSX_HOST_ENH_RESOLUTION_DEFAULT PSX_IR_SCALE(PSX_TITLE_DEFAULT_SCALE)

/* The effective look: the baseline, with every part a saved setting names
 * replaced. Pure. */
static inline PsxHostLook psx_host_enh_resolve(const PsxHostLook* baseline,
                                               const PsxHostEnhRequests* req) {
    PsxHostLook out = *baseline;
    if (req->crt) {
        if (req->crt_screen_kind != PSX_HOST_ENH_DEFAULT)
            out.screen_kind = req->crt_screen_kind;
        if (req->crt_scanlines != PSX_HOST_ENH_DEFAULT) {
            out.scanlines = req->crt_scanlines ? 1 : 0;
            /* The strength belongs to the player's own scanlines; Game
             * default keeps the title's look, its strength included. */
            if (out.scanlines) out.scanline_strength_pct = req->crt_strength_pct;
        }
    }
    if (req->image) {
        if (req->image_smoothing != PSX_HOST_ENH_DEFAULT)
            out.present_linear = req->image_smoothing ? 1 : 0;
        if (req->image_texture_filter != PSX_HOST_ENH_DEFAULT)
            out.texture_filter = req->image_texture_filter;
        if (req->image_fmv_filter != PSX_HOST_ENH_DEFAULT)
            out.fmv_filter = req->image_fmv_filter;
        if (req->image_dithering != PSX_HOST_ENH_DEFAULT)
            out.dithering = req->image_dithering;
        if (req->image_upscaler != PSX_HOST_ENH_DEFAULT) {
            out.upscaler = req->image_upscaler ? 1 : 0;
            /* The sharpness belongs to the player's own FSR choice; Game
             * default keeps the title's look, its sharpness included. */
            if (out.upscaler) out.fsr_sharpness_pct = req->image_fsr_sharpness;
        }
    }
    if (req->audio) out.spu_hq = req->audio == 1;
    return out;
}

/* Resolve host post effects over the title baseline. */
static inline PsxHostPostLook psx_host_enh_resolve_post(
        const PsxHostPostLook* baseline, const PsxHostEnhRequests* req) {
    PsxHostPostLook out = *baseline;
    if (req->post) {
        if (req->post_antialiasing != PSX_HOST_ENH_DEFAULT)
            out.antialiasing = req->post_antialiasing;
        if (req->post_bloom != PSX_HOST_ENH_DEFAULT)
            out.bloom = req->post_bloom ? req->post_bloom_pct / 100.0f : 0.0f;
        if (req->post_shader_mode != PSX_HOST_ENH_DEFAULT)
            out.shader = req->post_shader_mode ? req->post_shader : "";
    }
    return out;
}

/* Native when not requested; Game default preserves the title baseline. Auto
 * enables dynamic resolution, with an explicit dynamic choice taking priority. */
static inline PsxHostResolution psx_host_enh_resolve_resolution(
        const PsxHostResolution* baseline, const PsxHostEnhRequests* req) {
    /* No request is the native reference; a saved Game default opts into the
     * title baseline. Fresh profiles select the initial scale. */
    PsxHostResolution out = {PSX_IR_NATIVE, 0, baseline->dynamic_resolution_min, 1000};
    if (req->resolution) {
        out = *baseline;
        if (req->resolution_value != PSX_IR_UNSET) {
            out.internal_resolution = req->resolution_value;
            out.dynamic_resolution = psx_ir_is_auto(req->resolution_value) ? 1 : 0;
        }
        if (req->resolution_min != PSX_IR_UNSET)
            out.dynamic_resolution_min = req->resolution_min;
        if (req->resolution_supersample > 0)
            out.supersample_milli = req->resolution_supersample;
        if (req->resolution_dynamic)
            out.dynamic_resolution = req->resolution_dynamic == 2;
    }
    return out;
}

/* An explicit player factor also scales native/fixed/legacy targets. Title
 * defaults retain their historical fixed-scale behavior. */
static inline int psx_host_enh_render_scale(int value, int ref_lines,
        int display_px_h, int s_max, int ss_milli, int max_display_lines,
        int legacy_scale, int explicit_factor) {
    if (explicit_factor && (psx_ir_is_scale(value) || value == PSX_IR_NATIVE ||
                            value == PSX_IR_UNSET)) {
        const int base = psx_ir_is_scale(value) ? PSX_IR_SCALE_BASE - value
            : value == PSX_IR_NATIVE ? 1 : legacy_scale > 0 ? legacy_scale : 1;
        const long long scaled = ((long long)base * psx_ss_milli_clamp(ss_milli) + 999) / 1000;
        return scaled > s_max ? s_max : scaled < 1 ? 1 : (int)scaled;
    }
    return psx_resolve_internal_scale_ss_cap(value, ref_lines, display_px_h,
                                            s_max, ss_milli, max_display_lines);
}

/* Session start: this session's requests become the player's settings. */
void psx_host_enh_reset(void);

/* The player's settings, kept across sessions. clear() is a fresh profile
 * (Internal resolution at the initial scale, nothing else); set() records one validated
 * settings.toml value by its "section.key" id and returns 0 for an id that is
 * not one of these settings. Neither touches the running session. */
void psx_host_enh_player_clear(void);
int  psx_host_enh_player_set(const char* id, const char* value);

/* A copy of this session's requests. */
void psx_host_enh_requests(PsxHostEnhRequests* out);

/* Setting text -> encoding. Unknown text gives the option's default
 * (Game default, or the documented number), never an error. */
int psx_host_enh_parse_screen_kind(const char* text);   /* default crt composite trinitron */
int psx_host_enh_parse_tristate(const char* text);      /* default on off */
int psx_host_enh_parse_strength(const char* text);      /* "1".."100" */
int psx_host_enh_parse_smoothing(const char* text);     /* default smooth sharp */
int psx_host_enh_parse_texture_filter(const char* text);/* default nearest bilinear stable xbr */
int psx_host_enh_parse_fmv_filter(const char* text);    /* default nearest bilinear sharp bicubic */
int psx_host_enh_parse_dithering(const char* text);     /* default off native fine */
int psx_host_enh_parse_upscaler(const char* text);      /* default off fsr1 */
int psx_host_enh_parse_fsr_sharpness(const char* text); /* 0..100, else 90 */
int psx_host_enh_parse_rewind_depth(const char* text);  /* "50" "100" "150" "200" */
int psx_host_enh_parse_rewind_interval(const char* text);/* "1" "4" "8" "12" "15" */
/* "default" -> PSX_IR_UNSET; fixed 1x..32x and legacy height ids are retained.
 * Missing/unknown option text uses the initial scale. */
int psx_host_enh_parse_internal_resolution(const char* text);
int psx_host_enh_parse_resolution_min(const char* text);
int psx_host_enh_parse_supersample(const char* text);
int psx_host_enh_parse_post_aa(const char* text);

#ifdef __cplusplus
}
#endif

#endif
