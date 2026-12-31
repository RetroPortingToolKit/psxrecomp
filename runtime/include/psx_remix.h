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
 * input is never modified. bottom_up says the first input row is the bottom
 * one (an OpenGL readback). source says which part of VRAM or of a wide
 * surface the picture shows; NULL when that cannot be told, or when it is a
 * movie, and the picture is then described as flat. Returns the remixed picture, top row first, with
 * its size and a stride of exactly *out_width pixels, or NULL when inactive
 * or when the core produced nothing, so ordinary presentation continues. The
 * pointer stays valid until the next call or psx_remix_shutdown(). */
const uint32_t *psx_remix_process(const uint32_t *argb, size_t stride_pixels,
                                  int width, int height, int bottom_up,
                                  const PsxRemixSource *source,
                                  int *out_width, int *out_height);

/* A width*height scratch picture for a presenter that has to read its image
 * back first (OpenGL). NULL when inactive or out of memory. Present thread. */
uint32_t *psx_remix_window_buffer(int width, int height);

/* Build version text. With no core linked this returns `base` itself (the
 * same pointer, NULL included) and leaves `out` untouched. */
const char *psx_remix_format_build_version(const char *base, char *out, size_t cap);

/* Destroy the remix context first, then release every host buffer. */
void psx_remix_shutdown(void);

#ifdef __cplusplus
}
#endif
#endif
