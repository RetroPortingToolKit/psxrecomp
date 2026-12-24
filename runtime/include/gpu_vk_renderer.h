#ifndef PSX_GPU_VK_RENDERER_H
#define PSX_GPU_VK_RENDERER_H

/* gpu_vk_renderer.c — hardware Vulkan renderer backend.
 *
 * Selected via [video] renderer = "vulkan".  Like the GL backend it is
 * GPU-authoritative: VRAM lives as a Vulkan image and present blits straight
 * from it to the swapchain (no per-frame readback).  Vulkan is loaded ENTIRELY
 * at runtime through SDL_Vulkan_LoadLibrary + vkGetInstanceProcAddr, so the exe
 * has no link-time vulkan-1 dependency and gracefully falls back to software on
 * a machine without a Vulkan ICD.
 *
 * The backend supplies its vtable through vk_backend_get() (NULL until a context
 * is created and the pipeline is ready). */

#include <stddef.h>
#include <stdint.h>

struct SDL_Window;

#ifdef __cplusplus
extern "C" {
#endif

/* Create the Vulkan instance/device/swapchain on a window made with
 * SDL_WINDOW_VULKAN.  Returns 1 on success, 0 to fall back to software. */
int  vk_renderer_init_context(struct SDL_Window *win);

/* Tear down all Vulkan objects (idempotent). */
void vk_renderer_shutdown(void);

/* Present the displayed VRAM region straight from the GPU VRAM image to the
 * swapchain (15-bit frames; deterministic, no readback). Returns 1 on success,
 * 0 if the Vulkan path is inactive (caller keeps the CPU present path). */
int  vk_renderer_present_vram(int disp_x, int disp_y, int w, int h,
                              int linear, int force_4_3);

/* GPU-direct native-wide present (mirrors gl_renderer_present_wide_fbo). */
int  vk_renderer_present_wide(int disp_x, int disp_y, int disp_h, int linear);

/* Present an ARGB8888 image as a letterboxed quad (24-bit FMV frames and the
 * display-disabled clear). force_4_3 pillarboxes at native 4:3. */
void vk_renderer_present_cpu(const uint32_t *pixels, int src_w, int src_h,
                             int linear, int force_4_3);
void vk_renderer_present_blank(void);

/* Sync the GPU VRAM image down into the CPU VRAM mirror (screenshots, debug
 * server, 24-bit present). No-op when the Vulkan path is inactive. */
void vk_renderer_sync_cpu(void);

/* After savestate restore: push CPU VRAM into the Vulkan image (see GL twin). */
void vk_renderer_restage_vram_after_savestate(void);

/* Set the present policy: 1=tear-free, 0=IMMEDIATE (lowest latency, may tear),
 * -1=MAILBOX. Tear-free prefers MAILBOX because the frontend already paces
 * frames; unsupported modes fall back to FIFO (always available). */
void vk_renderer_set_present_mode(int mode);
void vk_renderer_set_base_aspect(int num, int den);
void vk_renderer_set_display_aspect(int num, int den);
void vk_renderer_set_integer_scaling(int on);

/* Display refresh in Hz (for the [vkcadence] diagnostics; 0 = unknown). */
void vk_renderer_set_refresh_hz(double hz);

/* Unlocked frames (PSX_X_VK_UNLOCKED): 1 when the last present showed the
 * generated (interpolated) image, 0 for a native/other present. */
int  vk_renderer_last_present_generated(void);
/* Present geometry output `version` (an extra in-between sample) with the crop
 * of the last generated present. Returns 1 when presented. */
int  vk_renderer_present_geometry_extra(uint64_t version);
/* Output version shown by the last generated present; the current geometry
 * output version; alias `from` (the title's prepared midpoint) to `to`. */
uint64_t vk_renderer_last_generated_version(void);
uint64_t vk_renderer_geometry_output(void);
void vk_renderer_geometry_alias(uint64_t from, uint64_t to);
/* PSX_X_VK_UNLOCKED_FENCE: wait (bounded) until the last geometry render is
 * done; 1 = already done, 2 = waited, 0 = still pending. */
int  vk_renderer_geometry_wait(uint64_t timeout_ns);

/* PSX_X_VK_PRESENT_THREAD (OFF by default): vkQueuePresentKHR moves to a
 * present thread that issues each present at its pacer deadline plus a lag
 * (auto: whole refreshes, follows the measured lateness of the emulation
 * thread; PSX_X_VK_PRESENT_THREAD_LAG_MS=x fixes it), so a vblank whose guest
 * work runs past its deadline no longer shifts the present off the refresh
 * grid. set_present_target: perf-counter deadline of the next present (0 = as
 * soon as possible). live_set: live key; returns 0 and fills msg. */
void vk_renderer_set_present_target(uint64_t qpc_deadline);
int  vk_renderer_present_thread_live_set(int on, char *msg, size_t cap);
/* PSX_X_VK_UNLOCKED_THREAD (OFF by default): 1 when ON and its prerequisites
 * (PSX_X_VK_PRESENT_THREAD, PSX_X_VK_FENCE_PACE) are set. main.cpp hands over the
 * pacer deadline of the guest work that follows (and the guest period, QPC). */
int  vk_renderer_ut_active(void);
/* diag PSX_X_VK_UT_DUMP=<dir>: live key PSX_X_VK_UT_DUMP=<n> captures the next n sampler presents. */
int  vk_renderer_ut_dump_request(int n, char *msg, size_t cap);
void vk_renderer_ut_note_guest_deadline(uint64_t deadline, uint64_t period_ticks);

#ifdef __cplusplus
}
#endif

#endif /* PSX_GPU_VK_RENDERER_H */
