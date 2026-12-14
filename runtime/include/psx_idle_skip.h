#ifndef PSX_IDLE_SKIP_H
#define PSX_IDLE_SKIP_H

/* Host-side idle-skip configuration (psx_cycles.c). Kept out of psx_cycles.h,
 * which overlay shards compile against: nothing here changes shard code, so it
 * must not move the overlay codegen hash. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* [runtime] idle_skip_poll_sites: audited anchor PCs of frame-wait loops that
 * poll a RAM word only an interrupt changes, through code that also spills
 * invariant registers and reads side-effect-free MMIO (the caller loop around
 * PsyQ's VSync(-1)). At most 16; unlisted sites never skip that shape. */
void psx_idle_skip_set_poll_sites(const uint32_t *pcs, int n);
/* memory.c's count of side-effect-free MMIO reads; without it poll sites see
 * every MMIO access as a side effect and never skip. */
void psx_idle_skip_set_pure_mmio_read_counter(const uint64_t *count);
/* Nonzero when idle_skip wants an edge at pc reported even with no interrupt
 * pending: an audited site, or any edge while anchored on one. */
int  psx_idle_skip_watches(uint32_t pc);
/* The detector's current anchor, streak, pass length in cycles, inner edges
 * per pass and shape (0 base, 1 store counter, 2 poll site), for the
 * idle_skip debug command. */
void psx_idle_skip_detector_state(uint32_t *pc, uint32_t *streak, uint32_t *quantum,
                                  uint32_t *edges, int *shape);

#ifdef __cplusplus
}
#endif
#endif
