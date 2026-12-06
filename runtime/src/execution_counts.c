#include "execution_counts.h"
#include <stdatomic.h>

static _Atomic(uint64_t) native_instructions;
static _Atomic(uint64_t) reference_instructions;
extern uint64_t g_dirty_ram_insns_run;

void psx_native_instruction_count_add(uint32_t count) {
    atomic_fetch_add_explicit(&native_instructions, count, memory_order_relaxed);
}
void psx_interpreted_instruction_count_add(uint32_t count) {
    atomic_fetch_add_explicit(&reference_instructions, count, memory_order_relaxed);
}
void psx_execution_counts(uint64_t *native_count, uint64_t *interpreted,
                          uint64_t *missed) {
    const uint64_t fallback = g_dirty_ram_insns_run;
    if (native_count) *native_count = atomic_load_explicit(&native_instructions, memory_order_relaxed);
    if (interpreted) *interpreted = fallback + atomic_load_explicit(&reference_instructions, memory_order_relaxed);
    if (missed) *missed = fallback;
}
