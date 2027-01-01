#ifndef PSXRECOMP_PSX_VIDEO_TIMING_H
#define PSXRECOMP_PSX_VIDEO_TIMING_H

/* Frame timing follows the GPU's live video standard.
 *
 * On hardware the scanline count per frame (NTSC 263 / PAL 314) and so the
 * VBlank rate come from GP1(08h) bit 3, whatever the console or disc region.
 * The GPU reports every change of that bit here (GP1(08h), GP1(00h) reset,
 * power-on, snapshot restore); VBlank scheduling (interrupts.c), the Timer 1
 * HBlank clock (timers.c) and host frame pacing (main.cpp) all read it.
 *
 * The frame period is live: the frame in progress ends once its elapsed
 * cycles reach the CURRENT standard's period, the way a scanline counter
 * running against the new line total would end the field. From the next
 * frame on the period is exactly the new standard's. No extra state is
 * needed across savestates: the GPU snapshot carries the mode bit.
 *
 * Both periods are the hardware frame. NTSC: 263 lines x 3413 GPU dots at
 * 53.693175 MHz is 566204 CPU cycles (59.82 Hz); with GP1(08h) bit 5
 * (interlace) a field is 262.5 lines, 565127 cycles (59.93 Hz). PAL: 314
 * lines x 3406 dots at 53.203425 MHz is 680823 cycles (49.75 Hz); interlaced,
 * a field is 312.5 lines, 677571 cycles (49.99 Hz). SPU and CD-ROM run on the
 * CPU clock, so a round 60 Hz or 50 Hz VBlank runs fast against audio. */

#include <stdint.h>
#include "psx_board_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#if PSX_BOARD_EXTERNAL
/* Board-relative CPU time. The nominal frame model is inherited from the
 * shared runtime; actual arcade scanout qualification is a separate observer. */
#define PSX_VBLANK_CYCLES_NTSC   (PSX_BOARD_CPU_HZ / 60u)
#define PSX_VBLANK_CYCLES_NTSC_INTERLACED PSX_VBLANK_CYCLES_NTSC
#define PSX_VBLANK_CYCLES_PAL    (PSX_BOARD_CPU_HZ / 50u)
#define PSX_VBLANK_CYCLES_PAL_INTERLACED PSX_VBLANK_CYCLES_PAL
#else
#define PSX_VBLANK_CYCLES_NTSC   566204u  /* 33.8688 MHz * 263 * 3413 / 53.693175 MHz */
#define PSX_VBLANK_CYCLES_NTSC_INTERLACED 565127u  /* the same with 262.5 lines */
#define PSX_VBLANK_CYCLES_PAL    680823u  /* 33.8688 MHz * 314 * 3406 / 53.203425 MHz */
#define PSX_VBLANK_CYCLES_PAL_INTERLACED 677571u  /* the same with 312.5 lines */
#endif
#define PSX_LINES_PER_FRAME_NTSC 263u
#define PSX_LINES_PER_FRAME_PAL  314u
/* Timer 1 HBlank clock: one frame's cycles spread over its scanlines,
 * truncated (NTSC 566204 / 263 = 2152, PAL 680823 / 314 = 2168). A line is
 * as long in interlaced modes. */
#define PSX_HBLANK_CYCLES_NTSC   (PSX_VBLANK_CYCLES_NTSC / PSX_LINES_PER_FRAME_NTSC)
#define PSX_HBLANK_CYCLES_PAL    (PSX_VBLANK_CYCLES_PAL / PSX_LINES_PER_FRAME_PAL)

/* Live values for the current standard. Written only through
 * psx_video_timing_set_pal() and _set_interlaced(); read on hot paths. */
extern uint32_t g_psx_vblank_cycles;
extern uint32_t g_psx_hblank_cycles;
extern uint32_t g_psx_lines_per_frame;

/* GP1(08h) display-mode word -> 1 when bit 3 selects PAL. */
static inline int psx_gp1_display_mode_is_pal(uint32_t word) {
    return (int)((word >> 3) & 1u);
}

/* Select the video standard. Returns 1 when it changed. */
int      psx_video_timing_set_pal(int pal);
int      psx_video_timing_is_pal(void);
/* GP1(08h) bit 5: fields are half a line off the progressive frame (NTSC
 * 262.5 lines, PAL 312.5). Returns 1 when the frame period changed. */
int      psx_video_timing_set_interlaced(int interlaced);
/* Bumped on every change; host-side observers (pacing) compare it. */
uint32_t psx_video_timing_generation(void);

/* VBlank edge bookkeeping on the cycles elapsed since the last edge. */
static inline int psx_vblank_edge_due(uint32_t cycles_since_vblank) {
    return cycles_since_vblank >= g_psx_vblank_cycles;
}
static inline uint32_t psx_vblank_cycles_to_edge(uint32_t cycles_since_vblank) {
    return cycles_since_vblank >= g_psx_vblank_cycles
         ? 0u : g_psx_vblank_cycles - cycles_since_vblank;
}
/* Consume one due edge. Subtracts one period rather than resetting to 0 so
 * cycle overshoot carries into the next frame. */
static inline void psx_vblank_consume_edge(uint32_t *cycles_since_vblank) {
    *cycles_since_vblank -= g_psx_vblank_cycles;
}

#ifdef __cplusplus
}
#endif

#endif
