#ifndef PSX_PRESENTATION_GPU_H
#define PSX_PRESENTATION_GPU_H
#include "presentation_draw.h"
#ifdef __cplusplus
extern "C" {
#endif

enum {
    PSX_PRESENTATION_TEXTURED = 1, PSX_PRESENTATION_RAW_TEXTURE = 2,
    PSX_PRESENTATION_MASK_SET = 4, PSX_PRESENTATION_MASK_CHECK = 8,
    PSX_PRESENTATION_DITHER = 16
};
typedef struct PsxPresentationMaterial {
    uint64_t texture_version; /* retained immutable native-word texture */
    uint32_t flags, texture_window;
    uint16_t texpage, clut_x, clut_y;
    int16_t semi; /* -1 opaque, otherwise PS1 mode 0..3 */
    int16_t clip[4]; /* inclusive native VRAM draw area */
    uint16_t uv_limits[4];
    uint8_t filter; /* 0 nearest, 1 bilinear, 2 stable, 3 xBR */
} PsxPresentationMaterial;

/* Source-geometry integration for OpenGL and Vulkan. Calls serialize with
 * the renderer owner. Vulkan records the copy inline in native command order.
 * Unsupported backends return failure and keep ordinary presentation.
 * Snapshot copies stay on the GPU. No guest VRAM or GTE/CPU state is written.
 * A successful snapshot owns one reference; release every acquired reference.
 * Handles cannot revive after eviction or context recreation. */
uint64_t psx_presentation_gpu_snapshot(void);
/* Transfer user to callback on success. The ordered render-thread record
 * captures resources before subsequent native drawing, then calls ready on
 * the GL owner. Bounded to four queued captures. Zero means no transfer.
 * With no render thread, executes on the current renderer owner. */
typedef void (*PsxPresentationSnapshotReady)(void *user,uint64_t version);
int psx_presentation_gpu_snapshot_async(PsxPresentationSnapshotReady ready,void *user);
/* Full-VRAM forensic history owns a separate 64-version pool; the material
 * pool and its four queued captures keep their existing capacity. Replace
 * releases previous on the GL owner, before the ordered new capture. On zero,
 * no reference or callback has transferred. No GPU->CPU read occurs here. */
int psx_presentation_gpu_history_replace_async(uint64_t previous,
    PsxPresentationSnapshotReady ready,void *user);
/* Explicit export of one retained native-word image; never changes guest VRAM. */
int psx_presentation_gpu_snapshot_read_vram(uint64_t version,uint16_t *out);
/* Register before capture. Called after the render worker drains and before
 * context-owned history images are destroyed, so CPU history can preserve them. */
void psx_presentation_gpu_history_set_shutdown(void (*preserve)(void));
/* Lifecycle/debug mutation only: acquire before locking producer-owned data. */
void psx_presentation_gpu_acquire(void);
int psx_presentation_gpu_retain(uint64_t version);
void psx_presentation_gpu_release(uint64_t version);
/* Draw into a private VRAM-space target at the current output resolution.
 * Resolution changes reject old output until freshly rendered. Commands keep their
 * input order. Resource indices select materials; no correspondence is inferred.
 * Failed validation leaves the previous completed output intact. */
int psx_presentation_gpu_render(const PsxPresentationTriangle *triangles,
    uint32_t count, const PsxPresentationMaterial *materials, uint32_t material_count);
uint64_t psx_presentation_gpu_output_version(void);
/* Nonblocking completion check for exactly that private output generation. */
int psx_presentation_gpu_output_ready(uint64_t output_version);
/* Optional title producer, invoked on the GL owner at the ordinary native
 * present boundary. repeated means the same native display region was shown
 * last time. Select an already prepared, GPU-ready private target; output_crop
 * is x,y,width,height in that target. Never execute guest code, read mutable
 * guest state, wait for a scene, or shift the native presentation deadline.
 * A zero result keeps the ordinary native display. Register before starting
 * the renderer or while holding its context. */
typedef int (*PsxPresentationProvider)(void *user,int display_x,int display_y,
    int width,int height,int repeated,int output_crop[4]);
void psx_presentation_gpu_set_provider(PsxPresentationProvider provider,void *user);

/* Optional companion to the ordinary midpoint provider. Runs on the GL owner
 * in available time before a native deadline, using the same immutable pair.
 * Return the private output version rendered for alpha, or zero on refusal.
 * Display-rate extras currently require OpenGL. Passing NULL disables them. */
typedef uint64_t (*PsxPresentationPrepareFn)(void *user, double alpha);
void psx_presentation_gpu_set_display_rate(PsxPresentationPrepareFn prepare);
/* Optional-image target, never the guest's logic or native-image rate.
 * Zero follows the current display; explicit rates are 1..1000 images/sec.
 * Returns 0 for an invalid value without changing the previous selection.
 * May change on the emulation thread; old optional slots are invalidated.
 * Removing the display-rate producer resets the target to zero. */
int psx_presentation_gpu_set_target_fps(int frames_per_second);
int psx_presentation_gpu_target_fps(void);
/* Vulkan (PSX_X_VK_UNLOCKED): render the display-rate sample for alpha with the
 * registered callback (0 = refused / none registered), and whether a callback
 * is registered. Emulation thread only. */
uint64_t psx_presentation_vk_prepare(double alpha);
int psx_presentation_vk_available(void);
/* Full-rate titles (a new guest image every VBlank) never repeat a native
 * buffer, so no midpoint present ever arms the extras above. With this set,
 * the ordinary native VRAM present arms them too: the native image stays
 * exactly as drawn and only the in-between slots are prepared. The prepare
 * alpha keeps its psx_presentation_extra_slot() meaning (0.5 at this native
 * present through 1.0 at the next); a title maps it onto its own pair. The
 * output crop is the native display rectangle, so the title renders into
 * that VRAM-space region of the private target. Post effects are not armed.
 * Default off; titles clear it on deactivation. */
void psx_presentation_gpu_set_native_display_rate(int enabled);
/* Separate opt-in for a producer that redraws the complete native-wide view.
 * The provider receives the real wide width at the native boundary; its extra
 * output occupies {0,display_y,wide_width,height} in the private target. Never
 * enable this for a producer that only redraws the canonical 4:3 rectangle.
 * Default off; removal of the display-rate producer clears the selection. */
void psx_presentation_gpu_set_wide_display_rate(int enabled);
/* Main-thread scheduling query; does not inspect render-thread callbacks. */
int psx_presentation_gpu_wide_display_rate_requested(void);
/* Emulation-thread query: a title has a display-rate producer registered.
 * The host uses it to publish display-rate timing without the
 * PSX_GEOMETRY_DISPLAY_RATE development switch. */
int psx_presentation_gpu_display_rate_requested(void);
/* Debug/export only: RGBA bytes, row zero is native VRAM row y. This explicit
 * readback is never part of snapshot capture or regular intermediate rendering. */
int psx_presentation_gpu_read_rgba(uint8_t *out, size_t capacity,
    int x, int y, int width, int height);
/* Export the requested native-coordinate rectangle at the private target's
 * actual internal resolution, preserving its raster pixels without downsampling. */
int psx_presentation_gpu_write_png(const char *path,int x,int y,int width,int height);
/* Debug-only qualification: temporarily changes one native texel, proves old
 * and new retained versions by rendered pixels, then restores that texel. */
int psx_presentation_gpu_test_versions(void);
#ifdef __cplusplus
}
#endif
#endif
