/* psx_remix.h -- optional Visual Remix presentation adapter.
 *
 * Compile-time adapter for recomp-remix-api (recomp_remix_api.h). Built only
 * when PSX_ENABLE_VISUAL_REMIX is set; a build without it contains none of
 * this code. See docs/VISUAL_REMIX.md.
 *
 * Presentation only, read-only inputs. The adapter is activated strictly by
 * an enabled data-only mod package that names the trusted plugin
 * "psxrecomp.visual_remix" (mod_builtin_visual_remix.c). There is no runtime
 * library loading, no environment variable, no settings key and no startup
 * probe. With no remix package enabled nothing is logged or allocated and the
 * present-time hooks are one null check.
 *
 * The picture is handed over as a finished frame (RECOMP_REMIX_MODE_3D) with
 * its depth and a mask of the HUD (psx_remix_depth.h) and no draw list: the
 * PS1 GPU receives screen-space primitives with no matrices or mesh identity,
 * so no read-only seam can describe draws correctly. */
#ifndef PSX_REMIX_H
#define PSX_REMIX_H

#include <stddef.h>
#include <stdint.h>

#include "psx_remix_depth.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PSX_REMIX_PLUGIN_ID "psxrecomp.visual_remix"

/* psx_remix_activate_package result when the session is a netplay match.
 * Every other result is an RrmxStatus value; 0 is success. */
#define PSX_REMIX_REFUSED_NETPLAY (-1)

/* Session start, before the mod plan's plugins activate. Drops any remix left
 * from the previous session and records whether this one is a netplay match.
 * A remix is never active in a match. Main thread, presentation stopped. */
void psx_remix_begin_session(int netplay);

/* Activate from the root directory of an enabled package. Fails closed with
 * one log line. Main thread, presentation stopped. */
int psx_remix_activate_package(const char *game_id, const char *display_name,
                               const char *package_root,
                               char *error, size_t error_cap);

/* One atomic load. Any thread. */
int psx_remix_active(void);

/* Process one finished ARGB8888 picture on the thread that presents it. The
 * input, top row first, is not modified unless it is psx_remix_begin()'s own.
 * source says which part of VRAM or of a wide surface the picture shows; NULL
 * when that cannot be told, or when it is a movie, and the picture is then
 * described as flat. Returns the remixed picture, top row first, with its size
 * and a stride of exactly *out_width pixels, or NULL when inactive or when the
 * core produced nothing, so ordinary presentation continues. The pointer stays
 * valid until the next call or psx_remix_shutdown(). */
const uint32_t *psx_remix_process(const uint32_t *argb, size_t stride_pixels,
                                  int width, int height, const PsxRemixSource *source,
                                  int *out_width, int *out_height);

/* For a presenter that has to read its image back first (OpenGL): room for
 * width*height opaque ARGB8888 pixels, top row first, to be given to
 * psx_remix_process() with the same size and source, which then copies
 * nothing. The depth of the picture is worked out meanwhile. NULL when
 * inactive, in a match or out of memory. Present thread. */
uint32_t *psx_remix_begin(int width, int height, const PsxRemixSource *source);

/* ---- beside the game ---------------------------------------------------------
 * When the direct way does not fit into the frame, the core runs on a thread of
 * its own while the game goes on, and each picture is shown one present later.
 * Per present: begin(), start the readback for the slot it names, take() and
 * show the picture before it, submit(). The core context is used by that thread
 * from submit() until take(), by the caller otherwise, never by both. Present
 * thread, unless noted. */
typedef struct PsxRemixHost {
    void *user;
    int (*enter)(void *user);          /* on the thread, first; 0: it cannot be used */
    /* On the thread: wait for the slot's readback and copy it to `to`. */
    int (*fetch)(void *user, int slot, uint32_t *to, int width, int height);
    void (*leave)(void *user);         /* on the thread, last */
} PsxRemixHost;
int  psx_remix_beside_wanted(void);
int  psx_remix_beside_on(void);
int  psx_remix_beside_start(const PsxRemixHost *host);
/* Finishes the picture under way, which is then not shown, and the thread. */
void psx_remix_beside_stop(void);
/* The slot, 0 or 1, or -1: show the stock picture. */
int  psx_remix_beside_begin(int width, int height, const PsxRemixSource *source);
int  psx_remix_beside_pending(void);
/* Waits for the picture under way. NULL when there is none, when its readback
 * failed or when the GPU was lost. Valid until submit(). */
const uint32_t *psx_remix_beside_take(int *out_width, int *out_height);
void psx_remix_beside_submit(void);
/* Whether the picture under way equals the one before it. Waits. */
int  psx_remix_beside_repeats(void);
/* What was presented so far is of the past (a loaded state). Any thread. */
void psx_remix_restart(void);
int  psx_remix_take_restart(void);
/* Before each wait of the frame pacer at normal speed: the time left until the
 * deadline, negative when it has passed. */
void psx_remix_note_pace(double left_ms);

/* Build version text. With no core linked this returns `base` itself (the
 * same pointer, NULL included) and leaves `out` untouched. */
const char *psx_remix_format_build_version(const char *base, char *out, size_t cap);

/* Destroy the remix context first, then release every host buffer. */
void psx_remix_shutdown(void);

#ifdef __cplusplus
}
#endif
#endif
