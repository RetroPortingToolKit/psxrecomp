#ifndef PSX_BOARD_CLOCK_H
#define PSX_BOARD_CLOCK_H
#include <stdint.h>
#include "psx_board_config.h"

/* Integer rational conversions on absolute hardware time. Quotient/remainder
 * ordering avoids overflowing an intermediate ticks*rate on long sessions.
 * CPU cycles are not instructions: existing instruction/cache costs still
 * determine how much work executes in a given interval. */
static inline uint64_t psx_clock_samples_at(uint64_t cycles) {
#if PSX_BOARD_CPU_HZ == 33868800u
    return cycles / 768u;
#else
    return (cycles / PSX_BOARD_CPU_HZ) * 44100u +
           ((cycles % PSX_BOARD_CPU_HZ) * 44100u) / PSX_BOARD_CPU_HZ;
#endif
}
static inline uint64_t psx_clock_cycle_at_sample(uint64_t sample) {
#if PSX_BOARD_CPU_HZ == 33868800u
    return sample * 768u;
#else
    return (sample / 44100u) * PSX_BOARD_CPU_HZ +
           ((sample % 44100u) * PSX_BOARD_CPU_HZ + 44099u) / 44100u;
#endif
}
static inline uint32_t psx_clock_spu_cycles_to_next(uint64_t cycles) {
#if PSX_BOARD_CPU_HZ == 33868800u
    return 768u - (uint32_t)(cycles % 768u);
#else
    return (uint32_t)(psx_clock_cycle_at_sample(psx_clock_samples_at(cycles) + 1u) - cycles);
#endif
}
static inline uint32_t psx_clock_spu_phase(uint64_t cycles) {
#if PSX_BOARD_CPU_HZ == 33868800u
    return (uint32_t)(cycles % 768u);
#else
    return (uint32_t)(cycles - psx_clock_cycle_at_sample(psx_clock_samples_at(cycles)));
#endif
}
static inline int psx_clock_spu_boundary(uint64_t cycles) {
#if PSX_BOARD_CPU_HZ == 33868800u
    return (cycles % 768u) == 0;
#else
    return cycles == 0 || psx_clock_samples_at(cycles) != psx_clock_samples_at(cycles - 1u);
#endif
}
#endif
