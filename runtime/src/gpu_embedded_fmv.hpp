#pragma once

#include "gpu_hd_textures.h"

// Private boundary between the guest MDEC observer and GL texture residency.
// Only the owning thread may inspect native VRAM, including the render
// thread's private copy. Stream positions always come from the guest.
namespace embedded_fmv {
bool enabled();
bool armed();
void attach(bool have_vram);
void reset();
void invalidate(int x, int y, int w, int h);
void uploaded(int x, int y, int w, int h, const uint16_t *vram);
void begin_copy(int sx, int sy, int dx, int dy, int w, int h, bool track_still);
void end_copy(const uint16_t *vram);
int acquire(uint16_t page, const int *uv, uint32_t window, int semi,
            const uint16_t *vram, uint64_t generation, GpuHdTextureImage *out);

// Only the texture pack can authorize a still copied before the first decode.
struct StillCopy { int sx, sy, x, y, w, h; };
int acquire_still(const StillCopy& copy, int page_x, int page_y, int semi,
                  GpuHdTextureImage *out);
}
