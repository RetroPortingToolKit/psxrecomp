/*
 * Pin the idle-loop detector's audited poll sites
 * ([runtime] idle_skip_poll_sites, psx_cycles.c).
 *
 * The positive case is the caller loop around PsyQ's VSync(-1) as Micro
 * Machines V3 (SLES-00016, MICRO.FRA) runs it:
 *
 *     0x8004EDD8  jal VSync ; a0 = -1      <- anchor (loop head)
 *     VSync       spills ra/s1/s0, reads GPUSTAT and Timer1, returns the
 *                 RAM VBlank counter
 *     0x8004EDE0  lw v1, last ; beq v0, v1, 0x8004EDD8
 *
 * Per pass: the anchor edge and three other edges, three word stores to the
 * stack rewriting the same values, two side-effect-free MMIO reads, and the
 * same registers at the anchor. It must skip whole passes and land on the
 * anchor strictly before the next device event.
 *
 * Near misses that must NOT skip: the loop at an unlisted site, an MMIO
 * access with a side effect, a last store whose value changes, a pass with
 * one store more, a pass with one pure read more, a register that changes,
 * and a runtime that installed no pure-read counter.
 *
 * Also: a plain RAM poll (no stores, no MMIO, one edge) under
 * [timing] guest_cycle_scale. One pass then costs a fractional number of guest
 * cycles; it must still be recognised, and the skip must end on the same cycle
 * and carried fraction as running every pass.
 *
 * Build/run: ctest -R idle_skip_poll_test
 */
#include "cpu_state.h"
#include "psx_cycles.h"
#include "psx_idle_skip.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

int g_ls_replay_active = 0;
int g_ls_mode = 0;
int g_precise_mode = 0;
int g_psx_call_bail = 0;
int g_boot_state_cpu_timing_restored = 0;   /* boot_state.c, read by psx_cycles.c */
int psx_mod_host_output_scope(void) { return 0; }   /* mod_runtime.cpp */
uint32_t i_mask = 0;
uint64_t g_guest_store_count = 0;
uint64_t g_mmio_access_count = 0;
static uint64_t s_pure_reads = 0;
static uint32_t g_guest_last_store_addr = 0xFFFFFFFFu, g_guest_last_store_val;
static int g_psx_track_last_store;

static uint32_t s_event_at = 0;   /* absolute cycle of the next device event */

void sio_advance(uint32_t c) { (void)c; }
void cdrom_advance(uint32_t c) { (void)c; }
void dma_advance(uint32_t c) { (void)c; }
void timers_advance(uint32_t c) { (void)c; }
void interrupts_advance_cycles(uint32_t c) { (void)c; }
void interrupts_service_scheduled_events(void) {}
uint32_t interrupts_cycles_to_vblank(void) {
    uint64_t now = psx_get_cycle_count();
    return now >= s_event_at ? 1u : (uint32_t)(s_event_at - now);
}
uint32_t timers_cycles_to_irq(uint32_t m) { (void)m; return UINT32_MAX; }
uint32_t cdrom_cycles_to_irq(uint32_t m) { (void)m; return UINT32_MAX; }
uint32_t dma_cycles_to_internal_event(void) { return UINT32_MAX; }
uint32_t dma_cycles_to_deliverable_irq(uint32_t m) { (void)m; return UINT32_MAX; }
uint32_t sio_cycles_to_irq(uint32_t m) { (void)m; return UINT32_MAX; }
uint32_t psx_spu_sample_event_cycles_to_next(void) { return UINT32_MAX; }
void psx_spu_sample_event_service(void) {}
int psx_get_in_exception(void) { return 0; }
void starvation_watchdog_check(void) {}
void starvation_ring_pc_sample(void) {}
int  psx_netplay_active(void) { return 0; }
int  psx_selfcheck_enabled(void) { return 0; }
void dirty_ram_ld_delay_discard(void) {}
void dirty_ram_irq_ambient_resync_after_restore(void) {}

#define ANCHOR      0x8004EDD8u   /* caller loop head: jal VSync */
#define VSYNC       0x8008BFE0u   /* VSync entry */
#define VSYNC_QUERY 0x8008C020u   /* mode < 0 path */
#define RETURN_PC   0x8004EDE0u   /* lw v1, last ; beq */
#define STACK       0x801FFE00u

enum {
    UNLISTED = 1, SIDE_EFFECT = 2, VALUE_CHANGES = 4, EXTRA_STORE = 8,
    EXTRA_READ = 16, REG_CHANGES = 32, NO_PURE_COUNTER = 64
};

static void guest_store(uint32_t addr, uint32_t val) {
    g_guest_store_count++;
    if (g_psx_track_last_store) { g_guest_last_store_addr = addr; g_guest_last_store_val = val; }
}
static void pure_read(void) { g_mmio_access_count++; s_pure_reads++; }

static int fails;
static void check(int ok, const char *what) {
    printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) fails++;
}

static uint64_t s_first_skip_at;

/* Run up to `passes` passes of the loop (it does not exit: the event never
 * changes the polled word here). Returns the number of skips. */
static uint64_t run(int quirks, int passes) {
    static CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.gpr[2] = 0x1234u;      /* v0: VSync count, equal to the last one */
    cpu.gpr[3] = 0x1234u;      /* v1: last */
    cpu.gpr[4] = 0xFFFFFFFFu;  /* a0 = -1 */
    cpu.gpr[16] = 0x5u;        /* s0, s1, ra: the caller's, spilled each pass */
    cpu.gpr[17] = 0x6u;
    cpu.gpr[29] = STACK;
    cpu.gpr[31] = RETURN_PC;
    static const uint32_t listed[] = {ANCHOR};
    static const uint32_t other[] = {0x80012340u};
    if (quirks & UNLISTED) psx_idle_skip_set_poll_sites(other, 1);
    else psx_idle_skip_set_poll_sites(listed, 1);
    psx_idle_skip_set_pure_mmio_read_counter((quirks & NO_PURE_COUNTER) ? NULL : &s_pure_reads);
    psx_cycles_resync_after_restore(NULL);
    uint64_t start = psx_get_cycle_count();
    s_event_at = (uint32_t)start + 400000u;
    s_first_skip_at = 0;
    g_idle_skip_enabled = 1;
    g_idle_skip_count = 0;
    for (int i = 0; i < passes && psx_get_cycle_count() < s_event_at; i++) {
        psx_idle_note_check(&cpu, ANCHOR);
        if (g_idle_skip_count && !s_first_skip_at) s_first_skip_at = psx_get_cycle_count();
        psx_advance_cycles(5);
        psx_idle_note_check(&cpu, VSYNC);
        /* Prologue: spill ra/s1/s0, read GPUSTAT and Timer1. */
        guest_store(cpu.gpr[29] - 32u + 24u, cpu.gpr[31]);
        guest_store(cpu.gpr[29] - 32u + 20u, cpu.gpr[17]);
        if (quirks & EXTRA_STORE && i % 2) guest_store(cpu.gpr[29] - 32u + 12u, 0);
        guest_store(cpu.gpr[29] - 32u + 16u,
                    (quirks & VALUE_CHANGES) ? cpu.gpr[16] + (uint32_t)i : cpu.gpr[16]);
        pure_read();
        pure_read();
        if (quirks & EXTRA_READ && i % 2) pure_read();
        if (quirks & SIDE_EFFECT) g_mmio_access_count++;   /* e.g. timer mode */
        psx_advance_cycles(23);
        psx_idle_note_check(&cpu, VSYNC_QUERY);
        psx_advance_cycles(11);
        psx_idle_note_check(&cpu, RETURN_PC);
        if (quirks & REG_CHANGES) cpu.gpr[8] += 1u;   /* t0: time-derived, kept */
        psx_advance_cycles(9);
    }
    return g_idle_skip_count;
}

/* lw v1, counter ; nop ; beq v1, v0 ; nop: `cost` CPU cycles a pass at 1/scale.
 * Runs until the event; returns the skips and the end time in 1/65536 cycles
 * from the start. */
static uint64_t run_scaled(uint32_t scale, uint32_t cost, uint32_t wait, int enabled,
                           uint64_t *end) {
    static CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.gpr[2] = cpu.gpr[3] = 0x1234u;
    psx_idle_skip_set_poll_sites(NULL, 0);
    psx_guest_cycle_scale_set(1);          /* drops the carried fraction */
    psx_guest_cycle_scale_set(scale);
    psx_cycles_resync_after_restore(NULL);
    const uint64_t start = psx_get_cycle_count();
    s_event_at = (uint32_t)start + wait;
    g_idle_skip_enabled = enabled;
    g_idle_skip_count = 0;
    while (psx_get_cycle_count() < s_event_at) {
        psx_idle_note_check(&cpu, 0x8004ED28u);
        if (psx_get_cycle_count() >= s_event_at) break;
        psx_cpu_charge(cost);
    }
    *end = ((psx_get_cycle_count() - start) << 16) + g_psx_gcs_frac;
    return g_idle_skip_count;
}

static void check_scaled(void) {
    static const uint32_t scales[] = {1, 2, 3, 4, 7};
    static const uint32_t costs[] = {5, 6, 11};
    static const uint32_t waits[] = {40000, 40001, 40007};
    int skipped = 1, same = 1;
    for (unsigned s = 0; s < 5; s++)
        for (unsigned c = 0; c < 3; c++)
            for (unsigned w = 0; w < 3; w++) {
                uint64_t real, fast;
                run_scaled(scales[s], costs[c], waits[w], 0, &real);
                if (run_scaled(scales[s], costs[c], waits[w], 1, &fast) == 0) skipped = 0;
                if (fast != real) same = 0;
            }
    check(skipped, "a RAM poll skips at guest_cycle_scale 1, 2, 3, 4 and 7");
    check(same, "  ... and ends on the cycle and fraction of the real passes");
    psx_guest_cycle_scale_set(1);
}

int main(void) {
    psx_idle_skip_set_store_tracker(&g_psx_track_last_store, &g_guest_last_store_addr,
                                    &g_guest_last_store_val);
    g_idle_skip_ext = 0;   /* the store-counter extension plays no part */

    uint64_t skips = run(0, 64);
    check(skips >= 1, "VSync(-1) poll at an audited site skips");
    const uint32_t q = 48u;   /* 5 + 23 + 11 + 9 cycles per pass */
    check(s_first_skip_at && s_first_skip_at < s_event_at,
          "the skip lands on the anchor before the device event "
          "(the interrupt is taken by a real pass)");
    check(s_first_skip_at && s_event_at - s_first_skip_at < 400000u / 2u,
          "  ... and covers most of the wait");
    check(s_first_skip_at && (s_first_skip_at - (s_event_at - 400000u)) % q == 0,
          "  ... after whole passes");
    check(g_idle_skip_last_pc == ANCHOR, "the anchor is the loop head");

    /* While anchored, the loop's other edges are watched; outside it they are
     * not. */
    check(psx_idle_skip_watches(ANCHOR), "an audited site is watched");
    check(psx_idle_skip_watches(RETURN_PC), "an inner edge is watched while anchored");

    check(run(UNLISTED, 64) == 0, "the same loop at an unlisted site: no skip");
    check(!psx_idle_skip_watches(0x80099990u), "an edge outside any audited loop is not watched");
    check(psx_idle_skip_watches(0x80012340u), "the listed site of that run is watched");
    check(!psx_idle_skip_watches(0x80012340u + 4096u),
          "an unlisted edge that shares the site filter's bucket is not watched");
    check(run(SIDE_EFFECT, 64) == 0, "an MMIO access with a side effect: no skip");
    check(run(VALUE_CHANGES, 64) == 0, "the spilled value changes each pass: no skip");
    check(run(EXTRA_STORE, 64) == 0, "the store count changes between passes: no skip");
    check(run(EXTRA_READ, 64) == 0, "the pure read count changes between passes: no skip");
    check(run(REG_CHANGES, 64) == 0, "a register changes each pass: no skip");
    check(run(NO_PURE_COUNTER, 64) == 0, "no pure-read counter installed: no skip");

    check_scaled();

    g_idle_skip_enabled = 0;
    check(!psx_idle_skip_watches(ANCHOR), "idle_skip off: nothing is watched");

    printf(fails ? "FAILED (%d)\n" : "all passed\n", fails);
    return fails ? 1 : 0;
}
