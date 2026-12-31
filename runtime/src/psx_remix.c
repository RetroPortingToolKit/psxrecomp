/* psx_remix.c -- optional Visual Remix presentation adapter.
 *
 * Rules enforced here (docs/VISUAL_REMIX.md):
 *   - No dlopen / LoadLibrary, no plugin search path, no environment variable.
 *   - Activated only through psx_remix_activate_package(), which the trusted
 *     plugin "psxrecomp.visual_remix" calls for an enabled data-only package.
 *   - Presentation only, read-only inputs. Nothing here reads or writes guest
 *     memory, advances a device or is part of a save state.
 *   - Never active in a netplay match.
 *   - With no remix package enabled: no probe, no log line, no allocation, and
 *     psx_remix_process() returns on one null check. */
#include "psx_remix.h"
#include "psx_remix_depth.h"

#include "psx_netplay.h"
#include "recomp_remix_api.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A mismatched API fails the build instead of misbehaving at run time. */
typedef char psx_remix_requires_api_v1_0[
    (RECOMP_REMIX_API_VERSION_MAJOR == 1u && RECOMP_REMIX_API_VERSION_MINOR == 0u) ? 1 : -1];

static _Atomic(RrmxContext *) s_ctx;
static int s_session_netplay;
/* Present-thread buffers. The core may keep s_frame as its output until the
 * next frame, so both are released only after the context is destroyed. */
static uint32_t *s_frame, *s_mask, *s_depth;   /* s_depth holds floats */
static size_t s_frame_cap, s_mask_cap, s_depth_cap;
static int s_frame_w, s_frame_h;       /* of the picture psx_remix_begin() was called for */

static uint32_t *remix_grow(uint32_t **buffer, size_t *cap, int width, int height) {
    if (width <= 0 || height <= 0 || width > RECOMP_REMIX_MAX_OUTPUT_DIM ||
        height > RECOMP_REMIX_MAX_OUTPUT_DIM)
        return NULL;
    const size_t count = (size_t)width * (size_t)height;
    if (count > *cap) {
        uint32_t *next = (uint32_t *)realloc(*buffer, count * sizeof(uint32_t));
        if (!next) return NULL;
        *buffer = next;
        *cap = count;
    }
    return *buffer;
}

/* Runs on the thread that presents. Only the context goes away here; the
 * buffers stay until the main thread shuts the adapter down. */
static void remix_device_loss(void) {
    RrmxContext *ctx = atomic_exchange(&s_ctx, NULL);
    if (!ctx) return;
    psx_remix_depth_pause();
    rrmx_api_destroy(ctx);
    fprintf(stderr, "[psx_remix] Visual Remix disabled after GPU device loss. Running normally.\n");
}

void psx_remix_begin_session(int netplay) {
    psx_remix_shutdown();
    s_session_netplay = netplay != 0;
}

int psx_remix_activate_package(const char *game_id, const char *display_name,
                               const char *package_root,
                               char *error, size_t error_cap) {
    psx_remix_shutdown();
    if (error && error_cap) error[0] = '\0';
    if (s_session_netplay) {
        /* Reached only with a remix package enabled. */
        if (error && error_cap) snprintf(error, error_cap, "netplay match");
        fprintf(stderr, "[psx_remix] Visual Remix is off in netplay. Running normally.\n");
        return PSX_REMIX_REFUSED_NETPLAY;
    }
    if (!package_root || !package_root[0]) {
        if (error && error_cap) snprintf(error, error_cap, "missing remix package root");
        fprintf(stderr, "[psx_remix] package disabled: missing remix package root\n");
        return RRMX_STATUS_INVALID_ARGUMENT;
    }
    RrmxCreateDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.api_version = RECOMP_REMIX_API_VERSION;
    desc.mode = RECOMP_REMIX_MODE_3D;
    desc.preferred_backend = RRMX_BACKEND_AUTO;
    desc.engine = "psxrecomp";
    desc.platform = "psx";
    desc.game_id = game_id ? game_id : "";
    desc.display_name = (display_name && display_name[0]) ? display_name : desc.game_id;
    desc.package_root = package_root;
    desc.entry_file = "remix.json";

    char local[256] = "";
    RrmxContext *ctx = NULL;
    const RrmxStatus status = rrmx_api_create(&desc, &ctx, local, sizeof(local));
    if (status != RRMX_STATUS_OK || !ctx) {
        const char *message = local[0] ? local : rrmx_api_status_message(status);
        if (ctx) rrmx_api_destroy(ctx);
        if (error && error_cap) snprintf(error, error_cap, "%s", message);
        if (status == RRMX_STATUS_PLATFORM_UNSUPPORTED || status == RRMX_STATUS_CORE_ABSENT)
            fprintf(stderr, "[psx_remix] %s Running normally.\n", message);
        else
            fprintf(stderr, "[psx_remix] package disabled: %s\n", message);
        return status == RRMX_STATUS_OK ? (int)RRMX_STATUS_INVALID_ARGUMENT : (int)status;
    }
    /* Without memory for the depths every picture is described as flat. */
    (void)psx_remix_depth_start();
    atomic_store(&s_ctx, ctx);
    return RRMX_STATUS_OK;
}

int psx_remix_active(void) {
    return atomic_load(&s_ctx) != NULL;
}

uint32_t *psx_remix_begin(int width, int height, const PsxRemixSource *source) {
    if (!atomic_load(&s_ctx)) return NULL;
    int has_mask;
    (void)psx_remix_depth_picture_end(&has_mask);    /* one that was never shown */
    if (psx_netplay_active()) return NULL;
    uint32_t *frame = remix_grow(&s_frame, &s_frame_cap, width, height);
    uint32_t *mask = remix_grow(&s_mask, &s_mask_cap, width, height);
    float *depth = (float *)remix_grow(&s_depth, &s_depth_cap, width, height);
    if (!frame || !mask || !depth) return NULL;
    s_frame_w = width;
    s_frame_h = height;
    /* The depth of this very picture and the HUD over it, worked out while the
     * caller fetches the picture itself. */
    if (source && psx_remix_depth_on()) {
        psx_remix_depth_picture_begin(source, width, height, depth, mask);
        psx_remix_depth_presented(source);
    }
    return frame;
}

const uint32_t *psx_remix_process(const uint32_t *argb, size_t stride_pixels,
                                  int width, int height, const PsxRemixSource *source,
                                  int *out_width, int *out_height) {
    RrmxContext *ctx = atomic_load(&s_ctx);
    if (!ctx) return NULL;
    /* A session that turns into a match keeps the stock picture. */
    if (psx_netplay_active()) return NULL;
    if (!argb || !out_width || !out_height || width <= 0 ||
        stride_pixels < (size_t)width)
        return NULL;
    if (argb != s_frame) {
        uint32_t *frame = psx_remix_begin(width, height, source);
        if (!frame) return NULL;
        /* The finished picture is opaque. */
        for (int y = 0; y < height; y++) {
            const uint32_t *src = argb + (size_t)y * stride_pixels;
            uint32_t *dst = frame + (size_t)y * (size_t)width;
            for (int x = 0; x < width; x++) dst[x] = src[x] | 0xFF000000u;
        }
    }
    if (width != s_frame_w || height != s_frame_h) return NULL;
    uint32_t *const frame = s_frame, *const mask = s_mask;
    float *const depth = (float *)s_depth;
    /* A picture that shows no 3D scene, or one the renderer cannot describe,
     * is flat: 0 all over. */
    int has_mask = 0;
    const int scene = psx_remix_depth_picture_end(&has_mask);
    if (!scene) memset(depth, 0, (size_t)width * (size_t)height * sizeof(float));
    RrmxFrame3D meta;
    memset(&meta, 0, sizeof(meta));
    meta.width = width;
    meta.height = height;
    meta.depth_01 = depth;
    meta.depth_stride_floats = (size_t)width;
    meta.hud_mask_argb = has_mask ? mask : NULL;
    rrmx_api_submit_frame_3d(ctx, &meta);
    if (!rrmx_api_on_frame_argb(ctx, frame, (size_t)width, width, height)) {
        const char *backend = rrmx_api_active_backend_name(ctx);
        if (backend && strcmp(backend, "none") == 0) remix_device_loss();
        return NULL;
    }
    const uint32_t *pixels = NULL;
    int w = 0, h = 0;
    if (!rrmx_api_get_output_frame_argb(ctx, &pixels, &w, &h, NULL) || !pixels ||
        w <= 0 || h <= 0 || w > RECOMP_REMIX_MAX_OUTPUT_DIM || h > RECOMP_REMIX_MAX_OUTPUT_DIM) {
        /* The core changed the base frame in place. */
        pixels = frame;
        w = width;
        h = height;
    }
    *out_width = w;
    *out_height = h;
    return pixels;
}

const char *psx_remix_format_build_version(const char *base, char *out, size_t cap) {
    RrmxBuildInfo info;
    memset(&info, 0, sizeof(info));
    rrmx_api_get_build_info(&info);
    if (!info.core_present || !info.version_tag || !info.version_tag[0] || !out || cap == 0)
        return base;
    snprintf(out, cap, "%s+%s", (base && base[0]) ? base : "dev", info.version_tag);
    return out;
}

void psx_remix_shutdown(void) {
    /* Destroy the context BEFORE any host buffer it may still borrow. */
    RrmxContext *ctx = atomic_exchange(&s_ctx, NULL);
    if (ctx) rrmx_api_destroy(ctx);
    psx_remix_depth_stop();
    free(s_frame);
    free(s_mask);
    free(s_depth);
    s_frame = s_mask = s_depth = NULL;
    s_frame_cap = s_mask_cap = s_depth_cap = 0;
}
