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
#include "psx_remix_worker.h"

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
/* One picture with all that belongs to it. The core may keep a frame as its
 * output until the next one, so slots take turns and are released only after
 * the context is destroyed. The direct way uses the first slot alone. */
typedef struct Slot {
    uint32_t *frame, *mask, *depth;       /* depth holds floats */
    size_t frame_cap, mask_cap, depth_cap;
    int w, h;
    PsxRemixPicture picture;              /* its depth and mask, on their way */
    const uint32_t *out;                  /* the core's answer, NULL when there is none */
    int out_w, out_h;
    int fetched, lost, same;
    double ms;
} Slot;
static Slot s_slot[2];

/* ---- beside the game: the core on a thread, shown one present later ------ */
static struct {
    PsxRemixWorker *worker;               /* runs the core; NULL: the direct way */
    PsxRemixHost host;
    int next;                             /* the slot of the picture being taken */
    int pending;                          /* the other one is with the worker */
} s_beside;
static atomic_int s_restart, s_entered, s_compare;

/* Whether the direct way fits, from the time the pacer had left. */
#define FIT_WINDOW 120
#define FIT_BACK_WINDOW 600
static struct {
    int frames, short_of;
    int beside, back;                     /* what is wanted */
    int returned;                         /* the direct way was tried again once */
    int shown;                            /* a picture went through since the last note */
    double job_ms;                        /* what one took on the worker, smoothed */
} s_fit;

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
    psx_remix_beside_stop();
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

/* Room for a picture; its depth and the HUD over it are worked out while the
 * caller fetches the picture itself. */
static int slot_begin(Slot *slot, int width, int height, const PsxRemixSource *source) {
    int has_mask;
    if (!atomic_load(&s_ctx)) return 0;
    (void)psx_remix_depth_picture_end(&slot->picture, &has_mask);   /* one never shown */
    if (psx_netplay_active()) return 0;
    uint32_t *frame = remix_grow(&slot->frame, &slot->frame_cap, width, height);
    uint32_t *mask = remix_grow(&slot->mask, &slot->mask_cap, width, height);
    uint32_t *depth = remix_grow(&slot->depth, &slot->depth_cap, width, height);
    if (!frame || !mask || !depth) return 0;
    slot->w = width;
    slot->h = height;
    if (source && psx_remix_depth_on()) {
        psx_remix_depth_picture_begin(source, width, height, (float *)depth, mask,
                                      &slot->picture);
        psx_remix_depth_presented(source);
    }
    return 1;
}

/* Hand a complete picture to the core and note its answer. */
static void slot_run(RrmxContext *ctx, Slot *slot) {
    const int width = slot->w, height = slot->h;
    slot->out = NULL;
    slot->lost = 0;
    /* A picture that shows no 3D scene, or one the renderer cannot describe,
     * is flat: 0 all over. */
    int has_mask = 0;
    const int scene = psx_remix_depth_picture_end(&slot->picture, &has_mask);
    if (!scene) memset(slot->depth, 0, (size_t)width * (size_t)height * sizeof(float));
    RrmxFrame3D meta;
    memset(&meta, 0, sizeof(meta));
    meta.width = width;
    meta.height = height;
    meta.depth_01 = (const float *)slot->depth;
    meta.depth_stride_floats = (size_t)width;
    meta.hud_mask_argb = has_mask ? slot->mask : NULL;
    rrmx_api_submit_frame_3d(ctx, &meta);
    if (!rrmx_api_on_frame_argb(ctx, slot->frame, (size_t)width, width, height)) {
        const char *backend = rrmx_api_active_backend_name(ctx);
        slot->lost = backend && strcmp(backend, "none") == 0;
        return;
    }
    const uint32_t *pixels = NULL;
    int w = 0, h = 0;
    if (!rrmx_api_get_output_frame_argb(ctx, &pixels, &w, &h, NULL) || !pixels ||
        w <= 0 || h <= 0 || w > RECOMP_REMIX_MAX_OUTPUT_DIM || h > RECOMP_REMIX_MAX_OUTPUT_DIM) {
        /* The core changed the base frame in place. */
        pixels = slot->frame;
        w = width;
        h = height;
    }
    slot->out = pixels;
    slot->out_w = w;
    slot->out_h = h;
}

uint32_t *psx_remix_begin(int width, int height, const PsxRemixSource *source) {
    if (!atomic_load(&s_ctx)) return NULL;
    psx_remix_beside_stop();              /* one way at a time */
    return slot_begin(&s_slot[0], width, height, source) ? s_slot[0].frame : NULL;
}

const uint32_t *psx_remix_process(const uint32_t *argb, size_t stride_pixels,
                                  int width, int height, const PsxRemixSource *source,
                                  int *out_width, int *out_height) {
    RrmxContext *ctx = atomic_load(&s_ctx);
    Slot *slot = &s_slot[0];
    if (!ctx) return NULL;
    /* A session that turns into a match keeps the stock picture. */
    if (psx_netplay_active()) return NULL;
    if (!argb || !out_width || !out_height || width <= 0 ||
        stride_pixels < (size_t)width)
        return NULL;
    if (argb != slot->frame) {
        uint32_t *frame = psx_remix_begin(width, height, source);
        if (!frame) return NULL;
        /* The finished picture is opaque. */
        for (int y = 0; y < height; y++) {
            const uint32_t *src = argb + (size_t)y * stride_pixels;
            uint32_t *dst = frame + (size_t)y * (size_t)width;
            for (int x = 0; x < width; x++) dst[x] = src[x] | 0xFF000000u;
        }
    }
    if (width != slot->w || height != slot->h) return NULL;
    slot_run(ctx, slot);
    if (slot->lost) remix_device_loss();
    if (!slot->out) return NULL;
    s_fit.shown = 1;
    *out_width = slot->out_w;
    *out_height = slot->out_h;
    return slot->out;
}

/* ---- beside the game ----------------------------------------------------- */

enum { JOB_ENTER, JOB_PICTURE, JOB_LEAVE };
typedef struct Job { int code, slot; } Job;

/* On the worker. Between submit() and take() the slot and the context are its
 * own; the presenting thread touches neither. */
static void beside_run(const void *data) {
    const Job *job = (const Job *)data;
    const PsxRemixHost *host = &s_beside.host;
    if (job->code == JOB_ENTER) {
        atomic_store(&s_entered, !host->enter || host->enter(host->user));
        return;
    }
    if (job->code == JOB_LEAVE) {
        if (host->leave) host->leave(host->user);
        return;
    }
    Slot *slot = &s_slot[job->slot];
    const double t0 = psx_remix_worker_clock_ms();
    slot->out = NULL;
    slot->lost = slot->same = 0;
    slot->fetched = host->fetch(host->user, job->slot, slot->frame, slot->w, slot->h);
    if (slot->fetched) {
        const Slot *before = &s_slot[job->slot ^ 1];
        if (atomic_load(&s_compare) && before->w == slot->w && before->h == slot->h)
            slot->same = memcmp(before->frame, slot->frame,
                                (size_t)slot->w * (size_t)slot->h * sizeof(uint32_t)) == 0;
        slot_run(atomic_load(&s_ctx), slot);
    }
    slot->ms = psx_remix_worker_clock_ms() - t0;
}

static int beside_give(int code, int slot) {
    Job *job = (Job *)psx_remix_worker_begin(s_beside.worker, sizeof(*job));
    if (!job) return 0;
    job->code = code;
    job->slot = slot;
    psx_remix_worker_commit(s_beside.worker);
    psx_remix_worker_wake(s_beside.worker);
    return 1;
}

int psx_remix_beside_on(void) { return s_beside.worker != NULL; }

int psx_remix_beside_start(const PsxRemixHost *host) {
    if (s_beside.worker) return 1;
    if (!atomic_load(&s_ctx) || psx_netplay_active()) return 0;
    s_beside.host = *host;
    s_beside.next = s_beside.pending = 0;
    atomic_store(&s_entered, 0);
    atomic_store(&s_restart, 0);
    s_beside.worker = psx_remix_worker_start(beside_run, 4096);
    if (!s_beside.worker) return 0;
    beside_give(JOB_ENTER, 0);
    psx_remix_worker_join(s_beside.worker);
    if (atomic_load(&s_entered)) return 1;
    psx_remix_beside_stop();
    s_fit.beside = 0;
    s_fit.returned = 1;
    return 0;
}

void psx_remix_beside_stop(void) {
    if (!s_beside.worker) return;
    beside_give(JOB_LEAVE, 0);
    psx_remix_worker_stop(s_beside.worker);
    s_beside.worker = NULL;
    s_beside.pending = 0;
}

int psx_remix_beside_begin(int width, int height, const PsxRemixSource *source) {
    if (!s_beside.worker || !slot_begin(&s_slot[s_beside.next], width, height, source)) return -1;
    return s_beside.next;
}

int psx_remix_beside_pending(void) { return s_beside.pending; }

const uint32_t *psx_remix_beside_take(int *out_width, int *out_height) {
    if (!s_beside.pending) return NULL;
    psx_remix_worker_join(s_beside.worker);
    s_beside.pending = 0;
    Slot *slot = &s_slot[s_beside.next ^ 1];
    s_fit.shown = 1;
    s_fit.job_ms = s_fit.job_ms > 0 ? s_fit.job_ms * 0.95 + slot->ms * 0.05 : slot->ms;
    if (slot->lost) {
        remix_device_loss();
        return NULL;
    }
    if (!slot->fetched) return NULL;
    /* No answer: the picture itself keeps its place. */
    *out_width = slot->out ? slot->out_w : slot->w;
    *out_height = slot->out ? slot->out_h : slot->h;
    return slot->out ? slot->out : slot->frame;
}

void psx_remix_beside_submit(void) {
    if (!s_beside.worker || s_beside.pending) return;
    if (!beside_give(JOB_PICTURE, s_beside.next)) return;
    s_beside.pending = 1;
    s_beside.next ^= 1;
}

int psx_remix_beside_repeats(void) {
    if (!s_beside.pending) return 0;
    psx_remix_worker_join(s_beside.worker);
    return s_slot[s_beside.next ^ 1].same;
}

void psx_remix_restart(void) { atomic_store(&s_restart, 1); }
int psx_remix_take_restart(void) { return atomic_exchange(&s_restart, 0); }

/* ---- which way ----------------------------------------------------------- */

void psx_remix_note_pace(double left_ms) {
    if (!s_fit.shown) return;             /* nothing of ours in this frame */
    s_fit.shown = 0;
    if (!s_fit.beside) {
        /* Three of four frames in two seconds came too late for the pacer. A
         * load or a hitch does not reach that, and is made up for. */
        s_fit.short_of += left_ms <= 0;
        if (++s_fit.frames < FIT_WINDOW) return;
        s_fit.beside = s_fit.short_of * 4 >= FIT_WINDOW * 3;
    } else {
        /* Back only once, and only when the core's whole time would fit into
         * what was left for ten seconds, with a third to spare. */
        s_fit.short_of += left_ms < s_fit.job_ms * 1.33 + 1.0;
        if (++s_fit.frames < FIT_BACK_WINDOW) return;
        s_fit.back = !s_fit.returned && s_fit.short_of * 50 <= FIT_BACK_WINDOW;
        atomic_store(&s_compare, s_fit.back);
    }
    s_fit.frames = s_fit.short_of = 0;
}

int psx_remix_beside_wanted(void) {
    if (!s_fit.beside) return 0;
    /* The change drops the picture under way: only when there is none, or when
     * it is the one that was just shown. */
    if (s_beside.worker && s_fit.back &&
        (!s_beside.pending || psx_remix_beside_repeats())) {
        memset(&s_fit, 0, sizeof(s_fit));
        s_fit.returned = 1;
        atomic_store(&s_compare, 0);
        return 0;
    }
    return 1;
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
    psx_remix_beside_stop();
    /* Destroy the context BEFORE any host buffer it may still borrow. */
    RrmxContext *ctx = atomic_exchange(&s_ctx, NULL);
    if (ctx) rrmx_api_destroy(ctx);
    psx_remix_depth_stop();
    for (int i = 0; i < 2; i++) {
        free(s_slot[i].frame);
        free(s_slot[i].mask);
        free(s_slot[i].depth);
    }
    memset(s_slot, 0, sizeof(s_slot));
    memset(&s_fit, 0, sizeof(s_fit));
    atomic_store(&s_compare, 0);
    atomic_store(&s_restart, 0);
}
