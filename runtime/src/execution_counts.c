#include "execution_counts.h"
#include <stdatomic.h>
#include <stdio.h>
#include "mod_runtime.h"

static _Atomic(uint64_t) native_instructions;
static _Atomic(uint64_t) interpreted_instructions;
static _Atomic(uint64_t) coverage_misses;

void psx_native_instruction_count_add(uint32_t count) {
    atomic_fetch_add_explicit(&native_instructions, count, memory_order_relaxed);
}
void psx_interpreted_instruction_count_add(uint32_t count) {
    atomic_fetch_add_explicit(&interpreted_instructions, count, memory_order_relaxed);
}
void psx_interpreted_instruction_check(uint32_t pc) {
    psx_interpreted_instruction_count_add(1u);
    if (mod_runtime_interpreted_pc_is_mod(pc)) return;
    atomic_fetch_add_explicit(&coverage_misses, 1u, memory_order_relaxed);
#ifdef PSX_QA_STOP_ON_MISS
    extern void psx_fatal_halt(const char *reason);
    fprintf(stderr, "[QA] Native coverage miss at %08X\n", pc);
    psx_fatal_halt("qa_native_coverage_miss");
#endif
}
void psx_execution_counts(uint64_t *native_count, uint64_t *interpreted,
                          uint64_t *missed) {
    if (native_count) *native_count = atomic_load_explicit(&native_instructions, memory_order_relaxed);
    if (interpreted) *interpreted = atomic_load_explicit(&interpreted_instructions, memory_order_relaxed);
    if (missed) *missed = atomic_load_explicit(&coverage_misses, memory_order_relaxed);
}
