/* psx_ram_geometry.c -- live main-RAM geometry state (see psx_memory.h).
 *
 * Retail 2 MiB mirroring is the default and the only geometry reachable
 * without the opt-in 8 MB main RAM mod. A trusted activation plugin requests
 * expanded RAM (psx_mod_set_main_ram_8mb) before memory_init(), which applies
 * the request exactly once per boot (psx_ram_apply_size_request). Keeping the
 * state machine here, free of memory.c's device dependencies, lets the retail
 * guarantee be unit-tested against the same code the runtime links.
 *
 * The geometry is a size and its mask, nothing else: every consumer folds a
 * physical window address with `& g_psx_ram_mask`, so the retail path costs
 * one load of a hot global over the old compile-time constant. */
#include "psx_memory.h"
#include "mod_plugins.h"

#include <stdint.h>

uint32_t g_psx_ram_size = PSX_BOARD_MAIN_RAM_BYTES;
uint32_t g_psx_ram_mask = PSX_BOARD_MAIN_RAM_BYTES - 1u;

static int s_ram_8mb_requested;

uint32_t memory_get_ram_bytes(void) { return g_psx_ram_size; }
int psx_ram_8mb_active(void) {
    return g_psx_ram_size == PSX_MAIN_RAM_EXPANDED_BYTES;
}

void psx_ram_reset_size_request(void) {
    s_ram_8mb_requested = 0;
}

int psx_mod_set_main_ram_8mb(int enabled) {
#if PSX_BOARD_EXTERNAL
    /* This is a PS1 enhancement, not a board selector. External profiles keep
     * their declared physical geometry; it does not restrict guest RAM writes. */
    return enabled ? 0 : 1;
#else
    s_ram_8mb_requested = enabled ? 1 : 0;
    return 1;
#endif
}

void psx_ram_apply_size_request(void) {
#if PSX_BOARD_EXTERNAL
    const uint32_t bytes = PSX_BOARD_MAIN_RAM_BYTES;
#else
    const uint32_t bytes = s_ram_8mb_requested ? PSX_MAIN_RAM_EXPANDED_BYTES
                                               : PSX_MAIN_RAM_RETAIL_BYTES;
#endif
    g_psx_ram_size = bytes;
    g_psx_ram_mask = bytes - 1u;
}
