/* memory.c — Phase 2 PS1 memory system.
 *
 * Physical address routing:
 *   0x00000000..0x001FFFFF — 2 MB RAM
 *   0x1F800000..0x1F8003FF — 1 KB scratchpad
 *   0x1F801000..0x1F803FFF — MMIO (fatal abort)
 *   0x1FC00000..0x1FC7FFFF — 512 KB BIOS ROM (read-only)
 *   Everything else         — fatal abort (unmapped)
 */

#include "cpu_state.h"
#include "psx_diagnostics_policy.h"
#include "cdrom.h"
#include "crash_trace.h"
#include "dma.h"
#include "fntrace.h"
#include "gpu.h"
#include "mdec.h"
#include "mod_memory.h"
#include "pst_wire.h"
#include "sio.h"
#include "spu.h"
#include "timers.h"
#include "lockstep.h"
#include "data_shards.h"
#include "dirty_ram_interp.h"
#include "guest_tty.h"
#include "psx_cycles.h"
#include "psx_icache.h"
#include "psx_memory.h"
#include "psx_board.h"
extern uint64_t g_psx_cycle_fast_limit;
#define PSX_MEMORY_INTERNAL 1
#include "psx_direct_memory.h"
#include "pgxp.h"
#include "render_pass.h"
#include "render_pass_plan.h"
#include "starvation_ring.h"
#include "text_source_guard.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RAM_SIZE        PSX_MAIN_RAM_BACKING_BYTES
#define SCRATCHPAD_SIZE 1024
#define BIOS_ROM_SIZE   (512 * 1024)
#define MOD_MEMORY_BASE PSX_MOD_MEMORY_BASE
#define MOD_MEMORY_SIZE PSX_MOD_MEMORY_SIZE
#define RP_MOD_PAGE 4096u
static int rp_mod_journal(uint8_t *base, uint32_t page_base, uint32_t off,
                          uint32_t width);

static uint8_t ram[RAM_SIZE];
static uint8_t scratchpad[SCRATCHPAD_SIZE];
static uint8_t bios_rom[BIOS_ROM_SIZE];
static uint8_t mod_memory[MOD_MEMORY_SIZE];
static uint32_t mod_memory_used;
static uint8_t mod_gpu_dma_memory[PSX_MOD_GPU_DMA_APERTURE_SIZE];
static uint32_t mod_gpu_dma_memory_used;
uint32_t psx_mod_memory_snapshot_bytes(void) {
    return mod_memory_used || mod_gpu_dma_memory_used
        ? 16u + mod_memory_used + mod_gpu_dma_memory_used : 0u;
}

uint32_t psx_mod_memory_layout_cookie(void) {
    /* Compatibility guard, not a cryptographic identity. Include aperture
     * revision; old enabled-mod saves must be rejected before applying RAM. */
    if (!psx_mod_memory_snapshot_bytes()) return 0u;
    return 0x4D4F4402u ^ (mod_memory_used * 16777619u) ^ mod_gpu_dma_memory_used;
}

void psx_mod_memory_snapshot_write(uint8_t* out) {
    PstW w;
    if (!out || !psx_mod_memory_snapshot_bytes()) return;
    pst_w_init(&w, out, psx_mod_memory_snapshot_bytes());
    pst_w_u32(&w, 1u);
    pst_w_u32(&w, PSX_MOD_GPU_DMA_APERTURE_BASE);
    pst_w_u32(&w, mod_memory_used);
    pst_w_u32(&w, mod_gpu_dma_memory_used);
    memcpy(out + 16u, mod_memory, mod_memory_used);
    memcpy(out + 16u + mod_memory_used, mod_gpu_dma_memory, mod_gpu_dma_memory_used);
}

/* Non-mutating pre-check for boot_state's two-pass load; the reader runs it. */
int psx_mod_memory_snapshot_validate(const uint8_t* data, uint32_t size) {
    PstR r;
    uint32_t version, base, cpu_bytes, dma_bytes;
    if (!data || size < 16u || size != psx_mod_memory_snapshot_bytes()) return 0;
    pst_r_init(&r, data, size);
    return pst_r_u32(&r, &version) && pst_r_u32(&r, &base) &&
           pst_r_u32(&r, &cpu_bytes) && pst_r_u32(&r, &dma_bytes) &&
           version == 1u && base == PSX_MOD_GPU_DMA_APERTURE_BASE &&
           cpu_bytes == mod_memory_used && dma_bytes == mod_gpu_dma_memory_used;
}

int psx_mod_memory_snapshot_read(const uint8_t* data, uint32_t size) {
    uint32_t cpu_bytes, dma_bytes;
    if (!psx_mod_memory_snapshot_validate(data, size)) return 0;
    cpu_bytes = mod_memory_used;
    dma_bytes = mod_gpu_dma_memory_used;
    // Draw-entry replay may restore an earlier image inside a frozen pass.
    // Journal the completed live image first so rollback never retains that
    // earlier arena or backs up already-restored primitive tags.
    if (g_psx_render_pass_active &&
        ((cpu_bytes && !rp_mod_journal(mod_memory, 0, 0, cpu_bytes)) ||
         (dma_bytes && !rp_mod_journal(mod_gpu_dma_memory,
                                      MOD_MEMORY_SIZE / RP_MOD_PAGE, 0, dma_bytes))))
        return 0;
    memcpy(mod_memory, data + 16u, cpu_bytes);
    memcpy(mod_gpu_dma_memory, data + 16u + cpu_bytes, dma_bytes);
    return 1;
}

/*
 * Trusted mods may opt into host-backed guest memory in Expansion 1. Before
 * the first allocation this entire region retains hardware open-bus behavior.
 */
uint32_t psx_mod_memory_alloc(uint32_t size, uint32_t alignment) {
    uint32_t start;
    if (size == 0u) return 0u;
    if (alignment == 0u) alignment = 1u;
    if ((alignment & (alignment - 1u)) != 0u || alignment > 4096u) return 0u;
    start = (mod_memory_used + alignment - 1u) & ~(alignment - 1u);
    if (start > MOD_MEMORY_SIZE || size > MOD_MEMORY_SIZE - start) return 0u;
    memset(mod_memory + start, 0, size);
    mod_memory_used = start + size;
    return 0x9F000000u + start;
}

static int mod_memory_offset(uint32_t phys, uint32_t width, uint32_t *offset) {
    uint32_t off;
    if (phys < MOD_MEMORY_BASE) return 0;
    off = phys - MOD_MEMORY_BASE;
    if (off > mod_memory_used || width > mod_memory_used - off) return 0;
    if (offset) *offset = off;
    return 1;
}

uint32_t psx_mod_gpu_dma_memory_alloc(uint32_t size, uint32_t alignment) {
    uint32_t start;
    if (size == 0u) return 0u;
    if (alignment == 0u) alignment = 1u;
    if ((alignment & (alignment - 1u)) != 0u || alignment > 4096u) return 0u;
    start = (mod_gpu_dma_memory_used + alignment - 1u) & ~(alignment - 1u);
    if (start > PSX_MOD_GPU_DMA_APERTURE_SIZE ||
        size > PSX_MOD_GPU_DMA_APERTURE_SIZE - start)
        return 0u;
    memset(mod_gpu_dma_memory + start, 0, size);
    mod_gpu_dma_memory_used = start + size;
    return PSX_MOD_GPU_DMA_GUEST_BASE + start;
}

static int mod_gpu_dma_memory_offset(uint32_t phys, uint32_t width,
                                     uint32_t *offset) {
    return psx_mod_gpu_dma_aperture_offset_for(
        phys, width, mod_gpu_dma_memory_used, offset);
}

uint32_t psx_mod_gpu_dma_resolve_address(uint32_t address) {
    return psx_mod_gpu_dma_resolve_address_for(
        address, mod_gpu_dma_memory_used);
}

int psx_mod_gpu_dma_memory_contains(uint32_t address,uint32_t bytes) {
    return bytes!=0 && mod_gpu_dma_memory_offset(address&0x1FFFFFFFu,bytes,NULL);
}
const uint8_t *psx_mod_gpu_dma_read_view(uint32_t address,uint32_t bytes) {
    uint32_t offset;
    if(!bytes || !mod_gpu_dma_memory_offset(address&0x1FFFFFFFu,bytes,&offset))return NULL;
    return mod_gpu_dma_memory+offset;
}
int psx_mod_write_gpu_draw_memory(uint32_t address,const void *data,uint32_t bytes) {
    extern int psx_mod_host_output_scope(void);
    uint32_t offset;
    if(psx_mod_host_output_scope() || address>=0xC0000000u || !data || !bytes ||
       !mod_gpu_dma_memory_offset(address&0x1FFFFFFFu,bytes,&offset))return 0;
    if(g_psx_render_pass_active && !rp_mod_journal(mod_gpu_dma_memory,
            MOD_MEMORY_SIZE/RP_MOD_PAGE,offset,bytes))return 0;
    memmove(mod_gpu_dma_memory+offset,data,bytes);
    return 1;
}

uint32_t psx_gpu_packet_key(uint32_t address) {
    return psx_gpu_packet_key_for(address, mod_gpu_dma_memory_used);
}

/* Exposed for inlined main-RAM load helpers in psx_cyc.h (VLC/decode hot path). */
uint8_t *g_psx_ram = ram;
uint8_t *g_psx_scratchpad = scratchpad;
PSXDirectMemoryStats g_psx_direct_memory_stats;
PSXMemoryWidthStats g_psx_memory_width_stats;
uint64_t psx_hr_runtime_fast_loads[3];
uint64_t psx_hr_bus_callbacks[2][3];

void psx_memory_get_width_stats(PSXMemoryWidthStats *out) {
    if (out) *out = g_psx_memory_width_stats;
}

void psx_direct_memory_get_stats(PSXDirectMemoryStats *out) {
    if (out) *out = g_psx_direct_memory_stats;
}
/* PSX_LOAD_DELAY gate (default on). −1 = unread; 0/1 after first resolve. */
int g_psx_load_delay = -1;

/* Physical address translation for guest accesses. Retail 2 MB DRAM is
 * mirrored across the first 8 MB of each segment (Kula World's crt0 parks $sp
 * in the 4th mirror); the opt-in 8 MB map decodes the window uniquely. One
 * live mask does both: phys & 0x1FFFFF retail, phys & 0x7FFFFF expanded. */
static inline uint32_t psx_phys_addr(uint32_t addr) {
    return psx_ram_map_read(addr);
}

static inline uint32_t psx_phys_addr_store(uint32_t addr) {
    return psx_ram_map_write(addr);
}

/* Expose RAM pointer for oracle comparison (find_first_divergence). */
uint8_t *memory_get_ram_ptr(void) { return ram; }
uint8_t *memory_get_scratchpad_ptr(void) { return scratchpad; }

/* Side-effect-FREE aligned word peek for the debug/observability path ONLY:
 * main RAM (every KUSEG/KSEG0/KSEG1 mirror), scratchpad and BIOS ROM. Never
 * touches MMIO, the lockstep/DS read hooks, read watches, or unmapped_fatal.
 * Returns 1 and fills *out when addr is backed by one of those; 0 otherwise. */
int psx_peek_word(uint32_t addr, uint32_t *out) {
    uint32_t phys, off;
    const uint8_t *p;
    if (addr >= 0xC0000000u || (addr & 3u)) return 0;
    phys = addr & 0x1FFFFFFFu;
    if (psx_ram_resolve(addr, 4u, &off)) {
        p = &ram[off];
    } else if (phys >= 0x1F800000u && phys <= 0x1F8003FCu) {
        p = &scratchpad[phys - 0x1F800000u];
    } else if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFCu) {
        p = &bios_rom[phys - 0x1FC00000u];
    } else {
#if PSX_BOARD_EXTERNAL
        size_t available = 0;
        p = psx_board_image(phys, &available);
        if (!p || available < 4u) return 0;
#else
        return 0;
#endif
    }
    if (out) memcpy(out, p, sizeof(*out));
    return 1;
}
/* ---- Dirty-page tracking for install-at-runtime code (CLAUDE.md Rule 18) ----
 *
 * The PS1 BIOS writes 4-instruction dispatch stubs into kernel RAM at runtime
 * (e.g. RAM 0xCF0 for the SIO data-byte handler).  A static recompiler can't
 * see those instructions because they don't exist at compile time.  We track
 * which RAM pages have been written-to since boot and route any psx_dispatch
 * landing in such a page through a small MIPS interpreter (dirty_ram_interp.c).
 *
 * Granularity: 4 KB pages.  Ordinary CPU writes only mark the kernel-code
 * region (RAM 0..0xFFFF) where BIOS install stubs live.  CD-ROM DMA can also
 * mark arbitrary RAM ranges as executable candidates, which covers game
 * overlays loaded from disc without treating every data write as code.
 *
 * Future option (Option B, see docs/dynamic_handler_install.md): when a page
 * goes dirty, JIT-compile its bytes via StrictTranslator instead of running
 * an interpreter.  Pros: one source of MIPS semantics, hot install stubs run
 * as native compiled C.  Cons: gcc-at-runtime build dep, ~200 ms compile latency
 * stall on first dispatch, file I/O on hot path, cache-invalidation complexity,
 * Windows MinGW + dlopen friction.  Revisit only if install stubs become a
 * measurable hot path; today they're cold-path glue (~4k instructions per
 * directory-load is sub-microsecond to interpret). */
#define DIRTY_RAM_KERNEL_TRACK_BYTES 0x10000u
#define DIRTY_RAM_PAGE_SHIFT    12          /* 4 KB pages */
#define DIRTY_RAM_PAGE_COUNT    (RAM_SIZE >> DIRTY_RAM_PAGE_SHIFT)
#define DIRTY_RAM_BITMAP_WORDS  ((DIRTY_RAM_PAGE_COUNT + 31u) / 32u)
/* Guest-visible extent (retail 2 MiB unless the 8 MB mod is live). Host arrays
 * are sized for the backing capacity; bounds and serialization use this. */
#define RAM_LIVE                (g_psx_ram_size)
#define DIRTY_RAM_LIVE_BITMAP_WORDS \
    (((RAM_LIVE >> DIRTY_RAM_PAGE_SHIFT) + 31u) / 32u)
static uint32_t dirty_ram_bitmap[DIRTY_RAM_BITMAP_WORDS];

/* Monotonic generation for RAM-resident CODE changes (kernel install-stub
 * writes + DMA/EXE loads that mark executable ranges). Consumers that cache
 * per-PC classifications of RAM instructions (the interp's widescreen
 * cull/backdrop site caches) compare against this and re-derive after any
 * code change — a cached kind must never survive an overlay reload. */
uint32_t g_dirty_ram_code_gen = 1;

static inline void dirty_ram_mark_page(uint32_t phys) {
    if (phys >= RAM_LIVE) return;
    uint32_t page = phys >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t bit = 1u << (page & 31u);
    /* Generation bumps on the clean->dirty TRANSITION only: kernel-window data
     * writes land here on every guest store, and bumping per write would
     * invalidate the per-PC site caches continuously. Overlay (re)loads always
     * bump via dirty_ram_mark_executable_range. */
    if (!(dirty_ram_bitmap[page >> 5] & bit)) g_dirty_ram_code_gen++;
    dirty_ram_bitmap[page >> 5] |= bit;
}

/* ---- Kernel-image bless -------------------------------------------------
 * Kernel Part 2 (RAM [0x500,0x8500)) is the BIOS's boot-time copy of ROM
 * [0x1FC10000,0x1FC18000); the statically-recompiled kernel functions in the
 * generated dispatch table were compiled FROM those ROM bytes. Those pages
 * are permanently dirty (TCB saves, event tables, install stubs share the
 * window), which diverted EVERY kernel dispatch to the interpreter — the
 * dominant cost of event-heavy scenes (a Tomba village frame samples ~97%
 * in kernel PCs) and CD-load drains.
 *
 * A dispatch key may run its static native function IFF the live RAM bytes
 * of everything that function can execute (its body extent, emitter-supplied
 * via psx_bios_kernel_bodies[]) still byte-match the ROM source. Per-entry,
 * lazily verified, cached; a guest write landing INSIDE an entry's body
 * drops that entry back to unverified (next dispatch re-compares). Entries
 * whose bodies were runtime-patched (the BIOS installs pad/SIO handlers into
 * ROM-zero gaps of the pad driver) simply never verify and stay on the
 * faithful interpreter path — their behavior is unchanged by design. This is
 * the runtime half of the relocation-manifest contract
 * (docs/RELOCATION_MANIFEST_FORMAT.md: "runtime verifies against live RAM
 * before dispatching the AOT function"). */
/* The window/offset constants come from the LINKED recompiled BIOS itself
 * (psx_bios_image, emitted into <stem>_dispatch.c from the BIOS profile) —
 * they cannot disagree with the code they describe. Snapshotted into
 * file-statics on the lazy init latch so the two hot paths (dispatch query,
 * guest-store invalidation) keep a two-load range test instead of reading
 * through the extern each time. A BIOS with no bless window exports all
 * zeros: the span-0 range test then rejects every address. */
#include "psx_bios_image.h"
#include "kernel_patch_ranges.h"

static uint32_t s_kb_lo = 0, s_kb_span = 0, s_kb_rom_off = 0;

static const PsxKernelPatchRange* s_kb_pr = 0;
static uint32_t                   s_kb_pr_n = 0;
static uint64_t kbless_patch_skips = 0;   /* segments skipped, TCP counter */


#define KBLESS_UNKNOWN  0u
#define KBLESS_CLEAN    1u
#define KBLESS_MISMATCH 2u
#define KBLESS_MAX_ENTRIES 4096u
static uint8_t  kbless_state[KBLESS_MAX_ENTRIES];   /* parallel to bodies[] */
static int      kbless_enabled = -1;   /* env PSX_KERNEL_BLESS=0 disables */
/* Always-on counters (TCP kernel_bless). */
static uint64_t kbless_native_hits   = 0;
static uint64_t kbless_verifies      = 0;
static uint64_t kbless_mismatches    = 0;
static uint64_t kbless_invalidations = 0;
/* PSX_KERNEL_BLESS_PARANOID=1 (diagnostic): re-compare the body at every
 * dispatch instead of trusting the row. A row that says CLEAN over bytes
 * that differ means a RAM write reached the window without telling the
 * table; that count must stay 0. It costs one body compare per kernel
 * dispatch, so it is never a default. */
static int      kbless_paranoid = 0;
static uint64_t kbless_paranoid_checks         = 0;
static uint64_t kbless_paranoid_bytes          = 0;
static uint64_t kbless_paranoid_stale_clean    = 0;
static uint64_t kbless_paranoid_stale_mismatch = 0;

static int kbless_on(void) {
    if (kbless_enabled < 0) {
        const char* e = getenv("PSX_KERNEL_BLESS");
        kbless_enabled = (e && e[0] == '0') ? 0 : 1;
        if (psx_bios_kernel_body_count > KBLESS_MAX_ENTRIES) kbless_enabled = 0;
        s_kb_lo      = psx_bios_image.kbless_ram_lo;
        s_kb_span    = psx_bios_image.kbless_ram_hi - psx_bios_image.kbless_ram_lo;
        s_kb_rom_off = psx_bios_image.kbless_rom_off;
        s_kb_pr      = psx_bios_kernel_patch_ranges;
        s_kb_pr_n    = psx_bios_kernel_patch_ranges ?
                       psx_bios_kernel_patch_range_count : 0u;
        /* PSX_KERNEL_PATCH_RANGES=0 drops the declared ranges, restoring the
         * whole-body memcmp. Same purpose as PSX_KERNEL_BLESS=0 one level up:
         * an A/B instrument. With the ranges dropped a patched body mismatches
         * forever and its emitted hook is unreachable, which is exactly the
         * behaviour before the ranges existed — so one binary measures both
         * sides. */
        {
            const char* pe = getenv("PSX_KERNEL_PATCH_RANGES");
            if (pe && pe[0] == '0') s_kb_pr_n = 0;
        }
        {
            const char* pe = getenv("PSX_KERNEL_BLESS_PARANOID");
            kbless_paranoid = (pe && pe[0] == '1') ? 1 : 0;
            if (kbless_paranoid)
                fprintf(stderr, "psxrecomp: kernel-bless paranoid mode ON "
                        "(diagnostic: every kernel dispatch re-compares its body)\n");
        }
        if (s_kb_span == 0) kbless_enabled = 0;   /* BIOS with no bless window */
        /* The emitted constants must agree with each other and the ROM
         * array: a window whose ROM source exceeds the image is a build
         * defect, not a runtime condition. */
        if (s_kb_span > 0 &&
            (uint64_t)s_kb_rom_off + s_kb_span > (uint64_t)BIOS_ROM_SIZE) {
            fprintf(stderr, "FATAL: psx_bios_image kbless window [0x%X,+0x%X) "
                    "exceeds the %u-byte ROM\n", s_kb_rom_off, s_kb_span,
                    (unsigned)BIOS_ROM_SIZE);
            exit(1);
        }
    }
    return kbless_enabled;
}

/* Declared patch ranges (psx_bios_kernel_patch_ranges, emitted from the
 * profile's [[recompiler.install_slots]]): kernel-RAM words the guest is
 * EXPECTED to overwrite at boot. They sit inside compiled bodies, so the
 * whole-body memcmp below used to fail forever on the first install — the
 * reason Breath of Fire III's BIOS exception handler interpreted 1.22 billion
 * instructions with its card stub sitting in the profile's declared slot.
 * The body is verified in segments that skip them instead: CLEAN now means
 * every byte OUTSIDE every declared range still matches the ROM source, which
 * is exactly the claim the native code depends on. The emitted patch-range hook
 * dispatches the live words separately, using a native implementation for
 * recognized installs and interpreting anything else.
 *
 * Snapshotted on the same latch as the window constants. The decision itself
 * lives in kernel_patch_ranges.c so it can be unit-tested without the
 * runtime's globals. */
/* Does a declared patch range END at this RAM address? The emitter registered
 * that PC as a continuation key, so the dirty-RAM interpreter hands straight-
 * line flow back to static dispatch there and unknown installs
 * need only interpret the patched words (dirty_ram_interp.c). */
int psx_kernel_patch_range_ends_at(uint32_t phys) {
    return psx_kernel_patch_ends_at(s_kb_pr, s_kb_pr_n, phys);
}

/* Binary search the (key-sorted) body table. -1 if absent. */
static int kbless_find(uint32_t phys) {
    uint32_t lo = 0, hi = psx_bios_kernel_body_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) >> 1;
        uint32_t k = psx_bios_kernel_bodies[mid].key;
        if (k == phys) return (int)mid;
        if (k < phys) lo = mid + 1; else hi = mid;
    }
    return -1;
}

/* Dispatch-time query: may `phys` run its static native function?
 * Verifies lazily; every failure mode falls back to the interpreter. */
int psx_kernel_bless_dispatchable(uint32_t phys) {
    if (!kbless_on()) return 0;
    if (phys - s_kb_lo >= s_kb_span) return 0;
    int i = kbless_find(phys);
    if (i < 0) return 0;
    uint8_t st = kbless_state[i];
    const PsxKernelBody* b = &psx_bios_kernel_bodies[i];
    if (kbless_paranoid && st != KBLESS_UNKNOWN) {
        uint64_t skips = 0;   /* keep the verifier's own counter untouched */
        int differs = psx_kernel_patch_cmp(s_kb_pr, s_kb_pr_n, ram, bios_rom,
                                           s_kb_lo, s_kb_rom_off,
                                           b->body_lo, b->body_hi, &skips) != 0;
        kbless_paranoid_checks++;
        kbless_paranoid_bytes += b->body_hi - b->body_lo;
        if (st == KBLESS_CLEAN && differs) {
            /* The defect this mode exists to find. Fail safe: interpret. */
            if (kbless_paranoid_stale_clean++ < 16u)
                fprintf(stderr, "KBLESS PARANOID: key %08X body [%08X,%08X) is "
                        "marked clean but differs from the ROM\n",
                        phys, b->body_lo, b->body_hi);
            kbless_state[i] = KBLESS_MISMATCH;
            kbless_mismatches++;
            return 0;
        }
        if (st == KBLESS_MISMATCH && !differs) kbless_paranoid_stale_mismatch++;
    }
    if (st == KBLESS_CLEAN)    { kbless_native_hits++; return 1; }
    if (st == KBLESS_MISMATCH) return 0;
    kbless_verifies++;
    if (psx_kernel_patch_cmp(s_kb_pr, s_kb_pr_n, ram, bios_rom,
                             s_kb_lo, s_kb_rom_off,
                             b->body_lo, b->body_hi,
                             &kbless_patch_skips) == 0) {
        kbless_state[i] = KBLESS_CLEAN;
        kbless_native_hits++;
        return 1;
    }
    kbless_state[i] = KBLESS_MISMATCH;
    kbless_mismatches++;
    return 0;
}

/* A write landed in the kernel window: any entry whose body contains the
 * written byte must re-verify before its next native dispatch. Kernel DATA
 * writes (TCB saves, event tables — the frequent case) lie outside every
 * body and fall through the loop without invalidating anything; genuine
 * code-window writes (install-time, patches) are rare. */
static void kbless_note_write(uint32_t phys) {
    if (kbless_enabled <= 0) return;   /* also pre-init: nothing verified yet */
    if (phys - s_kb_lo >= s_kb_span) return;
    uint32_t n = psx_bios_kernel_body_count;
    if (n > KBLESS_MAX_ENTRIES) return;
    for (uint32_t i = 0; i < n; i++) {
        /* No early exit: a continuation key can sort ABOVE the written
         * address while its parent body contains it (bodies overlap). n is
         * a few hundred; this path fires only on kernel-window writes. */
        const PsxKernelBody* b = &psx_bios_kernel_bodies[i];
        if (phys >= b->body_lo && phys < b->body_hi &&
            kbless_state[i] != KBLESS_UNKNOWN) {
            kbless_state[i] = KBLESS_UNKNOWN;
            kbless_invalidations++;
        }
    }
}

/* Range write (savestate restore, or any other store into guest RAM that
 * does not go through psx_write_word/half/byte) overlapping the window:
 * bulk, rare events — reset every entry rather than per-byte scanning.
 *
 * The rule: the row state follows RAM *writes*. A store through
 * psx_write_word/half/byte reports itself (kbless_note_write). Every other
 * writer of guest RAM calls this, next to the write.
 * tests/test_raw_ram_writers.py lists those writers and fails on a new one
 * that does not. Marking a range executable is not a write and resets
 * nothing: see dirty_ram_mark_executable_range. */
void psx_kernel_bless_note_range(uint32_t phys, uint32_t len) {
    if (kbless_enabled <= 0) return;   /* also pre-init: nothing verified yet */
    if (len == 0) return;
    uint32_t end = phys + len;
    if (end < phys) end = 0xFFFFFFFFu;
    if (end <= s_kb_lo || phys >= s_kb_lo + s_kb_span) return;
    uint32_t n = psx_bios_kernel_body_count;
    if (n > KBLESS_MAX_ENTRIES) return;
    for (uint32_t i = 0; i < n; i++) {
        if (kbless_state[i] != KBLESS_UNKNOWN) {
            kbless_state[i] = KBLESS_UNKNOWN;
            kbless_invalidations++;
        }
    }
}

void psx_kernel_bless_stats(uint64_t out[8]) {
    uint32_t n = psx_bios_kernel_body_count;
    uint32_t clean = 0, mism = 0;
    if (n > KBLESS_MAX_ENTRIES) n = KBLESS_MAX_ENTRIES;
    for (uint32_t i = 0; i < n; i++) {
        if (kbless_state[i] == KBLESS_CLEAN)    clean++;
        if (kbless_state[i] == KBLESS_MISMATCH) mism++;
    }
    out[0] = psx_bios_kernel_body_count;
    out[1] = clean;
    out[2] = mism;
    out[3] = kbless_native_hits;
    out[4] = kbless_verifies;
    out[5] = kbless_invalidations;
    /* Declared patch ranges, and how many segments the verifier skipped
     * because of them: the proof that a body with a live install stub is
     * being blessed rather than failing forever. */
    out[6] = s_kb_pr_n;
    out[7] = kbless_patch_skips;
}

/* Paranoid mode for the run report: [0] on, [1] dispatches re-compared,
 * [2] bytes compared, [3] rows marked clean over bytes that differ (must be
 * 0), [4] rows marked mismatched over bytes that match (a lost speed-up,
 * not an error). */
void psx_kernel_bless_paranoid_stats(uint64_t out[5]) {
    out[0] = (uint64_t)kbless_paranoid;
    out[1] = kbless_paranoid_checks;
    out[2] = kbless_paranoid_bytes;
    out[3] = kbless_paranoid_stale_clean;
    out[4] = kbless_paranoid_stale_mismatch;
}

/* Does the active image's bless table fit kbless_state? kbless_on() turns
 * bless off for the whole run when it does not. This reports that decision
 * for the run report; it reads the selected backend's constants and changes
 * no state. */
int psx_kernel_bless_table_fits(uint32_t *entries, uint32_t *capacity) {
    if (entries) *entries = psx_bios_kernel_body_count;
    if (capacity) *capacity = KBLESS_MAX_ENTRIES;
    return psx_bios_kernel_body_count <= KBLESS_MAX_ENTRIES;
}

/* Bless latch for the run report: -1 not decided yet (no kernel-window
 * dispatch so far), 0 off (PSX_KERNEL_BLESS=0 or an image with no bless
 * window), 1 on. Reads only. */
int psx_kernel_bless_state(void) {
    return kbless_enabled;
}

void psx_kernel_bless_resync_after_restore(void) {
    /* kbless_state is host-only. CLEAN/MISMATCH are sticky across guest
     * stores only via kbless_note_write; savestate RAM memcpy never hits
     * that path. Leaving MISMATCH blocks native forever against restored
     * bytes that may match ROM again; leaving CLEAN skips re-verify against
     * restored patches. Both fork RB/selfcheck peers. */
    memset(kbless_state, KBLESS_UNKNOWN, sizeof(kbless_state));
}

void psx_kernel_bless_reset_for_boot(void) {
    /* SCPH and OpenBIOS use different kbless_rom_off / span. The one-shot
     * latch in kbless_on() survives soft-return, so rematch BIOS switches
     * would bless against the wrong ROM slice. */
    kbless_enabled = -1;
    s_kb_lo = 0;
    s_kb_span = 0;
    s_kb_rom_off = 0;
    s_kb_pr = NULL;
    s_kb_pr_n = 0;
    kbless_paranoid = 0;
    memset(kbless_state, KBLESS_UNKNOWN, sizeof(kbless_state));
}

static inline void dirty_ram_mark_kernel_write(uint32_t phys) {
    if (phys >= DIRTY_RAM_KERNEL_TRACK_BYTES) return;
    dirty_ram_mark_page(phys);
    kbless_note_write(phys);
}

int dirty_ram_is_dirty(uint32_t phys);

/* Establish the clean compiled-image baseline for the game-EXE text region.
 * Called ONCE when the game entry is first reached (fntrace game-start): by then
 * the BIOS has fully loaded the boot EXE into [0x10000, FLOOR) — which IS the
 * compiled image — but no gameplay overlay has run yet. The EXE load (CD DMA via
 * dirty_ram_mark_executable_range) marks the whole text dirty as a FALSE POSITIVE
 * (RAM == compiled image); clearing it here means dirty_ram_is_dirty() afterwards
 * is true ONLY for pages a later overlay actually overwrote. The dispatch can then
 * trust a clean text page to run its compiled function and divert only truly-
 * overlaid pages to the interpreter (Tomba 2 loads a loader overlay over
 * 0x8001Dxxx). The kernel window [0,0x10000) (BIOS install stubs) and the overlay
 * region OUTSIDE [BASE, FLOOR) are left untouched — including the RAM BELOW the
 * text image, which is overlay space for a high-loading boot EXE (Klonoa loads
 * at 0x180000). Baselining from the kernel-window end instead of the real text
 * base wiped that whole region's dirty bits. See dirty_ram_interp.h. */
extern uint32_t g_overlay_region_floor;
void dirty_ram_clear_image_baseline(void) {
    uint32_t floor = g_overlay_region_floor;
    if (floor <= DIRTY_RAM_KERNEL_TRACK_BYTES) return;
    if (floor > RAM_LIVE) floor = RAM_LIVE;
    uint32_t base = g_text_image_lo;
    if (base < DIRTY_RAM_KERNEL_TRACK_BYTES) base = DIRTY_RAM_KERNEL_TRACK_BYTES;
    if (base >= floor) return;
    uint32_t first_page = base >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t last_page  = (floor - 1u) >> DIRTY_RAM_PAGE_SHIFT;
    for (uint32_t page = first_page; page <= last_page; page++)
        dirty_ram_bitmap[page >> 5] &= ~(1u << (page & 31u));
}

/* Text-image divergence guard.
 *
 * dirty_ram_is_dirty() is intentionally coarse: it says a page was touched by
 * runtime code loading. For deciding whether the original static game dispatch
 * is still safe, a dirty page is not enough information: data in a code page can
 * be written without changing the instructions at a target, while packed games
 * can also rewrite their own text with completely different instructions.
 *
 * main.cpp registers the boot EXE bytes as the reference image. Writes inside
 * that range mark pages whose bytes differ from the reference. At dispatch time,
 * a modified page is still allowed to use the static native entry if the code
 * bytes at the target match the original image; otherwise it is sticky-diverged
 * and must execute from live RAM through the dirty interpreter. */
/* Mutable: the runtime owns this heap buffer (main.cpp mallocs the EXE image and
 * never frees it). Intentional data patches by the translation layer are blessed
 * into it via dirty_ram_text_bless so they are not mistaken for self-modifying
 * code — see dirty_ram_text_native_ok / dirty_ram_text_bless. */
static uint64_t text_validation_revision = 1;
static void text_validation_note_bulk_range(uint32_t first, uint32_t last);
static uint64_t text_compare_calls;
uint64_t dirty_ram_text_validation_revision(void) { return text_validation_revision; }
uint64_t dirty_ram_text_compare_calls(void) { return text_compare_calls; }

static uint8_t *text_ref_image = NULL;
uint32_t g_psx_text_write_lo = 0, g_psx_text_write_hi = 0;
static uint32_t text_modified_bitmap[DIRTY_RAM_BITMAP_WORDS];
static uint32_t text_diverged_bitmap[DIRTY_RAM_BITMAP_WORDS];
static uint64_t g_text_native_blocked = 0;
static uint32_t g_text_diverged_pages = 0;
static uint64_t g_text_exact_mismatches = 0;
static uint32_t g_text_exact_last_range_lo = 0;
static uint32_t g_text_exact_last_range_len = 0;
static uint32_t g_text_exact_last_mismatch = 0;
static uint32_t g_text_exact_last_live = 0;
static uint32_t g_text_exact_last_ref = 0;

/* Pages where the boot executable the console loads differs from the image
 * the static code was generated from (text_source_guard.h). The reference
 * image above cannot show this: an installed product reads it from the mounted
 * disc, so it agrees with RAM. A disc of a multi-disc set that carries the
 * program with a per-disc code difference would otherwise run the other
 * disc's compiled instruction. Native code never runs over such a page; the
 * interpreter runs the loaded bytes. Unlike the modified and diverged bitmaps
 * this is not RAM state: it is fixed for the loaded executable, so a restore
 * or a reset does not clear it. Only registering an image does. */
static uint32_t text_foreign_bitmap[DIRTY_RAM_BITMAP_WORDS];
static uint32_t g_text_foreign_pages = 0;

void dirty_ram_register_text_image(uint32_t phys_lo, const uint8_t *bytes,
                                   uint32_t len) {
    if (!bytes || len == 0 || phys_lo >= RAM_LIVE) return;
    if (len > RAM_LIVE - phys_lo) len = RAM_LIVE - phys_lo;
    ++text_validation_revision;
    text_ref_image = (uint8_t *)bytes;  /* runtime-owned mutable heap buffer */
    g_psx_text_write_lo = phys_lo;
    g_psx_text_write_hi = phys_lo + len;
    memset(text_modified_bitmap, 0, sizeof(text_modified_bitmap));
    memset(text_diverged_bitmap, 0, sizeof(text_diverged_bitmap));
    memset(text_foreign_bitmap, 0, sizeof(text_foreign_bitmap));
    g_text_foreign_pages = 0;
    g_text_native_blocked = 0;
    g_text_diverged_pages = 0;
    g_text_exact_mismatches = 0;
    g_text_exact_last_range_lo = 0;
    g_text_exact_last_range_len = 0;
    g_text_exact_last_mismatch = 0;
    g_text_exact_last_live = 0;
    g_text_exact_last_ref = 0;
}

int dirty_ram_text_image_registered(void) { return text_ref_image != NULL; }

/* Compare the boot executable image the console loads (`loaded`, at phys_lo)
 * with the per-page CRCs of the image the static code was generated from.
 * Call after dirty_ram_register_text_image. Returns the number of pages that
 * differ; *first_phys receives the lowest one. */
uint32_t dirty_ram_text_note_source_image(const uint8_t *loaded,
                                          uint32_t phys_lo, uint32_t len,
                                          const uint32_t *source_crc32,
                                          uint32_t source_count,
                                          uint32_t source_phys_lo,
                                          uint32_t source_len,
                                          uint32_t *first_phys) {
    memset(text_foreign_bitmap, 0, sizeof(text_foreign_bitmap));
    if (phys_lo >= RAM_LIVE) {
        g_text_foreign_pages = 0;
        if (first_phys) *first_phys = 0;
        return 0;
    }
    if (len > RAM_LIVE - phys_lo) len = RAM_LIVE - phys_lo;
    g_text_foreign_pages = psx_text_source_mismatch(
        loaded, phys_lo, len, source_crc32, source_count, source_phys_lo,
        source_len, text_foreign_bitmap, DIRTY_RAM_BITMAP_WORDS, first_phys);
    return g_text_foreign_pages;
}

uint32_t dirty_ram_text_foreign_pages(void) { return g_text_foreign_pages; }

static inline int text_page_foreign(uint32_t page) {
    return (text_foreign_bitmap[page >> 5] >> (page & 31u)) & 1u;
}

static inline void text_guard_note_write(uint32_t phys, uint32_t val, int size) {
    if (!text_ref_image) return;
    if (phys < g_psx_text_write_lo || phys + (uint32_t)size > g_psx_text_write_hi) return;
    const uint8_t *ref = text_ref_image + (phys - g_psx_text_write_lo);
    uint8_t buf[4] = { (uint8_t)val, (uint8_t)(val >> 8),
                       (uint8_t)(val >> 16), (uint8_t)(val >> 24) };
    if (memcmp(ref, buf, (size_t)size) != 0) {
        uint32_t page = phys >> DIRTY_RAM_PAGE_SHIFT;
        text_modified_bitmap[page >> 5] |= (1u << (page & 31u));
    }
}

/* PSX_FORCE_INTERP=1 (tooling, defined below): no game text is native-safe,
 * so every dispatch into it takes the dirty-RAM interpreter. The byte
 * compare in the two checks below would otherwise pass for untouched text
 * and run the compiled image, since force-interp only marks pages dirty. */
static int dirty_ram_force_interp(void);

int dirty_ram_text_native_ok(uint32_t phys) {
    if (dirty_ram_force_interp() && phys >= DIRTY_RAM_KERNEL_TRACK_BYTES) return 0;
    if (!text_ref_image || phys < g_psx_text_write_lo || phys >= g_psx_text_write_hi)
        return !dirty_ram_is_dirty(phys);

    uint32_t page = phys >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t bit = 1u << (page & 31u);
    if (g_text_foreign_pages && text_page_foreign(page)) {
        g_text_native_blocked++;
        return 0;
    }
    /* Fast path: a page never touched by a guarded write AND not runtime-dirty
     * still holds the pristine compiled image — native is safe with no compare. */
    if (!((text_modified_bitmap[page >> 5] | text_diverged_bitmap[page >> 5]) & bit)
        && !dirty_ram_is_dirty(phys))
        return 1;

    /* Flagged (a guarded write that differed, an overlay-dirty page, or an
     * intentional runtime data patch): the compiled native code is valid IFF the
     * bytes at the entry still match the reference image. Decide by the ACTUAL
     * bytes, not the page-dirty heuristic — so a data-only change in a page that
     * also holds code (e.g. a translation string table blessed into the ref via
     * dirty_ram_text_bless) does not needlessly block a still-valid function and
     * route it to psx_unknown_dispatch. A genuine code overwrite still diverges. */
    uint32_t n = 256;
    if (n > g_psx_text_write_hi - phys) n = g_psx_text_write_hi - phys;
    ++text_compare_calls;
    if (memcmp(ram + phys, text_ref_image + (phys - g_psx_text_write_lo), n) == 0)
        return 1;

    /* Page history is diagnostic; only the target bytes decide native safety. */
    if (!(text_diverged_bitmap[page >> 5] & bit)) {
        text_diverged_bitmap[page >> 5] |= bit;
        g_text_diverged_pages++;
    }
    g_text_native_blocked++;
    return 0;
}

/* Validate the exact instruction ranges emitted for a static game function.
 * Each pair is {virtual/physical lo, byte len}; non-code gaps and mutable data
 * on the same page are intentionally absent. Unlike the legacy 256-byte probe,
 * a mismatch never poisons an unrelated 4 KB page forever: every decision is
 * made from the live bytes the native body will actually execute.
 *
 * exec_pc is the dispatch/resume address, kept for observability and future
 * use; ranges are validated IN FULL regardless of it. The former
 * [exec_pc, end) clip assumed a continuation "never fetches the patched
 * bytes" behind its resume PC — false for any entry with a backward edge:
 * a post-call continuation re-enters mid-function and loops back into the
 * clipped-away region, executing stale static code (CMR2 overlay
 * corruption, second locus 0x80016B34). A genuinely patched prologue now
 * blocks the whole entry to the interpreter — correct, merely slower. */
int dirty_ram_text_native_ok_ranges_from(const uint32_t *lo_len_pairs,
                                         uint32_t count,
                                         uint32_t exec_pc) {
    if (!text_ref_image || !lo_len_pairs || count == 0) return 0;
    if (dirty_ram_force_interp()) return 0;
    (void)exec_pc;
    int any = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t phys = lo_len_pairs[i * 2u] & 0x1FFFFFFFu;
        uint32_t len = lo_len_pairs[i * 2u + 1u];
        if (len == 0 || phys < g_psx_text_write_lo || phys >= g_psx_text_write_hi ||
            len > g_psx_text_write_hi - phys) {
            g_text_native_blocked++;
            return 0;
        }
        any = 1;
        /* The loaded executable differs from the generated-from image on a
         * page this range touches: the static body is not this disc's code.
         * One compare of a counter when no page differs, which is every disc
         * the build was generated from. */
        if (g_text_foreign_pages) {
            uint32_t fp0 = phys >> DIRTY_RAM_PAGE_SHIFT;
            uint32_t fp1 = (phys + len - 1u) >> DIRTY_RAM_PAGE_SHIFT;
            uint32_t fp;
            for (fp = fp0; fp <= fp1; fp++) {
                if (text_page_foreign(fp)) {
                    g_text_native_blocked++;
                    return 0;
                }
            }
        }
        /* Page-clean fast path: every page this range touches is neither
         * guard-modified nor runtime-dirty, so its bytes still equal the
         * reference image — skip the memcmp. This keeps the emitted
         * stale-static guards on inter-piece host transfers near-free on
         * the (overwhelmingly common) pristine pages. */
        {
            uint32_t p0 = phys >> DIRTY_RAM_PAGE_SHIFT;
            uint32_t p1 = (phys + len - 1u) >> DIRTY_RAM_PAGE_SHIFT;
            uint32_t p;
            int clean = 1;
            for (p = p0; p <= p1; p++) {
                if ((text_modified_bitmap[p >> 5] & (1u << (p & 31u))) ||
                    dirty_ram_is_dirty(p << DIRTY_RAM_PAGE_SHIFT)) {
                    clean = 0;
                    break;
                }
            }
            if (clean) continue;
        }
        ++text_compare_calls;
        if (memcmp(ram + phys, text_ref_image + (phys - g_psx_text_write_lo), len) != 0) {
            uint32_t off = 0;
            const uint8_t *live = ram + phys;
            const uint8_t *ref = text_ref_image + (phys - g_psx_text_write_lo);
            while (off < len && live[off] == ref[off]) off++;
            g_text_exact_mismatches++;
            g_text_exact_last_range_lo = phys;
            g_text_exact_last_range_len = len;
            g_text_exact_last_mismatch = phys + off;
            g_text_exact_last_live = off < len ? live[off] : 0;
            g_text_exact_last_ref = off < len ? ref[off] : 0;
            /* Do not sticky-poison the page. A continuation on the same page
             * may still match its clipped ranges. */
            g_text_native_blocked++;
            return 0;
        }
    }
    if (!any) {
        g_text_native_blocked++;
        return 0;
    }
    return 1;
}

/* Preserve the generated-code ABI used by existing game projects. */
int dirty_ram_text_native_ok_ranges(const uint32_t *lo_len_pairs,
                                    uint32_t count) {
    return dirty_ram_text_native_ok_ranges_from(lo_len_pairs, count, 0u);
}

void dirty_ram_text_exact_mismatch_stats(uint64_t *count,
                                         uint32_t out[5]) {
    if (count) *count = g_text_exact_mismatches;
    if (!out) return;
    out[0] = g_text_exact_last_range_lo;
    out[1] = g_text_exact_last_range_len;
    out[2] = g_text_exact_last_mismatch;
    out[3] = g_text_exact_last_live;
    out[4] = g_text_exact_last_ref;
}

/* Bless an INTENTIONAL data patch into the reference image so the text-divergence
 * guard does not mistake it for self-modifying code. The runtime's own
 * translation layer (text_xlate) patches string/glyph tables that share 4 KB
 * pages — and the guard's 256-byte compare window — with real compiled functions.
 * Without this, patching a data table diverges the page and blocks native
 * dispatch of every function in it (a real function fatally routes to
 * psx_unknown_dispatch). By updating text_ref_image to match the patched bytes,
 * the compare passes for the intentional change while a genuine game write of
 * DIFFERENT bytes still diverges and is still caught. Clears the sticky diverged
 * bit for affected pages so the guard re-evaluates against the updated reference.
 * Byte-for-byte identical writes are a no-op. */
void dirty_ram_text_bless(uint32_t phys, const uint8_t *bytes, uint32_t len) {
    if (!text_ref_image || !bytes || len == 0) return;
    if (phys >= g_psx_text_write_hi || phys + len <= g_psx_text_write_lo) return;   /* out of range */
    uint32_t lo = phys < g_psx_text_write_lo ? g_psx_text_write_lo : phys;
    uint32_t hi = phys + len > g_psx_text_write_hi ? g_psx_text_write_hi : phys + len;
    if (hi <= lo) return;
    uint8_t *ref = text_ref_image + (lo - g_psx_text_write_lo);
    const uint8_t *src = bytes + (lo - phys);
    if (memcmp(ref, src, hi - lo) == 0) return;                     /* already in sync */
    memcpy(ref, src, hi - lo);
    ++text_validation_revision;
    /* Re-open the affected pages: clear the sticky diverged bit so the next
     * dispatch re-runs the compare against the now-updated reference. */
    uint32_t first_page = lo >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t last_page  = (hi - 1u) >> DIRTY_RAM_PAGE_SHIFT;
    for (uint32_t page = first_page; page <= last_page; page++)
        text_diverged_bitmap[page >> 5] &= ~(1u << (page & 31u));
}

uint64_t dirty_ram_text_native_blocked(void) { return g_text_native_blocked; }
uint32_t dirty_ram_text_diverged_pages(void) { return g_text_diverged_pages; }
/* The reference image's physical range, for the run report.
 * Returns 0 when the guard is not armed. */
int dirty_ram_text_image_range(uint32_t *lo, uint32_t *hi) {
    if (lo) *lo = g_psx_text_write_lo;
    if (hi) *hi = g_psx_text_write_hi;
    return text_ref_image != NULL;
}
uint32_t dirty_ram_text_modified_bitmap_word(uint32_t word_index) {
    if (word_index >= DIRTY_RAM_BITMAP_WORDS) return 0;
    return text_modified_bitmap[word_index];
}
uint32_t dirty_ram_text_diverged_bitmap_word(uint32_t word_index) {
    if (word_index >= DIRTY_RAM_BITMAP_WORDS) return 0;
    return text_diverged_bitmap[word_index];
}

/* Marks pages as holding code that must be re-checked before a native
 * dispatch. It writes no guest RAM, so it leaves the kernel-bless rows
 * alone. It used to reset all of them, and the generated BIOS dispatch
 * calls this on every RAM-alias dispatch of a continuation key (the
 * exception handler's 0xD00/0xE10/0xE28): each such dispatch threw away
 * every verified row, about a million re-verifies in a two-minute start.
 * Callers that do write RAM go through psx_write_*, which
 * invalidates the rows the write touches. */
void dirty_ram_mark_executable_range(uint32_t phys, uint32_t len) {
    if (len == 0 || phys >= RAM_LIVE) return;
    uint32_t end = phys + len - 1u;
    if (end >= RAM_LIVE || end < phys) end = RAM_LIVE - 1u;

    uint32_t first_page = phys >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t last_page = end >> DIRTY_RAM_PAGE_SHIFT;
    /* Bulk DMA/EXE loaders may bypass individual store notifications. Only
     * invalidate watched code pages; unrelated DMA does not alter its proof. */
    text_validation_note_bulk_range(first_page, last_page);
    for (uint32_t page = first_page; page <= last_page; page++) {
        dirty_ram_bitmap[page >> 5] |= (1u << (page & 31u));
    }
    g_dirty_ram_code_gen++;
}

/* Force-interp mode (tooling): PSX_FORCE_INTERP=1 makes ALL RAM above the kernel
 * window report dirty, so every dispatch into game/overlay text routes to the
 * dirty-RAM interpreter (the SAME path overlays take) instead of the compiled
 * image. Interp-path Δ-ruler enabler: lets the cyctest isolation loops be measured
 * native-INTERP vs Beetle. Consulted by every routing site that already calls
 * dirty_ram_is_dirty (top dispatch, dirty_ram_dispatch_inner gates, the
 * psx_dispatch_game_compiled gates) — no emitter/dispatch change needed. */
static int dirty_ram_force_interp(void) {
    static int s = -1;
    if (s < 0) { const char* e = getenv("PSX_FORCE_INTERP"); s = (e && e[0] && e[0] != '0'); }
    return s;
}

/* DIAGNOSTIC ONLY (class-B reproduction, NOT a fix — Rule -1): PSX_SHELLWIN_INTERP=1
 * reports the BIOS shell-copy relocated RAM window [0x30000, 0x5AFFF] as dirty, so
 * the compiled dispatch (full_function_emitter.cpp:1380) routes those addresses
 * through the recovering dirty-RAM interp instead of normalize()->shell ROM. This
 * peels the class-A shell-window pc=0 wedge (func_1FC42090) so the *general*
 * class-B compiled exception-return pc=0 (in [0x5B000, 0x8F000)) can surface and be
 * captured. Must be reverted before any merge; it is a probe, not the fix. */
static int dirty_ram_shellwin_interp(void) {
    static int s = -1;
    if (s < 0) {
#ifdef PSX_SHELLWIN_INTERP_DEFAULT
        s = 1;
#else
        const char* e = getenv("PSX_SHELLWIN_INTERP");
        s = (e && e[0] && e[0] != '0');
#endif
    }
    return s;
}

int dirty_ram_is_dirty(uint32_t phys) {
    /* Dirtiness belongs to the BYTES: a PC in a retail RAM mirror is asked
     * about the page it folds to (identity for every live-RAM offset). */
    phys = psx_ram_map_read(phys);
    if (phys >= RAM_LIVE) return 0;
    if (dirty_ram_force_interp() && phys >= DIRTY_RAM_KERNEL_TRACK_BYTES) return 1;
    if (dirty_ram_shellwin_interp() && phys >= 0x00030000u && phys <= 0x0005AFFFu) return 1;
    /* Experimental fallback for overlays copied into their final location by
     * ordinary guest CPU stores rather than CD DMA. Dispatch OUTSIDE the static
     * image (either side of it) is treated as dynamic and validated by the
     * interpreter. Below-text RAM counts too: a high-loading boot EXE streams
     * its gameplay code into the RAM beneath itself (Klonoa loads at 0x180000
     * and runs overlays from 0x10000+), and gating on the floor alone left
     * those pages unreachable by the interpreter. See dirty_ram_interp.h. */
    if (phys_is_overlay_region(phys)) return 1;
    uint32_t page = phys >> DIRTY_RAM_PAGE_SHIFT;
    return (dirty_ram_bitmap[page >> 5] >> (page & 31u)) & 1u;
}

uint32_t dirty_ram_get_bitmap(void) { return dirty_ram_bitmap[0]; }

uint32_t dirty_ram_get_bitmap_word(uint32_t word_index) {
    if (word_index >= DIRTY_RAM_BITMAP_WORDS) return 0;
    return dirty_ram_bitmap[word_index];
}

/* Serialized (savestate / netplay digest) extent: the LIVE RAM's pages only,
 * so a retail session's dirty-bitmap section is unchanged by the 8 MiB host
 * backing. */
uint32_t dirty_ram_get_bitmap_word_count(void) {
    return DIRTY_RAM_LIVE_BITMAP_WORDS;
}

void dirty_ram_set_bitmap_words(const uint32_t* words, uint32_t count) {
    ++text_validation_revision;
    memset(dirty_ram_bitmap, 0, sizeof(dirty_ram_bitmap));
    if (count > DIRTY_RAM_LIVE_BITMAP_WORDS) count = DIRTY_RAM_LIVE_BITMAP_WORDS;
    for (uint32_t i = 0; i < count; i++)
        dirty_ram_bitmap[i] = words[i];
    /* Bitmap replace bypasses clean→dirty transitions; bump so interpreter
     * site caches keyed on g_dirty_ram_code_gen cannot survive a restore. */
    g_dirty_ram_code_gen++;
}

/* ---- Inc3: watched overlay pages + per-page generation counters ---------
 * Pages covered by a registered overlay function's code range. The store path
 * (the single, audited RAM-write chokepoint — all CPU + DMA stores funnel
 * here) tests the watch bitmap and, on a hit, bumps that page's generation
 * counter. It does NOT eagerly invalidate (Inc1-D did): validity is now decided
 * lazily, per compiled entry, at dispatch time (overlay_loader.c §8). The
 * generation counter lets the loader cheaply detect "did any page covering this
 * entry's code change since I last validated it?" without hashing on the store
 * path. Monotonic: gen only increases, so a sum over an entry's pages is a
 * perfect change detector (no aliasing).
 *
 * The bitmap is almost always empty, so the per-store cost on the common path
 * is a single bitmap lookup.
 */
uint32_t g_psx_overlay_watch_bitmap[DIRTY_RAM_BITMAP_WORDS];
static uint32_t overlay_page_gen[DIRTY_RAM_PAGE_COUNT];

static void text_validation_note_bulk_range(uint32_t first, uint32_t last) {
#if defined(PSX_NATIVE_STATIC_CALLS) && PSX_NATIVE_STATIC_CALLS
    for (uint32_t pg = first; pg <= last; ++pg) {
        if (g_psx_overlay_watch_bitmap[pg >> 5] & (1u << (pg & 31u))) {
            if (++overlay_page_gen[pg] == 0) ++text_validation_revision;
        }
    }
#else
    (void)first; (void)last;
#endif
}

void dirty_ram_reset_for_boot(void) {
    ++text_validation_revision;
    memset(dirty_ram_bitmap, 0, sizeof(dirty_ram_bitmap));
    memset(text_modified_bitmap, 0, sizeof(text_modified_bitmap));
    memset(text_diverged_bitmap, 0, sizeof(text_diverged_bitmap));
    g_text_diverged_pages = 0;
    /* The watch bits belong to compiled code that is already registered (the
     * overlay loader starts before memory_init). Clearing them, or returning a
     * counter to a value a cached verdict was taken at, would leave that
     * verdict standing whatever is loaded there later. */
    for (uint32_t pg = 0; pg < DIRTY_RAM_PAGE_COUNT; pg++) ++overlay_page_gen[pg];
    memset(g_dirty_ram_exec_page_bitmap, 0, sizeof(g_dirty_ram_exec_page_bitmap));
    memset(g_dirty_ram_exec_pc_bitmap, 0, sizeof(g_dirty_ram_exec_pc_bitmap));
    dirty_ram_dispatch_evidence_clear(0u, DIRTY_RAM_EXEC_BITMAP_WORDS);
    g_dirty_ram_code_gen++;
}

void overlay_watch_set_range(uint32_t phys, uint32_t len) {
    if (len == 0 || phys >= RAM_LIVE) return;
    uint32_t end = phys + len - 1u;
    if (end >= RAM_LIVE || end < phys) end = RAM_LIVE - 1u;
    uint32_t fp = phys >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t lp = end  >> DIRTY_RAM_PAGE_SHIFT;
    for (uint32_t pg = fp; pg <= lp; pg++)
        g_psx_overlay_watch_bitmap[pg >> 5] |= (1u << (pg & 31u));
}

void overlay_watch_clear_range(uint32_t phys, uint32_t len) {
    if (len == 0 || phys >= RAM_LIVE) return;
    ++text_validation_revision;
    uint32_t end = phys + len - 1u;
    if (end >= RAM_LIVE || end < phys) end = RAM_LIVE - 1u;
    uint32_t fp = phys >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t lp = end  >> DIRTY_RAM_PAGE_SHIFT;
    for (uint32_t pg = fp; pg <= lp; pg++)
        g_psx_overlay_watch_bitmap[pg >> 5] &= ~(1u << (pg & 31u));
}

/* Sum of generation counters over the pages spanning [phys, phys+len). The
 * loader stores this at validation time and compares on dispatch; any change
 * means a watched page in the range was written. */
uint32_t overlay_watch_pagegen_sum(uint32_t phys, uint32_t len) {
    if (len == 0 || phys >= RAM_LIVE) return 0;
    uint32_t end = phys + len - 1u;
    if (end >= RAM_LIVE || end < phys) end = RAM_LIVE - 1u;
    uint32_t fp = phys >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t lp = end  >> DIRTY_RAM_PAGE_SHIFT;
    uint32_t sum = 0;
    for (uint32_t pg = fp; pg <= lp; pg++) sum += overlay_page_gen[pg];
    return sum;
}

/* Unlike the legacy u32 sum, this witness cannot alias when several page
 * counters add past UINT32_MAX. An individual page wrap changes the revision. */
uint64_t overlay_watch_pagegen_sum64(uint32_t phys, uint32_t len) {
    if (!len || phys >= RAM_LIVE) return 0;
    uint32_t end = phys + len - 1u;
    if (end >= RAM_LIVE || end < phys) end = RAM_LIVE - 1u;
    uint64_t sum = 0;
    for (uint32_t page = phys >> DIRTY_RAM_PAGE_SHIFT;
         page <= (end >> DIRTY_RAM_PAGE_SHIFT); ++page)
        sum += overlay_page_gen[page];
    return sum;
}

/* Savestate restores RAM via memcpy and never hits the store chokepoint that
 * bumps overlay_page_gen. Without this, ENTRY_VALID overlays keep the gen-gated
 * fast path and run native code against restored bytes they were not validated
 * for — hang / freeze after the restored frame presents. */
void dirty_ram_text_guard_resync_after_restore(void) {
    ++text_validation_revision;
    /* text_diverged_bitmap is sticky: once a page's entry bytes fail the
     * reference compare, native stays blocked forever. That is correct for
     * forward sim, but after a savestate/RB rewind the restored RAM may
     * match the reference again — leaving the pre-load sticky bit forces
     * dirty-interp where the peer (or the prior resim) still runs native,
     * forking MotK selfcheck warm #2vs#3 at matched clocks (win#118 class:
     * cold≡0, warm FAIL; post-span irq_resume also drifts). Drop both
     * host-only text-guard bitmaps; live writes re-arm modified, and the
     * next native_ok compare re-decides diverge against restored bytes.
     *
     * "Modified" is recomputed, not just forgotten. The page-clean fast
     * path in dirty_ram_text_native_ok_ranges_from trusts a clear bit as
     * "bytes still equal the reference" and skips the compare, but the
     * restored RAM may carry self-modified text (CMR2 class) that no live
     * write will ever re-flag: the bitmap is not part of the state image,
     * and the writes happened in the process that produced it. One pass
     * over the reference range (at most 2 MB, once per restore) puts every
     * mismatching page back under the exact compare. */
    memset(text_modified_bitmap, 0, sizeof(text_modified_bitmap));
    memset(text_diverged_bitmap, 0, sizeof(text_diverged_bitmap));
    g_text_diverged_pages = 0;
    if (text_ref_image && g_psx_text_write_hi > g_psx_text_write_lo) {
        uint32_t p0 = g_psx_text_write_lo >> DIRTY_RAM_PAGE_SHIFT;
        uint32_t p1 = (g_psx_text_write_hi - 1u) >> DIRTY_RAM_PAGE_SHIFT;
        for (uint32_t p = p0; p <= p1; p++) {
            uint32_t lo = p << DIRTY_RAM_PAGE_SHIFT;
            uint32_t hi = lo + (1u << DIRTY_RAM_PAGE_SHIFT);
            if (lo < g_psx_text_write_lo) lo = g_psx_text_write_lo;
            if (hi > g_psx_text_write_hi) hi = g_psx_text_write_hi;
            if (hi > RAM_LIVE) hi = RAM_LIVE;
            if (hi <= lo) continue;
            if (memcmp(ram + lo, text_ref_image + (lo - g_psx_text_write_lo), hi - lo) != 0)
                text_modified_bitmap[p >> 5] |= (1u << (p & 31u));
        }
    }
}

void overlay_watch_invalidate_after_ram_restore(void) {
    for (uint32_t pg = 0; pg < DIRTY_RAM_PAGE_COUNT; pg++)
        if (++overlay_page_gen[pg] == 0) ++text_validation_revision;
    extern void overlay_loader_note_code_write(void);
    extern void overlay_loader_resync_validation_after_restore(void);
    overlay_loader_note_code_write();
    dirty_ram_text_guard_resync_after_restore();
    psx_kernel_bless_resync_after_restore();
    overlay_loader_resync_validation_after_restore();
}

static inline void overlay_watch_note_write(uint32_t phys, uint32_t size) {
    uint32_t pg = phys >> DIRTY_RAM_PAGE_SHIFT;
    if (size > 1u && phys <= UINT32_MAX - (size - 1u)) {
        const uint32_t last = phys + size - 1u;
        if ((last >> DIRTY_RAM_PAGE_SHIFT) != pg)
            overlay_watch_note_write(last, 1u);
    }
    if (pg >= (RAM_LIVE >> DIRTY_RAM_PAGE_SHIFT)) return;
    /* Never attach pre-write PC evidence to post-write bytes, including for
     * completely unknown/self-modifying code. This is deliberately a compact
     * page clear, not a capture: serializing snapshots from this universal
     * guest-store hook caused unbounded queues and multi-second stalls. CD DMA
     * and periodic coherent capture remain the durable variant boundaries. */
    if ((g_dirty_ram_exec_page_bitmap[pg >> 5] >> (pg & 31u)) & 1u) {
        uint32_t bitmap_word = pg * (4096u / 4u / 32u);
        memset(&g_dirty_ram_exec_pc_bitmap[bitmap_word], 0,
               (4096u / 4u / 32u) * sizeof(uint32_t));
        dirty_ram_dispatch_evidence_clear(bitmap_word, 4096u / 4u / 32u);
        g_dirty_ram_exec_page_bitmap[pg >> 5] &= ~(1u << (pg & 31u));
    }
    if ((g_psx_overlay_watch_bitmap[pg >> 5] >> (pg & 31u)) & 1u) {
        if (++overlay_page_gen[pg] == 0) ++text_validation_revision;
        /* Also invalidate generation-aware negative overlay lookups: bytes in
         * a manifested code page may now match a previously absent variant.
         * Keep this separate from g_dirty_ram_code_gen: interpreter widescreen
         * classifiers use that epoch and must not churn on every watched-page
         * data write. */
        extern void overlay_loader_note_code_write(void);
        overlay_loader_note_code_write();
        /* Self-modification of a currently-executing native entry cannot be
         * recovered lazily (the next dispatch is too late) — the loader
         * blacklists that entry. Everything else is handled at dispatch. */
        extern void overlay_loader_active_write_check(uint32_t phys, uint32_t size);
        overlay_loader_active_write_check(phys, size);
    }
}

/* Memory control registers: 0x1F801000..0x1F80103F (16 words) + 0x1F801060 (RAM size).
 * Includes expansion base/size, COM_DELAY, SPU_DELAY, CDROM_DELAY etc. */
static uint32_t mem_ctrl[16];   /* indices 0..15 → addresses 0x1F801000..0x1F80103C */
static uint32_t ram_size_reg;   /* 0x1F801060 */

/* KSEG2 no-op access telemetry (see the guards in the accessors). */
uint64_t g_kseg2_ignored_reads;
uint64_t g_kseg2_ignored_writes;

/* Cache control register (KSEG2: 0xFFFE0130). */
static uint32_t cache_ctrl;

void memory_control_get(uint32_t out[PSX_MEMORY_CONTROL_WORDS]) {
    memcpy(out, mem_ctrl, sizeof mem_ctrl);
    out[16] = ram_size_reg;
    out[17] = cache_ctrl;
}

void memory_control_set(const uint32_t in[PSX_MEMORY_CONTROL_WORDS]) {
    memcpy(mem_ctrl, in, sizeof mem_ctrl);
    ram_size_reg = in[16];
    cache_ctrl = in[17];
}

/* Pointer to cpu->cop0[12] (SR).  Set once at init.
 * Used by write functions to check the IsC (Isolate Cache) bit: while it is
 * set, a CPU store goes to the caches and never reaches the bus (isc_store). */
const uint32_t *g_psx_memory_sr_ptr;

/* Interrupt controller — non-static so hardware subsystems can set I_STAT bits. */
uint32_t i_stat;  /* 0x1F801070 — interrupt status (AND-acknowledge semantics) */
uint32_t i_mask;  /* 0x1F801074 — interrupt enable mask */

/* Shadow-diff device-access detector. run_shadow_diff arms g_shadow_mmio_watch
 * around its single authoritative (interpreter) probe pass; ANY MMIO touch bumps
 * g_shadow_mmio_hits, so the harness can detect a device-touching function and
 * SKIP the validation (native) pass — device I/O must never be double-executed
 * (one spurious card/SIO/DMA write corrupts hardware state). Zero cost when not
 * watching (adds 0). */
int      g_shadow_mmio_watch = 0;
uint64_t g_shadow_mmio_hits  = 0;
/* Always-on MMIO access counter (reads AND writes of the device page). The
 * idle-loop cycle skip (psx_cycles.c) requires "no MMIO touched since the
 * last interrupt check" before fast-forwarding time: an MMIO read can return
 * time-varying or side-effecting values (timer counters, CD response FIFO),
 * so any touch disqualifies the window. One increment per access. */
uint64_t g_mmio_access_count = 0;
#define SHADOW_NOTE_MMIO()  do { g_mmio_access_count++; \
    g_shadow_mmio_hits += (uint64_t)g_shadow_mmio_watch; } while (0)
/* The subset of those accesses that are reads with no side effect: the value
 * may change with time, but reading changes no device or guest state. Audited
 * idle-skip poll sites (psx_cycles.c) accept these and nothing else; main.cpp
 * hands the counter over with psx_idle_skip_set_pure_mmio_read_counter. */
uint64_t g_mmio_pure_read_count = 0;
static inline int mmio_read_side_effect_free(uint32_t addr) {
    if (addr == 0x1F801814u) return 1;                  /* GPUSTAT */
    if (addr == 0x1F801070u || addr == 0x1F801074u) return 1;   /* I_STAT, I_MASK */
#ifdef PSX_ENABLE_BLOCK_CYCLES
    /* Timer counter and target (not mode: reading it clears the reached
     * flags). Without block cycles a counter read advances the counter. */
    if (addr >= 0x1F801100u && addr < 0x1F801130u) {
        const uint32_t reg = addr & 0x0Fu;
        return reg == 0x0u || reg == 0x8u;
    }
#endif
    return 0;
}
#define NOTE_PURE_MMIO_READ(addr) do { \
    if (mmio_read_side_effect_free(addr)) g_mmio_pure_read_count++; } while (0)

/* Always-on guest store counter, bumped at the top of every raw store
 * (RAM, scratchpad, MMIO, even discarded KSEG2/IsC stores — over-counting
 * is conservative). Second gate of the idle-loop cycle skip: a window with
 * ANY store is not a pure poll loop. CPU stores and in-flight DMA writes
 * both funnel through the psx_write_*_raw chokepoints. */
uint64_t g_guest_store_count = 0;
/* The last guest word store, for the idle-loop detector's store-counter
 * loops (psx_cycles.c, [runtime] idle_skip_store_counters). Recorded only
 * while that option is on (g_psx_track_last_store); main.cpp hands these to
 * the detector with psx_idle_skip_set_store_tracker. */
int      g_psx_track_last_store = 0;
uint32_t g_guest_last_store_addr = 0xFFFFFFFFu;
uint32_t g_guest_last_store_val = 0;

/* ---- Card protocol trace: tracks I_MASK bit 7 transitions ---- */
#define IMASK_TRACE_CAP PSX_DIAGNOSTIC_RING_CAP(4096)
typedef struct {
    uint32_t old_mask;
    uint32_t new_mask;
    uint32_t caller;     /* g_debug_current_func_addr */
    uint32_t store_pc;   /* g_debug_last_store_pc — exact PC of the SW/SH */
    uint8_t  width;      /* 8, 16, or 32 */
    uint8_t  bit7_set;   /* 1 if this write SET bit 7 */
    uint8_t  bit7_clear; /* 1 if this write CLEARED bit 7 */
    uint8_t  in_exc;
} ImaskTraceEntry;
static ImaskTraceEntry imask_trace[IMASK_TRACE_CAP];
static int imask_trace_idx = 0;
static int imask_trace_count = 0;
static int imask_bit7_set_count = 0;
static int imask_bit7_clear_count = 0;

static void imask_trace_record(uint32_t old_val, uint32_t new_val, uint8_t width) {
    extern uint32_t g_debug_current_func_addr;
    extern uint32_t g_debug_last_store_pc;
    extern int psx_get_in_exception(void);
    const int bit7_set = (!(old_val & 0x80) && (new_val & 0x80)) ? 1 : 0;
    const int bit7_clear = ((old_val & 0x80) && !(new_val & 0x80)) ? 1 : 0;
    if (bit7_set) imask_bit7_set_count++;
    if (bit7_clear) imask_bit7_clear_count++;
    imask_trace_count++;
    if (!PSX_HAS_DIAGNOSTIC_RINGS) return;
    ImaskTraceEntry *e = &imask_trace[imask_trace_idx];
    e->old_mask   = old_val;
    e->new_mask   = new_val;
    e->caller     = g_debug_current_func_addr;
    e->store_pc   = g_debug_last_store_pc;
    e->width      = width;
    e->bit7_set   = (uint8_t)bit7_set;
    e->bit7_clear = (uint8_t)bit7_clear;
    e->in_exc     = (uint8_t)psx_get_in_exception();
    imask_trace_idx = (imask_trace_idx + 1) % IMASK_TRACE_CAP;
}

/* VBLANK-ack telemetry (Tomba 2 exception-reentry-storm diagnosis): counts how
 * many times an I_STAT write clears the VBLANK bit (the handler's ack). Read in
 * the freeze heartbeat against g_vblank_raise/deliver counts. */
uint64_t g_vblank_ack_count = 0;

/* interrupts.c — CAUSE.IP2 mirrors the INTC line and must be recomputed at
 * every point (I_STAT & I_MASK) can change. Both writers below are such a
 * point: an ack can drop the line, a mask write can drop or raise it. */
extern void psx_irq_refresh_cause_ip2(void);

static void interrupt_write_stat_masked(uint32_t val, uint32_t mask) {
    uint32_t ack_mask = mask & 0x7FFu;
    uint32_t before = i_stat;
    i_stat = (i_stat & ~ack_mask) | (i_stat & val & ack_mask);
    if ((before & 1u) && !(i_stat & 1u)) g_vblank_ack_count++;  /* VBLANK bit 1->0 */
    psx_irq_refresh_cause_ip2();
}

static void interrupt_write_mask_masked(uint32_t val, uint32_t mask, uint8_t width) {
    uint32_t old = i_mask;
    uint32_t next = ((i_mask & ~mask) | (val & mask)) & 0x7FFu;
    /* INTC mask writes are owned by the guest, never by a device repair. */
    i_mask = next;
    imask_trace_record(old, i_mask, width);
    {
        extern void sio_card_handoff_on_imask(uint32_t old_mask, uint32_t new_mask);
        sio_card_handoff_on_imask(old, i_mask);
    }
    psx_irq_refresh_cause_ip2();
}

/* Getters for debug server */
int memory_get_imask_bit7_set_count(void) { return imask_bit7_set_count; }
int memory_get_imask_bit7_clear_count(void) { return imask_bit7_clear_count; }
const ImaskTraceEntry *memory_get_imask_trace(int *idx_out, int *count_out) {
    if (idx_out) *idx_out = imask_trace_idx;
    if (count_out) *count_out = imask_trace_count;
    return imask_trace;
}

/* Tier 1 write-trace hooks (implemented in debug_server.c). */
extern void debug_server_trace_write_check(uint32_t phys, uint32_t old_val,
                                           uint32_t new_val, uint8_t width);
extern void debug_server_trace_mmio_write(uint32_t addr, uint32_t val, uint8_t width);
extern void debug_server_trace_mmio_read(uint32_t addr, uint32_t val, uint8_t width);
/* Targeted main-RAM read watch (debug_server.c). Flag gates the hot read path. */
extern int  g_ram_read_watch_active;
/* Called by the guest-load entry points psx_read_word/half/byte with the
 * virtual address and the PC the load published (cpu_state.h encoding; 0 for
 * none and for a DMA read). Host reads take psx_host_read_* or
 * psx_peek_*_untraced, which never reach it. */
extern void debug_server_trace_ram_read(uint32_t addr, uint32_t val, uint8_t width,
                                        uint32_t load_pc);
/* The PC of the guest load about to reach psx_read_* (cpu_state.h
 * PSX_DEBUG_LOAD_PC, dirty_ram_interp.c), tagged PSX_LOAD_PC_*; 0 = none.
 * Defined here, not in debug_server.c, so the overlay memory view can
 * point at it in every build. */
uint32_t g_debug_last_load_pc;

/* Main-RAM read watch, out of line (the flag test stays in the callers,
 * psx_read_word/half/byte). The read takes the published PC before it runs,
 * so a read nested inside it (an MMIO handler that syncs a device which reads
 * RAM, a lockstep or data-shard hook) finds none and never takes the load's
 * PC; the load reports after its value is known. A later read that published
 * nothing is not given it either. A DMA read (one serviced inside a load's
 * timing included) leaves the PC to the CPU load it belongs to. */
static uint32_t ram_read_watch_take_pc(void) {
    if (g_dma_exec_depth != 0) return 0u;
    const uint32_t load_pc = g_debug_last_load_pc;
    g_debug_last_load_pc = 0u;
    return load_pc;
}
/* The SWL/SWR merge read published PSX_LOAD_PC_SKIP: it is not reported. */
static void ram_read_watch_note(uint32_t addr, uint32_t val, uint8_t width,
                                uint32_t load_pc) {
    if (load_pc == PSX_LOAD_PC_SKIP) return;
    debug_server_trace_ram_read(addr, val, width, load_pc);
}
extern void debug_server_trace_entryint_write(uint32_t phys, uint32_t old_val,
                                              uint32_t new_val, uint8_t width);
extern CPUState *debug_cpu_ptr;
extern uint32_t g_debug_last_store_pc;

/* Parity last-writer provenance (parity_trace.c): note every main-RAM write so
 * the watch-word last-writer table tracks the exact producing store. No-op
 * unless the parity ring is armed. */
extern void parity_trace_note_write(uint32_t addr, uint32_t width, uint32_t writer_pc);

/* Effective writer PC for provenance: during a DMA transfer the last CPU-store
 * PC is stale/unrelated, so attribute DMA-sourced RAM writes to the PC that
 * kicked the DMA (dma.c). Matches the wtrace recorder's DMA attribution. */
extern int      g_dma_exec_depth;
extern uint32_t g_dma_initiator_pc;
static inline uint32_t effective_store_pc(void) {
    return (g_dma_exec_depth > 0 && g_dma_initiator_pc) ? g_dma_initiator_pc
                                                        : g_debug_last_store_pc;
}

/* Card-byte destination capture (Phase 3 audit). Always-on. */
extern int card_data_writes_check(uint32_t phys, uint32_t value, uint8_t width);

static inline uint32_t read_ram_word(uint32_t phys) {
    return  (uint32_t)ram[phys]
         | ((uint32_t)ram[phys + 1] << 8)
         | ((uint32_t)ram[phys + 2] << 16)
         | ((uint32_t)ram[phys + 3] << 24);
}
static inline uint16_t read_ram_half(uint32_t phys) {
    return (uint16_t)ram[phys] | ((uint16_t)ram[phys + 1] << 8);
}

/* SCPH-1001 store-PC keys for code that runs relocated (docs/SEGMENT_AWARE_CODE.md
 * §9). `pc` is the PC the CPU executes the store at, which the compiled BIOS
 * (BiosAddressModel::runtime_pc) and the interpreter both stamp; `rom` is the
 * store's address in the image. A RAM PC alone is ambiguous: another BIOS, or
 * game code once the region is reused, can run a store there. So the key
 * matches only SCPH-1001's own instruction: the active image is SCPH-1001 and
 * the RAM word at `pc` is still the ROM word it was copied from. That limits
 * each key to the one store its ROM-address key named before the re-key, now
 * whichever backend runs it. */
#include "psx_bios_known_images.h"
static inline int scph1001_relocated_store(uint32_t pc, uint32_t rom) {
    if (g_debug_last_store_pc != pc) return 0;
    static uint32_t s_scph1001_crc = 0;
    if (!s_scph1001_crc) {
        const PsxKnownBiosImage* img = psx_known_bios_by_stem("SCPH1001");
        s_scph1001_crc = img ? img->crc32 : 0xFFFFFFFFu;
    }
    if (psx_bios_image.image_crc32 != s_scph1001_crc) return 0;
    const uint32_t phys = pc & 0x1FFFFFFFu;
    const uint32_t off = rom & (BIOS_ROM_SIZE - 1u);
    if (phys + 4u > RAM_SIZE) return 0;
    const uint32_t rom_word = (uint32_t)bios_rom[off]
                            | ((uint32_t)bios_rom[off + 1] << 8)
                            | ((uint32_t)bios_rom[off + 2] << 16)
                            | ((uint32_t)bios_rom[off + 3] << 24);
    return read_ram_word(phys) == rom_word;
}

/* SPU registers are now handled by spu.c */

void memory_set_sr_ptr(const uint32_t *p) { g_psx_memory_sr_ptr = p; }
uint32_t memory_get_sr(void) { return g_psx_memory_sr_ptr ? *g_psx_memory_sr_ptr : 0; }

static uint32_t s_bios_checksum = 0;
uint32_t memory_get_bios_checksum(void) { return s_bios_checksum; }

void memory_init(const char* bios_path) {
#if PSX_BOARD_EXTERNAL
    if (!psx_board_initialize()) psx_fatal_halt("board_initialization_failed");
    psx_board_reset();
#endif
    psx_ram_apply_size_request();
    memset(ram, 0, sizeof(ram));
    memset(scratchpad, 0, sizeof(scratchpad));
    /* Rematch re-enters without process exit — wipe sticky I/O regs that
     * live outside device *_init (I_STAT/I_MASK cleared in interrupts_init). */
    memset(mem_ctrl, 0, sizeof(mem_ctrl));
    ram_size_reg = 0;
    i_stat = 0;
    i_mask = 0;
    /* Host dirty/text/overlay bitmaps survive memset(ram) and fork dig0. */
    dirty_ram_reset_for_boot();
    /* Re-latch kbless window from the newly activated psx_bios_image. */
    psx_kernel_bless_reset_for_boot();

    FILE* f = fopen(bios_path, "rb");
    if (!f) {
        fprintf(stderr, "FATAL: cannot open BIOS file: %s\n", bios_path);
        exit(1);
    }
    size_t n = fread(bios_rom, 1, BIOS_ROM_SIZE, f);
    fclose(f);
    if (n != BIOS_ROM_SIZE) {
        fprintf(stderr, "FATAL: BIOS file %s is %zu bytes (expected %d)\n",
                bios_path, n, BIOS_ROM_SIZE);
        exit(1);
    }
    s_bios_checksum = 0;
    for (uint32_t i = 0; i < BIOS_ROM_SIZE / 4; i++)
        s_bios_checksum += ((const uint32_t*)bios_rom)[i];
}

/* Unmapped-register access INSIDE the I/O window (0x1F801000..0x1F803FFF):
 * real hardware open-buses these (reads return garbage, writes vanish; no
 * fault) and games genuinely hit them — Tomba2's late attract sweeps a wild
 * byte loop across the whole window (bzero/read over a 0xDF80xxxx pointer).
 * Beetle returns 0 / ignores. Match it: count + (already ring-traced by the
 * callers' mmio trace hooks) + open-bus. Genuinely unknown-DEVICE reads are
 * still observable via the always-on MMIO rings and these counters — probes
 * query the rings, per the ring-buffer doctrine. mmio_fatal is retired. */
uint64_t g_io_openbus_reads;
uint64_t g_io_openbus_writes;

static void mmio_fatal(uint32_t vaddr, uint32_t phys, const char* op) {
    static char reason[96];
    snprintf(reason, sizeof(reason), "MMIO %s @ 0x%08X (phys 0x%08X)", op, vaddr, phys);
    fprintf(stderr, "%s\n", reason);
    fflush(stderr);
    FILE* cf = fopen("psx_crash.txt", "w");
    if (cf) { fprintf(cf, "%s\n", reason); fclose(cf); }
    psx_fatal_halt(reason);
}

static void mmio_unimplemented(uint32_t addr, const char* op) {
    static char reason[96];
    snprintf(reason, sizeof(reason), "UNIMPLEMENTED MMIO %s @ 0x%08X", op, addr);
    fprintf(stderr, "%s\n", reason);
    fflush(stderr);
    /* Also write to a crash file for capture when stderr is lost. */
    FILE* cf = fopen("psx_crash.txt", "w");
    if (cf) { fprintf(cf, "%s\n", reason); fclose(cf); }
    psx_fatal_halt(reason);
}

static void unmapped_fatal(uint32_t vaddr, uint32_t phys, const char* op) {
    /* On real PS1 hardware, reads from unmapped addresses return open bus
     * (typically the last value on the data bus, or 0xFFFFFFFF).
     * The BIOS intentionally probes unmapped regions (RAM size detection,
     * expansion hardware detection). Fatal abort would prevent normal boot. */
#if PSX_BOARD_EXTERNAL
    static char reason[96];
    snprintf(reason, sizeof(reason), "board_unmapped_%s_at_%08X", op, vaddr);
    (void)phys;
    psx_fatal_halt(reason);
#else
    (void)vaddr; (void)phys; (void)op;
#endif
}

#if PSX_BOARD_EXTERNAL
static void board_bus_fault(uint32_t address, unsigned width, int write) {
    static char reason[96];
    snprintf(reason, sizeof(reason), "board_bus_%s_%u_at_%08X",
             write ? "write" : "read", width, address);
    psx_fatal_halt(reason);
}
static int board_read(uint32_t phys, unsigned width, uint32_t *value) {
    PsxBoardBusResult result;
    if (phys < PSX_MAIN_RAM_WINDOW_BYTES || !psx_board_claims(phys)) return 0;
    psx_cyc_batch_flush();
    psx_devices_mmio_sync_at(phys, 0);
    result = psx_board_read(phys, width, value, psx_cycle_count);
    /* A read can consume FIFO data or re-arm an IRQ; recompute from the
     * resulting board state, never from the entry barrier's old schedule. */
    psx_next_service_cycle = 0;
    g_psx_cycle_fast_limit = 0;
    if (result != PSX_BOARD_HANDLED) board_bus_fault(phys, width, 0);
    debug_server_trace_mmio_read(phys, *value, (uint8_t)width);
    return 1;
}
static int board_write(uint32_t phys, unsigned width, uint32_t value) {
    PsxBoardBusResult result;
    if (phys < PSX_MAIN_RAM_WINDOW_BYTES || !psx_board_claims(phys)) return 0;
    psx_cyc_batch_flush();
    psx_devices_mmio_sync_at(phys, 1);
    debug_server_trace_mmio_write(phys, value, (uint8_t)width);
    result = psx_board_write(phys, width, value, psx_cycle_count);
    psx_next_service_cycle = 0;
    g_psx_cycle_fast_limit = 0;
    if (result != PSX_BOARD_HANDLED) board_bus_fault(phys, width, 1);
    return 1;
}
#endif

/* --- MMIO read/write helpers --- */

static uint32_t mmio_read32_impl(uint32_t addr) {
    SHADOW_NOTE_MMIO();
    NOTE_PURE_MMIO_READ(addr);
    /* Memory control: 0x1F801000..0x1F801020 */
    if (addr >= 0x1F801000u && addr <= 0x1F80103Cu) {
        return mem_ctrl[(addr - 0x1F801000u) >> 2];
    }
    /* SIO: 0x1F801040..0x1F80105F */
    if (addr >= 0x1F801040u && addr <= 0x1F80105Fu) {
        return sio_read(addr);
    }
    /* RAM size: 0x1F801060 */
    if (addr == 0x1F801060u) {
        return ram_size_reg;
    }
    /* Interrupts: 0x1F801070, 0x1F801074 */
    if (addr == 0x1F801070u) {
        if (!g_psx_render_pass_active) sio_tick(0);
        return i_stat;
    }
    if (addr == 0x1F801074u) return i_mask;
    /* DMA: 0x1F801080..0x1F8010FF */
    if (addr >= 0x1F801080u && addr <= 0x1F8010FFu) {
        return dma_read(addr);
    }
    /* Timers: 0x1F801100..0x1F80112F */
    if (addr >= 0x1F801100u && addr <= 0x1F80112Fu) {
        return timers_read(addr);
    }
    /* CDROM register block: four mirrors of the four byte registers. */
    if (addr >= 0x1F801800u && addr <= 0x1F80180Fu) {
        return cdrom_read(0x1F801800u | (addr & 3u));
    }
    /* GPU: 0x1F801810 (GPUREAD), 0x1F801814 (GPUSTAT) */
    if (addr == 0x1F801810u) return gpu_read_gpuread();
    if (addr == 0x1F801814u) return gpu_read_gpustat();
    /* MDEC: 0x1F801820, 0x1F801824 */
    if (addr == 0x1F801820u || addr == 0x1F801824u) return mdec_read(addr);
    /* SPU: 0x1F801C00..0x1F801FFF */
    if (addr >= 0x1F801C00u && addr <= 0x1F801FFFu) {
        /* The SPU bus is 16-bit; CPU words visit the adjacent registers. */
        uint32_t lo = spu_read(addr) & 0xFFFFu;
        uint32_t hi = spu_read(addr + 2u) & 0xFFFFu;
        return lo | (hi << 16);
    }
    /* Expansion 2 / POST: 0x1F802000..0x1F802FFF */
    if (addr >= 0x1F802000u && addr <= 0x1F802FFFu) {
        return 0;
    }
    { /* open-bus (Beetle parity) */ g_io_openbus_reads++;  return 0;; }
    return 0;
}

/* Thin wrapper: record the loaded value into the MMIO-READ trace ring AFTER the
 * single (side-effecting) read. Callers use mmio_read32; the body is _impl, so
 * the device read executes exactly once. */
static uint32_t mmio_read32(uint32_t addr) {
    if (g_psx_render_pass_active && !render_pass_mmio_read_allowed(addr, 4)) return 0;
    psx_devices_mmio_sync_at(addr, 0);
    uint32_t v = mmio_read32_impl(addr);
    debug_server_trace_mmio_read(addr, v, 4);
    return v;
}

static void mmio_write32(uint32_t addr, uint32_t val) {
    psx_devices_mmio_sync_at(addr, 1);
    SHADOW_NOTE_MMIO();
    debug_server_trace_mmio_write(addr, val, 4);
    /* Memory control: 0x1F801000..0x1F801020 */
    if (addr >= 0x1F801000u && addr <= 0x1F80103Cu) {
        mem_ctrl[(addr - 0x1F801000u) >> 2] = val;
        return;
    }
    /* SIO: 0x1F801040..0x1F80105F */
    if (addr >= 0x1F801040u && addr <= 0x1F80105Fu) {
        sio_write(addr, val);
        return;
    }
    /* RAM size: 0x1F801060 */
    if (addr == 0x1F801060u) {
        ram_size_reg = val;
        return;
    }
    /* Interrupts: 0x1F801070, 0x1F801074 */
    if (addr == 0x1F801070u) { interrupt_write_stat_masked(val, 0xFFFFFFFFu); return; }
    if (addr == 0x1F801074u) { interrupt_write_mask_masked(val, 0xFFFFFFFFu, 32); return; }
    /* DMA: 0x1F801080..0x1F8010FF */
    if (addr >= 0x1F801080u && addr <= 0x1F8010FFu) {
        dma_write(addr, val);
        return;
    }
    /* Timers: 0x1F801100..0x1F80112F */
    if (addr >= 0x1F801100u && addr <= 0x1F80112Fu) {
        timers_write(addr, val);
        return;
    }
    /* CDROM register block: four mirrors of the four byte registers. */
    if (addr >= 0x1F801800u && addr <= 0x1F80180Fu) {
        cdrom_write(0x1F801800u | (addr & 3u), val);
        return;
    }
    /* GPU GP0: 0x1F801810, GP1: 0x1F801814 */
    if (addr == 0x1F801810u) {
        uint32_t src = addr;
        /* SCPH-1001 shell store to GP0. The shell runs relocated at
         * 0x80030000, so ROM 0xBFC38B1C executes at 0x80050B1C
         * (scph1001_relocated_store). */
        if (debug_cpu_ptr && scph1001_relocated_store(0x80050B1Cu, 0xBFC38B1Cu)) {
            /* The same packet key as the DMA/GPU source keys (retail: the
             * 0x1FFFFC fold). */
            src = psx_gpu_packet_key(debug_cpu_ptr->gpr[4] - 4u);
        }
        gpu_set_gp0_source(src);
        gpu_write_gp0(val);
        return;
    }
    if (addr == 0x1F801814u) { gpu_write_gp1(val); return; }
    /* MDEC: 0x1F801820, 0x1F801824 */
    if (addr == 0x1F801820u || addr == 0x1F801824u) { mdec_write(addr, val); return; }
    /* SPU: 0x1F801C00..0x1F801FFF */
    if (addr >= 0x1F801C00u && addr <= 0x1F801FFFu) {
        spu_write(addr, val & 0xFFFFu);
        spu_write(addr + 2u, val >> 16);
        return;
    }
    /* Expansion 2 / POST: 0x1F802000..0x1F802FFF */
    if (addr >= 0x1F802000u && addr <= 0x1F802FFFu) {
        return; /* POST port — ignore */
    }
    { /* open-bus (Beetle parity) */ g_io_openbus_writes++; return;; }
}

static uint16_t mmio_read16_impl(uint32_t addr) {
    SHADOW_NOTE_MMIO();
    NOTE_PURE_MMIO_READ(addr);
    /* Memory control: 0x1F801000..0x1F80103C — halfword lane of the 32-bit
     * register (games touch EXP1/EXP2 config with sub-word accesses; Tomba2's
     * late attract byte-writes 0x1F801000). */
    if (addr >= 0x1F801000u && addr <= 0x1F80103Fu) {
        uint32_t v = mem_ctrl[(addr - 0x1F801000u) >> 2];
        return (uint16_t)(v >> (8u * (addr & 2u)));
    }
    if (addr >= 0x1F801060u && addr <= 0x1F801063u) {
        return (uint16_t)(ram_size_reg >> (8u * (addr & 2u)));
    }
    /* SIO: 0x1F801040..0x1F80105F */
    if (addr >= 0x1F801040u && addr <= 0x1F80105Fu) {
        return (uint16_t)sio_read(addr);
    }
    /* Interrupts */
    if (addr >= 0x1F801070u && addr <= 0x1F801072u) {
        if (!g_psx_render_pass_active) sio_tick(0);
        uint32_t shift = (addr & 2u) ? 16u : 0u;
        return (uint16_t)(i_stat >> shift);
    }
    if (addr >= 0x1F801074u && addr <= 0x1F801076u) {
        uint32_t shift = (addr & 2u) ? 16u : 0u;
        return (uint16_t)(i_mask >> shift);
    }
    /* Timers: 0x1F801100..0x1F80112F */
    if (addr >= 0x1F801100u && addr <= 0x1F80112Fu) {
        return (uint16_t)timers_read(addr);
    }
    /* DMA: 0x1F801080..0x1F8010FF */
    if (addr >= 0x1F801080u && addr <= 0x1F8010FFu) {
        uint32_t val = dma_read(addr & ~3u);
        return (addr & 2) ? (uint16_t)(val >> 16) : (uint16_t)val;
    }
    /* MDEC: 0x1F801820..0x1F801827 */
    if (addr >= 0x1F801820u && addr <= 0x1F801827u) {
        uint32_t val = mdec_read(addr & ~3u);
        return (addr & 2) ? (uint16_t)(val >> 16) : (uint16_t)val;
    }
    /* SPU: 0x1F801C00..0x1F801FFF */
    if (addr >= 0x1F801C00u && addr <= 0x1F801FFFu) {
        return (uint16_t)spu_read(addr);
    }
    { /* open-bus (Beetle parity) */ g_io_openbus_reads++;  return 0;; }
    return 0;
}

static uint16_t mmio_read16(uint32_t addr) {
    if (g_psx_render_pass_active && !render_pass_mmio_read_allowed(addr, 2)) return 0;
    psx_devices_mmio_sync_at(addr, 0);
    uint16_t v = mmio_read16_impl(addr);
    debug_server_trace_mmio_read(addr, (uint32_t)v, 2);
    return v;
}

static void mmio_write16(uint32_t addr, uint16_t val) {
    psx_devices_mmio_sync_at(addr, 1);
    SHADOW_NOTE_MMIO();
    debug_server_trace_mmio_write(addr, (uint32_t)val, 2);
    /* Memory control: 0x1F801000..0x1F80103C — halfword lane RMW. */
    if (addr >= 0x1F801000u && addr <= 0x1F80103Fu) {
        uint32_t idx = (addr - 0x1F801000u) >> 2;
        uint32_t shift = 8u * (addr & 2u);
        mem_ctrl[idx] = (mem_ctrl[idx] & ~(0xFFFFu << shift))
                      | ((uint32_t)val << shift);
        return;
    }
    /* RAM size register: 0x1F801060 — halfword lane RMW. */
    if (addr >= 0x1F801060u && addr <= 0x1F801063u) {
        uint32_t shift = 8u * (addr & 2u);
        ram_size_reg = (ram_size_reg & ~(0xFFFFu << shift))
                     | ((uint32_t)val << shift);
        return;
    }
    /* SIO: 0x1F801040..0x1F80105F */
    if (addr >= 0x1F801040u && addr <= 0x1F80105Fu) {
        sio_write(addr, val);
        return;
    }
    /* Interrupts */
    if (addr >= 0x1F801070u && addr <= 0x1F801072u) {
        uint32_t shift = (addr & 2u) ? 16u : 0u;
        interrupt_write_stat_masked((uint32_t)val << shift, 0xFFFFu << shift);
        return;
    }
    if (addr >= 0x1F801074u && addr <= 0x1F801076u) {
        uint32_t shift = (addr & 2u) ? 16u : 0u;
        interrupt_write_mask_masked((uint32_t)val << shift, 0xFFFFu << shift, 16);
        return;
    }
    /* Timers: 0x1F801100..0x1F80112F */
    if (addr >= 0x1F801100u && addr <= 0x1F80112Fu) {
        timers_write(addr, val);
        return;
    }
    /* DMA: 0x1F801080..0x1F8010FF */
    if (addr >= 0x1F801080u && addr <= 0x1F8010FFu) {
        uint32_t aligned = addr & ~3u;
        uint32_t shift = (addr & 2) ? 16u : 0u;
        uint32_t mask = 0xFFFFu << shift;
        dma_write_masked(aligned, (uint32_t)val << shift, mask);
        return;
    }
    /* MDEC: 0x1F801820..0x1F801827 */
    if (addr >= 0x1F801820u && addr <= 0x1F801827u) {
        uint32_t aligned = addr & ~3u;
        uint32_t cur = mdec_read(aligned);
        if (addr & 2)
            cur = (cur & 0x0000FFFFu) | ((uint32_t)val << 16);
        else
            cur = (cur & 0xFFFF0000u) | (uint32_t)val;
        mdec_write(aligned, cur);
        return;
    }
    /* SPU: 0x1F801C00..0x1F801FFF */
    if (addr >= 0x1F801C00u && addr <= 0x1F801FFFu) {
        spu_write(addr, val);
        return;
    }
    { /* open-bus (Beetle parity) */ g_io_openbus_writes++; return;; }
}

static uint8_t mmio_read8_impl(uint32_t addr) {
    SHADOW_NOTE_MMIO();
    /* Memory control: 0x1F801000..0x1F80103C — byte lane of the 32-bit reg. */
    if (addr >= 0x1F801000u && addr <= 0x1F80103Fu) {
        uint32_t v = mem_ctrl[(addr - 0x1F801000u) >> 2];
        return (uint8_t)(v >> (8u * (addr & 3u)));
    }
    if (addr >= 0x1F801060u && addr <= 0x1F801063u) {
        return (uint8_t)(ram_size_reg >> (8u * (addr & 3u)));
    }
    /* Interrupts: 0x1F801070..0x1F801077 (I_STAT, I_MASK) */
    if (addr >= 0x1F801070u && addr <= 0x1F801077u) {
        if (addr < 0x1F801074u && !g_psx_render_pass_active) sio_tick(0);
        uint32_t val = (addr < 0x1F801074u) ? i_stat : i_mask;
        return (uint8_t)(val >> (8 * (addr & 3)));
    }
    /* SIO: 0x1F801040..0x1F80104F */
    if (addr >= 0x1F801040u && addr <= 0x1F80104Fu) {
        return (uint8_t)sio_read(addr & ~3u);
    }
    /* DMA: 0x1F801080..0x1F8010FF — byte reads return the corresponding
     * byte of the 32-bit register.  The BIOS shell reads DICR (0x1F8010F4)
     * as individual bytes during interrupt handling. */
    if (addr >= 0x1F801080u && addr <= 0x1F8010FFu) {
        uint32_t aligned = addr & ~3u;
        uint32_t val = dma_read(aligned);
        return (uint8_t)(val >> (8 * (addr & 3)));
    }
    /* MDEC: 0x1F801820..0x1F801827 */
    if (addr >= 0x1F801820u && addr <= 0x1F801827u) {
        uint32_t val = mdec_read(addr & ~3u);
        return (uint8_t)(val >> (8 * (addr & 3)));
    }
    /* CDROM register block: four mirrors of the four byte registers. */
    if (addr >= 0x1F801800u && addr <= 0x1F80180Fu) {
        return (uint8_t)cdrom_read(0x1F801800u | (addr & 3u));
    }
    /* Expansion 2 / POST: 0x1F802000..0x1F802FFF */
    if (addr >= 0x1F802000u && addr <= 0x1F802FFFu) {
        return 0;
    }
    { /* open-bus (Beetle parity) */ g_io_openbus_reads++;  return 0;; }
    return 0;
}

static uint8_t mmio_read8(uint32_t addr) {
    if (g_psx_render_pass_active && !render_pass_mmio_read_allowed(addr, 1)) return 0;
    psx_devices_mmio_sync_at(addr, 0);
    uint8_t v = mmio_read8_impl(addr);
    debug_server_trace_mmio_read(addr, (uint32_t)v, 1);
    return v;
}

static void mmio_write8(uint32_t addr, uint8_t val) {
    psx_devices_mmio_sync_at(addr, 1);
    SHADOW_NOTE_MMIO();
    debug_server_trace_mmio_write(addr, (uint32_t)val, 1);
    /* Memory control: 0x1F801000..0x1F80103C — byte lane RMW. Tomba2's late
     * attract byte-writes the EXP1 base register at 0x1F801000; only the
     * 32-bit path covered the block and the byte path fatal'd. */
    if (addr >= 0x1F801000u && addr <= 0x1F80103Fu) {
        uint32_t idx = (addr - 0x1F801000u) >> 2;
        uint32_t shift = 8u * (addr & 3u);
        mem_ctrl[idx] = (mem_ctrl[idx] & ~(0xFFu << shift))
                      | ((uint32_t)val << shift);
        return;
    }
    /* RAM size register: 0x1F801060 — byte lane RMW (Tomba2 late attract). */
    if (addr >= 0x1F801060u && addr <= 0x1F801063u) {
        uint32_t shift = 8u * (addr & 3u);
        ram_size_reg = (ram_size_reg & ~(0xFFu << shift))
                     | ((uint32_t)val << shift);
        return;
    }
    /* Interrupts: partial stores affect only the addressed byte lane. */
    if (addr >= 0x1F801070u && addr <= 0x1F801073u) {
        uint32_t shift = 8u * (addr & 3u);
        interrupt_write_stat_masked((uint32_t)val << shift, 0xFFu << shift);
        return;
    }
    if (addr >= 0x1F801074u && addr <= 0x1F801077u) {
        uint32_t shift = 8u * (addr & 3u);
        interrupt_write_mask_masked((uint32_t)val << shift, 0xFFu << shift, 8);
        return;
    }
    /* SIO: 0x1F801040..0x1F80105F */
    if (addr >= 0x1F801040u && addr <= 0x1F80105Fu) {
        sio_write(addr & ~3u, (uint32_t)val);
        return;
    }
    /* DMA: 0x1F801080..0x1F8010FF — byte writes update the corresponding
     * byte of the 32-bit register.  Needed for DICR byte-level access. */
    if (addr >= 0x1F801080u && addr <= 0x1F8010FFu) {
        uint32_t aligned = addr & ~3u;
        uint32_t shift = 8 * (addr & 3);
        uint32_t mask = 0xFFu << shift;
        dma_write_masked(aligned, (uint32_t)val << shift, mask);
        return;
    }
    /* Timers: 0x1F801100..0x1F80112F — byte writes update the addressed byte
     * lane of the 32-bit register. Byte stores to timer registers are valid
     * hardware accesses; mmio_write16/32 already route here via timers_write, so
     * write8 must too (otherwise a guest `sb` to a timer fails loud). */
    if (addr >= 0x1F801100u && addr <= 0x1F80112Fu) {
        uint32_t aligned = addr & ~3u;
        uint32_t cur = timers_read(aligned);
        uint32_t shift = 8 * (addr & 3);
        cur = (cur & ~(0xFFu << shift)) | ((uint32_t)val << shift);
        timers_write(aligned, cur);
        return;
    }
    /* MDEC: 0x1F801820..0x1F801827 */
    if (addr >= 0x1F801820u && addr <= 0x1F801827u) {
        uint32_t aligned = addr & ~3u;
        uint32_t cur = mdec_read(aligned);
        uint32_t shift = 8 * (addr & 3);
        cur = (cur & ~(0xFFu << shift)) | ((uint32_t)val << shift);
        mdec_write(aligned, cur);
        return;
    }
    /* CDROM register block: four mirrors of the four byte registers. */
    if (addr >= 0x1F801800u && addr <= 0x1F80180Fu) {
        cdrom_write(0x1F801800u | (addr & 3u), val);
        return;
    }
    /* Expansion 2 / POST: 0x1F802000..0x1F802FFF */
    if (addr >= 0x1F802000u && addr <= 0x1F802FFFu) {
        return;
    }
    { /* open-bus (Beetle parity) */ g_io_openbus_writes++; return;; }
}

/* --- Read functions --- */

/* lockstep: 1 while a guest-direct memory op's REAL body runs, so nested ops
 * (device-emulation reads triggered by an MMIO write, etc.) are not recorded —
 * the shadow replay verifies writes without performing them, so it never sees
 * those device-internal accesses. Interrupt-handler ops are excluded too
 * (psx_get_in_exception): the replay runs only the block, never the handler. */
static int s_ls_op_active = 0;
extern int g_ls_suppress_record;
extern int g_dma_exec_depth;
extern int psx_get_in_exception(void);

/* Host callers (mods, debug and HLE helpers) can make a halfword or word
 * access at an address the CPU cannot: a misaligned CPU load or store raises
 * an address error (PSX-SPX cpuspecifications, "Load/Store Alignment"), so the
 * bus never sees one. Such an access is performed as byte accesses at
 * consecutive addresses, each decoded on its own. Inside a region that reads
 * and writes the same bytes as before; at the end of the scratchpad, the BIOS
 * ROM or the live RAM the remaining bytes go to whatever the physical map
 * holds next (the next RAM mirror, the mod GPU-DMA aperture, open bus) rather
 * than past the end of a host array. An access that starts in the I/O window
 * stays one device access: a register access has side effects (FIFO pops,
 * acknowledges) that a split would repeat. Aligned accesses never cross a
 * region end, so they are not split. */
static inline int access_is_split(uint32_t addr, uint32_t width) {
    const uint32_t phys = addr & 0x1FFFFFFFu;
    return (addr & (width - 1u)) && (phys < 0x1F801000u || phys > 0x1F803FFFu);
}
static uint8_t psx_read_byte_raw(uint32_t addr);
static uint32_t read_split(uint32_t addr, uint32_t width) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < width; i++)
        v |= (uint32_t)psx_read_byte_raw(addr + i) << (8u * i);
    return v;
}

static uint32_t psx_read_word_raw(uint32_t addr);
static uint32_t psx_read_word_guest(uint32_t addr);
/* Main-RAM read watch (debug): the flag is 0 in normal runs, so a guest
 * load pays one predictable branch. */
uint32_t psx_read_word(uint32_t addr) {
    if (!g_ram_read_watch_active) return psx_read_word_guest(addr);
    const uint32_t load_pc = ram_read_watch_take_pc();
    const uint32_t v = psx_read_word_guest(addr);
    ram_read_watch_note(addr, v, 4u, load_pc);
    return v;
}
/* data-shard capture feed (data_shards.c): record guest reads/writes while a
 * capture window is armed. Same exclusions as the lockstep hooks: never in
 * exception context (ISR work replays live), never under DMA (DMA writes
 * poison the window via ds_note_dma_write instead). */
static uint32_t psx_read_word_guest(uint32_t addr) {
    psx_memory_note_helper_width(addr, 0u, 4u);
    if (g_ls_mode == 2) return ls_read_hook(addr, 4, 0u);
    if (g_ds_recording && g_dma_exec_depth == 0 && !psx_get_in_exception())
        ds_note_read(addr, 4);
    if (g_ls_mode != 1 || s_ls_op_active || g_ls_suppress_record || g_dma_exec_depth > 0) return psx_read_word_raw(addr);
    s_ls_op_active = 1;
    uint32_t v = psx_read_word_raw(addr);
    s_ls_op_active = 0;
    if (!psx_get_in_exception()) ls_read_hook(addr, 4, v);
    return v;
}
/* Untraced word peek for HOST-SIDE inspection: same address decode as a guest
 * read, but no lockstep record, no lockstep-replay substitution, and no
 * data-shard capture. Use this for anything the guest did not
 * actually execute — residency guards, host-side checks, diagnostics — so a
 * host inspection can never appear in a guest read stream (which would both
 * dirty every divergence comparison and, under replay, return replayed data
 * instead of resident bytes). Never use it to service a guest load. */
uint32_t psx_peek_word_untraced(uint32_t addr) {
    return psx_read_word_raw(addr);
}
/* Host reads that are not guest loads (mods, widescreen and other enhancement
 * logic, runtime bookkeeping, diagnostic rings): the guest read path with its
 * lockstep and data-shard behavior unchanged, minus the main-RAM read watch,
 * so ramread never reports them and never hands them a guest load's PC. */
uint32_t psx_host_read_word(uint32_t addr) {
    return psx_read_word_guest(addr);
}
/* Physical address of a CPU/DMA main-RAM access. Fold KUSEG/KSEG0/KSEG1 first
 * (0x1FFFFFFF), then fold the 2nd-4th main-RAM mirrors: real hardware mirrors the
 * 2 MB DRAM across the WHOLE 0..0x7FFFFF physical window (PSX-SPX memorymap,
 * "Memory Mirrors": "2MB RAM can be mirrored to the first 8MB"). A game
 * may legitimately place its stack at the top of that window — Tsumu Light computes
 * sp = (ramtop-8)|0x80000000 with its ramtop constant 0x00800000, giving sp=0x807FFFF8
 * (top of the 4th mirror). Without this fold those accesses miss DRAM (`< RAM_SIZE`
 * fails) and hit open bus: stores drop, loads return 0, so the first saved return
 * address reads back 0 and `jr ra` derails to PC=0. Identity for phys < RAM_SIZE, so
 * normal-range RAM is byte-identical; MMIO/scratchpad/BIOS (>= 0x800000) untouched. */
static uint32_t psx_read_word_raw(uint32_t addr) {
    /* KSEG2 cache control — before physical translation. */
    if (addr == 0xFFFE0130u) return cache_ctrl;
    /* KSEG2 (0xC0000000+): only cache control (0xFFFE0130, above where
     * applicable) exists there. PSX-SPX memorymap ("Memory Map") lists only
     * the cache control registers at FFFE0000h in KSEG2; every other KSEG2
     * access is unmapped and is a no-op here, as on the Beetle reference. Our flat
     * 0x1FFFFFFF masking routed KSEG2 garbage onto LIVE registers: Tomba2's
     * attract runs a BIOS bzero over a wild 0xDF80xxxx pointer, which zeroed
     * the SIO/memctrl I/O block byte-by-byte and then hit the unmapped-MMIO
     * fatal (frame 9705). Ignore writes, read as 0, count for telemetry. */
    if (addr >= 0xC0000000u) { g_kseg2_ignored_reads++; return 0; }
    if (access_is_split(addr, 4u)) {
        return read_split(addr, 4u);
    }

    uint32_t phys = psx_phys_addr(addr);
#if PSX_BOARD_EXTERNAL
    { uint32_t value; if (board_read(phys, 4u, &value)) return value; }
#endif

    if (phys < RAM_SIZE) {
        /* Host LE load — same bytes as the shift-or form; VLC/decode hot paths
         * issue millions of aligned main-RAM LWs per second. */
        uint32_t v;
        memcpy(&v, &ram[phys], sizeof(v));
        return v;
    }
    {
        uint32_t off;
        if (mod_gpu_dma_memory_offset(phys, 4u, &off)) {
            uint32_t v;
            memcpy(&v, mod_gpu_dma_memory + off, sizeof(v));
            return v;
        }
    }
    /* Expansion 1: 0x1F000000..0x1F7FFFFF — no device, open bus */
    {
        uint32_t off;
        if (mod_memory_offset(phys, 4u, &off)) {
            uint32_t v;
            memcpy(&v, mod_memory + off, sizeof(v));
            return v;
        }
    }
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) {
        return 0xFFFFFFFFu;
    }
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        uint32_t off = phys - 0x1F800000u;
        return  (uint32_t)scratchpad[off]
             | ((uint32_t)scratchpad[off + 1] << 8)
             | ((uint32_t)scratchpad[off + 2] << 16)
             | ((uint32_t)scratchpad[off + 3] << 24);
    }
    if (phys >= 0x1F801000u && phys <= 0x1F803FFFu) {
        return mmio_read32(phys);
    }
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) {
        uint32_t off = phys - 0x1FC00000u;
        return  (uint32_t)bios_rom[off]
             | ((uint32_t)bios_rom[off + 1] << 8)
             | ((uint32_t)bios_rom[off + 2] << 16)
             | ((uint32_t)bios_rom[off + 3] << 24);
    }
    unmapped_fatal(addr, phys, "READ");
    return 0;
}

/* ---- VSync callback-pointer provenance probe (MMX6 boot wedge) -------------
 * The kernel VSync/RCnt callback-block pointer at phys 0x79D44 (KSEG0 0x80079D44)
 * is corrupted to 0x016F0110 at frame ~1188 by a write whose g_debug_last_store_pc
 * is STALE (so it is not a compiled/dirty-interp store — a DMA or runtime mem-op
 * with a wrong destination). This always-on ring records EVERY write to that word
 * at the unified RAM-write chokepoint, tagging CPU-vs-DMA via the dma.c exec flags,
 * so the real corrupting writer (and, if DMA, its channel + madr) is captured even
 * though the per-instruction store-PC tracker can't see it. Dump via `d44_ring`. */
#define D44_PHYS 0x00079D44u
#define D44_RING_CAP 32u
typedef struct {
    uint64_t seq;
    uint32_t val, old, store_pc;
    int32_t  dma_depth, dma_ch;
    uint32_t dma_madr, dma_bcr, frame;
} D44Entry;
D44Entry  g_d44_ring[D44_RING_CAP];
uint64_t  g_d44_seq = 0;
extern uint32_t g_debug_last_store_pc;
extern int      g_dma_exec_depth;     /* >0 while a DMA is moving data (dma.c) */
extern int      g_dma_cur_ch;         /* channel of the in-flight DMA, else -1  */
extern uint32_t g_dma_cur_madr;       /* current MADR of the in-flight DMA      */
extern uint32_t g_dma_cur_bcr;        /* BCR of the in-flight DMA               */
extern uint64_t s_frame_count;
static inline void d44_note(uint32_t phys, uint32_t old, uint32_t val) {
    if (phys != D44_PHYS) return;
    uint64_t i = g_d44_seq++;
    D44Entry *e = &g_d44_ring[i & (D44_RING_CAP - 1u)];
    e->seq = i; e->val = val; e->old = old; e->store_pc = g_debug_last_store_pc;
    e->dma_depth = g_dma_exec_depth; e->dma_ch = g_dma_cur_ch;
    e->dma_madr = g_dma_cur_madr; e->dma_bcr = g_dma_cur_bcr;
    e->frame = (uint32_t)s_frame_count;
}

/* ---- Render-pass stores (render_pass.c, docs/RENDER_PASSES.md) -------------
 * A render pass runs guest draw code in frozen time and afterwards restores
 * RAM, scratchpad, CPU, GPU and DMA state byte-for-byte. Its stores therefore
 * bypass every observer of the live timeline (code-page tracking, overlay
 * watch, write traces, card/parity hooks) and go straight to memory. MMIO is
 * an allow-list: the GPU (GP0, and GP1 DMA-direction / info queries), the GPU
 * and OTC DMA channels with DPCR/DICR, and I_STAT/I_MASK -- all of which the
 * pass restores. Everything else (SPU key-ons, CD, timers, SIO, MDEC, memory
 * control, other DMA channels) would escape the restore, so it is dropped and
 * counted instead. */
uint64_t g_render_pass_dropped_writes[RENDER_PASS_DROP_CLASSES];

/* SR.IsC (Isolate Cache, bit 16). While it is set, a CPU store goes to the
 * caches, never to the bus. This is Beetle PS_CPU::WriteMemory's IsC branch
 * (mednafen/psx/cpu.cpp:482-512), which runs before any address decode:
 *   - I-cache enabled (BIU bit 11) with a tag-test, invalidate or lock mode
 *     bit: the store rewrites the tag and valid bits of its line
 *     (psx_icache_isc_store). FlushCache (A 44h) invalidates the I-cache this
 *     way.
 *   - I-cache enabled, no mode bit: Beetle writes an instruction word, which
 *     the model does not hold.
 *   - D-cache enabled and lock mode clear ((BIU & 0x81) == 0x80): the store
 *     lands in the scratchpad, the D-cache array, at addr & 0x3FF, whatever
 *     region addr is in.
 * Nothing else happens: an isolated store to RAM, MMIO or the BIU register
 * itself is dropped (Beetle routes 0xFFFE0130 through MemRW, libretro.cpp:1053,
 * which only non-isolated stores reach). DMA is not a CPU store; Beetle's DMA
 * writes RAM directly, so IsC does not apply while a transfer moves data.
 * Neither is a host store (psx_host_write_*: mods, FMV skip, debug pokes,
 * enhancement fills); like DMA it reaches memory whatever SR says. */
int g_host_store_depth;   /* >0 inside psx_host_write_* */

/* DMA and host stores have no instruction hook to carry or reset a PGXP
 * shadow. Validation on read cannot catch one that rewrites the identical
 * word: two projections that round to the same integers differ in their
 * fractions and depth, so the old shadow would be believed for a value it
 * did not produce. Drop the touched word's shadow instead. */
static inline void pgxp_untracked_store(uint32_t phys, uint32_t value, uint32_t width) {
#if (defined(PSX_PGXP_OPERATIONS) && PSX_PGXP_OPERATIONS) || \
    (defined(PSX_PGXP_DEMAND_REGIONS) && PSX_PGXP_DEMAND_REGIONS)
    pgxp_write_owned(phys, value, width);
#else
    (void)value; (void)width;
    if (g_dma_exec_depth > 0 || g_host_store_depth > 0)
        pgxp_invalidate_word(phys);
#endif
}

/* The existing inline/DLL observer boundary, with no extra per-access
 * forwarding layer. Observers still see pre-write bytes/precision first. */
#if (defined(PSX_PGXP_OPERATIONS) && PSX_PGXP_OPERATIONS) || \
    (defined(PSX_PGXP_DEMAND_REGIONS) && PSX_PGXP_DEMAND_REGIONS)
void psx_direct_precision_write(uint32_t phys, uint32_t old_value, uint32_t value, uint8_t width) {
    debug_server_trace_write_check(phys, old_value, value, width);
    pgxp_write_owned(phys, value, width);
}
#endif

static inline int cpu_store_isolated(void) {
    return g_psx_memory_sr_ptr && (*g_psx_memory_sr_ptr & 0x10000u) && g_dma_exec_depth == 0 &&
           g_host_store_depth == 0;
}

static void isc_store(uint32_t addr, uint32_t val, uint32_t width) {
    /* The overlay shadow replay cannot redo this (lockstep.h). */
    if (g_ls_mode == 1) ls_shadow_record_unreplayable();
    psx_icache_isc_store(cache_ctrl, addr, val);
    if ((cache_ctrl & (PSX_BIU_DCACHE_ENABLE | PSX_BIU_LOCK)) ==
        PSX_BIU_DCACHE_ENABLE) {
        uint32_t off = addr & 0x3FFu;
        uint32_t old = 0;
        for (uint32_t i = 0; i < width; i++)
            old |= (uint32_t)scratchpad[(off + i) & 0x3FFu] << (8u * i);
        debug_server_trace_write_check(0x1F800000u + off, old, val, (uint8_t)width);
        for (uint32_t i = 0; i < width; i++) {
            pgxp_untracked_store(0x1f800000u + ((off+i)&0x3ffu),val>>(8u*i),1u);
            scratchpad[(off + i) & 0x3FFu] = (uint8_t)(val >> (8u * i));
        }
    }
}

static void render_pass_mmio_write(uint32_t phys, uint32_t val,
                                   uint32_t width) {
    if (width == 4) mmio_write32(phys, val);
    else if (width == 2) mmio_write16(phys, (uint16_t)val);
    else mmio_write8(phys, (uint8_t)val);
}

/* The policy is render_pass_store_to (render_pass_plan.c, unit-tested by
 * render_pass_sandbox_test); this only wires it to memory.c's arrays. */
/* Mod arenas (Expansion-1 mod memory, the GPU-DMA aperture) are guest
 * memory a pass may draw into: a title that moves its primitive buffers there
 * (an extended draw distance) has its passes build their packets there. Each
 * arena page a pass writes is backed up on its first write and put back by
 * render_pass_mod_arenas_rollback(), with the rest of the pass restore. */
#define RP_MOD_PAGES ((MOD_MEMORY_SIZE + PSX_MOD_GPU_DMA_APERTURE_SIZE) / RP_MOD_PAGE)
typedef struct { uint8_t *page; uint32_t index; uint8_t data[RP_MOD_PAGE]; } RpModPage;
static uint8_t  s_rp_mod_bits[RP_MOD_PAGES / 8u];
static RpModPage *s_rp_mod_log = NULL;
static uint32_t s_rp_mod_n = 0, s_rp_mod_cap = 0;
static int      s_rp_mod_lossy = 0;
uint64_t g_render_pass_mod_pages = 0;              /* pages journaled, total */

static int rp_mod_journal(uint8_t *base, uint32_t page_base, uint32_t off,
                          uint32_t width) {
    for (uint32_t pg = off / RP_MOD_PAGE; pg <= (off + width - 1u) / RP_MOD_PAGE; pg++) {
        const uint32_t index = page_base + pg;
        const uint8_t bit = (uint8_t)(1u << (index & 7u));
        if (s_rp_mod_bits[index >> 3] & bit) continue;
        if (s_rp_mod_n == s_rp_mod_cap) {
            uint32_t cap = s_rp_mod_cap ? s_rp_mod_cap * 2u : 64u;
            RpModPage *p = (RpModPage *)realloc(s_rp_mod_log, cap * sizeof *p);
            if (!p) { s_rp_mod_lossy = 1; return 0; }
            s_rp_mod_log = p;
            s_rp_mod_cap = cap;
        }
        s_rp_mod_bits[index >> 3] |= bit;
        s_rp_mod_log[s_rp_mod_n].page = base + pg * RP_MOD_PAGE;
        s_rp_mod_log[s_rp_mod_n].index = index;
        memcpy(s_rp_mod_log[s_rp_mod_n].data, base + pg * RP_MOD_PAGE, RP_MOD_PAGE);
        s_rp_mod_n++;
        g_render_pass_mod_pages++;
    }
    return 1;
}

/* 1 when the store landed in a mod arena (journaled and written). */
static int render_pass_mod_store(uint32_t addr, uint32_t val, uint32_t width) {
    uint32_t phys, off;
    uint8_t *base = NULL;
    uint32_t page_base = 0;
    if (addr >= 0xC0000000u) return 0;
    phys = addr & 0x1FFFFFFFu;
    if (phys < psx_ram_live_bytes()) return 0;
    if (phys < 0x00800000u && psx_ram_live_bytes() < 0x00800000u) return 0;   /* mirrors */
    if (mod_gpu_dma_memory_offset(phys, width, &off)) {
        base = mod_gpu_dma_memory;
        page_base = MOD_MEMORY_SIZE / RP_MOD_PAGE;
    } else if (mod_memory_offset(phys, width, &off)) {
        base = mod_memory;
    } else {
        return 0;
    }
    if (!rp_mod_journal(base, page_base, off, width)) return 1;   /* lossy: drop */
    for (uint32_t i = 0; i < width; i++) base[off + i] = (uint8_t)(val >> (8u * i));
    return 1;
}

void render_pass_mod_arenas_rollback(void) {
    for (uint32_t i = s_rp_mod_n; i-- > 0;) {
        memcpy(s_rp_mod_log[i].page, s_rp_mod_log[i].data, RP_MOD_PAGE);
        s_rp_mod_bits[s_rp_mod_log[i].index >> 3] &=
            (uint8_t)~(1u << (s_rp_mod_log[i].index & 7u));
    }
    s_rp_mod_n = 0;
    s_rp_mod_lossy = 0;
}

int psx_mod_memory_begin_session(int session_owned) {
    return !session_owned || psx_mod_memory_reset_session();
}

int psx_mod_memory_reset_session(void) {
    if (g_psx_render_pass_active) return 0;
    /* An interrupted previous draw can leave journal pages behind. Retire
     * them before reusing their addresses, so a future pass cannot restore
     * the previous session's primitives over its replacement allocations. */
    render_pass_mod_arenas_rollback();
    memset(s_rp_mod_bits, 0, sizeof s_rp_mod_bits);
    memset(mod_memory, 0, sizeof mod_memory);
    memset(mod_gpu_dma_memory, 0, sizeof mod_gpu_dma_memory);
    mod_memory_used = mod_gpu_dma_memory_used = 0;
    g_render_pass_mod_pages = 0;
    return 1;
}

/* FNV-1a over the used part of both arenas (PSX_RENDER_PASS_VERIFY). */
uint64_t render_pass_mod_arenas_hash(void) {
    uint64_t h = 1469598103934665603ULL;
    for (uint32_t i = 0; i < mod_memory_used; i++) h = (h ^ mod_memory[i]) * 1099511628211ULL;
    for (uint32_t i = 0; i < mod_gpu_dma_memory_used; i++)
        h = (h ^ mod_gpu_dma_memory[i]) * 1099511628211ULL;
    return h;
}

/* The byte split of a misaligned host store (access_is_split): each byte is
 * stored where its own address decodes, without counting another store. */
static void store_byte(uint32_t addr, uint8_t val);
static void write_split(uint32_t addr, uint32_t val, uint32_t width) {
    for (uint32_t i = 0; i < width; i++)
        store_byte(addr + i, (uint8_t)(val >> (8u * i)));
}

static void render_pass_store(uint32_t addr, uint32_t val, uint32_t width) {
    RenderPassStoreTarget t;
    int cls;
    /* The same split as outside a pass, taken after the same isolation and
     * KSEG2 decisions as psx_write_*_raw. */
    if (addr < 0xC0000000u && !cpu_store_isolated() && access_is_split(addr, width)) {
        for (uint32_t i = 0; i < width; i++)
            render_pass_store(addr + i, (uint8_t)(val >> (8u * i)), 1u);
        return;
    }
    if (render_pass_mod_store(addr, val, width)) return;
    t.ram = ram;
    t.ram_size = psx_ram_live_bytes();   /* live geometry, as psx_ram_map_write */
    t.scratchpad = scratchpad;
    t.scratchpad_size = SCRATCHPAD_SIZE;
    t.isolate_cache = cpu_store_isolated();
    /* Same cache effect as outside a pass; the pass checkpoint restores the
     * I-cache tags and the scratchpad when it ends. */
    if (t.isolate_cache) isc_store(addr, val, width);
    t.mmio_write = render_pass_mmio_write;
    cls = render_pass_store_to(&t, addr, val, width);
    if (cls >= 0) g_render_pass_dropped_writes[cls]++;
}

static void psx_write_word_raw(uint32_t addr, uint32_t val);
void psx_write_word(uint32_t addr, uint32_t val) {
    psx_memory_note_helper_width(addr, 1u, 4u);
    extern void (*g_overlay_flush_pending_cycles)(void);
    if (g_overlay_flush_pending_cycles) g_overlay_flush_pending_cycles();
    if (g_psx_render_pass_active) { render_pass_store(addr, val, 4); return; }
    if (g_ls_mode == 2) { ls_write_hook(addr, 4, val); return; }
    if (g_ds_recording) {
        if (g_dma_exec_depth > 0) ds_note_dma_write();
        else if (!psx_get_in_exception()) ds_note_write(addr, 4);
    }
    if (g_ls_mode != 1 || s_ls_op_active || g_ls_suppress_record || g_dma_exec_depth > 0) { psx_write_word_raw(addr, val); return; }
    if (!psx_get_in_exception()) ls_write_hook(addr, 4, val);
    s_ls_op_active = 1;
    psx_write_word_raw(addr, val);
    s_ls_op_active = 0;
}
static void psx_write_word_raw(uint32_t addr, uint32_t val) {
    g_guest_store_count++;
    if (g_psx_track_last_store) {
        g_guest_last_store_addr = addr;
        g_guest_last_store_val = val;
    }
    /* (pgxp) CPU stores carry their shadow through the PGXP_STORE hook;
     * DMA and host stores drop it below (pgxp_untracked_store). */
    /* IsC first, before any decode (cpu_store_isolated). */
    if (cpu_store_isolated()) { isc_store(addr, val, 4); return; }
    /* KSEG2 cache control — before physical translation. */
    if (addr == 0xFFFE0130u) { cache_ctrl = val; return; }
    /* KSEG2 guard — see psx_read_word_raw. */
    if (addr >= 0xC0000000u) { g_kseg2_ignored_writes++; return; }
    if (access_is_split(addr, 4u)) { write_split(addr, val, 4u); return; }

    uint32_t phys = psx_phys_addr_store(addr);
#if PSX_BOARD_EXTERNAL
    if (board_write(phys, 4u, val)) return;
#endif

    /* PSX-SPX kernelbios, "C(07h) - InstallExceptionHandlers()": the BIOS
     * copies the exception opcodes to both RAM 80..8F and 0..0F. Relocated
     * installation stores therefore use the ordinary RAM write path below. */

    /* BIOS helpers use RAM address zero as a tiny delay-loop scratch between
     * device-register polls. Treat these two dummy stores as non-visible; real
     * hardware / Beetle preserve Tomba 2's sector-63 card-management payload
     * when it passes buffer=0 to _card_write. */
#if !PSX_BOARD_EXTERNAL
    if (fntrace_is_game_started() && phys == 0u) {
        switch (g_debug_last_store_pc) {
        case 0xBFC04E90u:   /* ROM, runs in place */
        case 0xBFC04EF0u:
        case 0xBFC05164u:
        case 0xBFC0D634u:
        case 0x80012434u:
        case 0x800125ACu:
            return;
        default:
            break;
        }
        /* SCPH-1001 shell, which runs relocated at 0x80030000. */
        if (scph1001_relocated_store(0x80056EB4u, 0xBFC3EEB4u) ||
            scph1001_relocated_store(0x800585E4u, 0xBFC405E4u) ||
            scph1001_relocated_store(0x80058788u, 0xBFC40788u) ||
            scph1001_relocated_store(0x80059C50u, 0xBFC41C50u))
            return;
    }

#endif

    if (phys < RAM_SIZE) {
        /* Tomba 2 load-game card check: the BIOS card-manager cleanup helper
         * at kernel RAM 0x1C5C scans MARK events and re-arms any READY event
         * matching F0000011/{4,8000,100,200,2000}. In the recomp timing path it
         * can run after the card completion DeliverEvent but before the game's
         * TestEvent poll, consuming the public card event and leaving the UI
         * stuck at "Checking MEMORY CARD...". Let the real TestEvent consume
         * public MARK card events instead; keep this narrowly keyed to the
         * helper's status store and the EvCB layout.
         *
         * Ape Escape LOAD: this suppress is tip-only (post-483a0d4) and leaves
         * libcard parked after the 81 52 00 probe (A6C10 nested, B4E38=0, never
         * re-enables I_MASK bit7 / never TX 0x57). Opt out unless explicitly
         * enabled — Tomba can set PSX_TOMB_CARD_EVCB_PROTECT=1. */
        {
            static int s_tomb_evcb_protect = -1;
            if (s_tomb_evcb_protect < 0) {
                const char *e = getenv("PSX_TOMB_CARD_EVCB_PROTECT");
                s_tomb_evcb_protect = (e && e[0] == '1') ? 1 : 0;
            }
            if (!PSX_BOARD_EXTERNAL && s_tomb_evcb_protect &&
                fntrace_is_game_started() &&
                scph1001_relocated_store(0x00001CE4u, 0xBFC117E4u) &&  /* kernel */
                val == 0x2000u &&
                phys >= 4u && (phys + 8u) < RAM_SIZE &&
                read_ram_word(phys) == 0x4000u &&
                read_ram_word(phys - 4u) == 0xF0000011u &&
                read_ram_word(phys + 8u) == 0x2000u) {
                uint32_t spec = read_ram_word(phys + 4u);
                if (spec == 0x00000004u || spec == 0x00008000u ||
                    spec == 0x00000100u || spec == 0x00000200u ||
                    spec == 0x00002000u) {
                    return;
                }
            }
        }
        if (phys == D44_PHYS) d44_note(phys, read_ram_word(phys), val);
        debug_server_trace_write_check(phys, read_ram_word(phys), val, 4);
        parity_trace_note_write(phys, 4, effective_store_pc());
        card_data_writes_check(phys, val, 4);
        dirty_ram_mark_kernel_write(phys);
        text_guard_note_write(phys, val, 4);
        overlay_watch_note_write(phys, 4);
#ifdef PSX_COSIM
        { extern void cosim_note_ram_write(uint32_t,uint32_t); cosim_note_ram_write(phys, 4); }
#endif
        pgxp_untracked_store(phys, val, 4u);
        ram[phys]     = (uint8_t)(val);
        ram[phys + 1] = (uint8_t)(val >> 8);
        ram[phys + 2] = (uint8_t)(val >> 16);
        ram[phys + 3] = (uint8_t)(val >> 24);
        return;
    }
    {
        uint32_t off;
        if (mod_gpu_dma_memory_offset(phys, 4u, &off)) {
            pgxp_untracked_store(phys, val, 4u);
            memcpy(mod_gpu_dma_memory + off, &val, sizeof(val));
            return;
        }
    }
    /* Expansion 1: 0x1F000000..0x1F7FFFFF — ignore writes */
    {
        uint32_t off;
        if (mod_memory_offset(phys, 4u, &off)) {
            pgxp_untracked_store(phys, val, 4u);
            memcpy(mod_memory + off, &val, sizeof(val));
            return;
        }
    }
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) return;
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        uint32_t off = phys - 0x1F800000u;
        debug_server_trace_write_check(phys,
            (uint32_t)scratchpad[off]
          | ((uint32_t)scratchpad[off + 1] << 8)
          | ((uint32_t)scratchpad[off + 2] << 16)
          | ((uint32_t)scratchpad[off + 3] << 24),
            val, 4);
        pgxp_untracked_store(phys, val, 4u);
        scratchpad[off]     = (uint8_t)(val);
        scratchpad[off + 1] = (uint8_t)(val >> 8);
        scratchpad[off + 2] = (uint8_t)(val >> 16);
        scratchpad[off + 3] = (uint8_t)(val >> 24);
        return;
    }
    if (phys >= 0x1F801000u && phys <= 0x1F803FFFu) {
        mmio_write32(phys, val);
        return;
    }
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) {
        /* ROM: silently ignore writes */
        return;
    }
    unmapped_fatal(addr, phys, "WRITE");
}

static uint16_t psx_read_half_raw(uint32_t addr);
static uint16_t psx_read_half_guest(uint32_t addr);
/* Main-RAM read watch (debug): the flag is 0 in normal runs, so a guest
 * load pays one predictable branch. */
uint16_t psx_read_half(uint32_t addr) {
    if (!g_ram_read_watch_active) return psx_read_half_guest(addr);
    const uint32_t load_pc = ram_read_watch_take_pc();
    const uint16_t v = psx_read_half_guest(addr);
    ram_read_watch_note(addr, v, 2u, load_pc);
    return v;
}
uint16_t psx_host_read_half(uint32_t addr) {
    return psx_read_half_guest(addr);
}
/* Untraced halfword peek: see psx_peek_word_untraced. */
uint16_t psx_peek_half_untraced(uint32_t addr) {
    return psx_read_half_raw(addr);
}
static uint16_t psx_read_half_guest(uint32_t addr) {
    psx_memory_note_helper_width(addr, 0u, 2u);
    if (g_ls_mode == 2) return (uint16_t)ls_read_hook(addr, 2, 0u);
    if (g_ds_recording && g_dma_exec_depth == 0 && !psx_get_in_exception())
        ds_note_read(addr, 2);
    if (g_ls_mode != 1 || s_ls_op_active || g_ls_suppress_record || g_dma_exec_depth > 0) return psx_read_half_raw(addr);
    s_ls_op_active = 1;
    uint16_t v = psx_read_half_raw(addr);
    s_ls_op_active = 0;
    if (!psx_get_in_exception()) ls_read_hook(addr, 2, v);
    return v;
}
static uint16_t psx_read_half_raw(uint32_t addr) {
        /* KSEG2 guard — see psx_read_word_raw. */
    if (addr >= 0xC0000000u) { g_kseg2_ignored_reads++; return 0; }
    if (access_is_split(addr, 2u)) return (uint16_t)read_split(addr, 2u);
    uint32_t phys = psx_phys_addr(addr);
#if PSX_BOARD_EXTERNAL
    { uint32_t value; if (board_read(phys, 2u, &value)) return (uint16_t)value; }
#endif

    if (phys < RAM_SIZE) {
        return (uint16_t)ram[phys] | ((uint16_t)ram[phys + 1] << 8);
    }
    {
        uint32_t off;
        if (mod_gpu_dma_memory_offset(phys, 2u, &off))
            return (uint16_t)mod_gpu_dma_memory[off] |
                   ((uint16_t)mod_gpu_dma_memory[off + 1u] << 8);
    }
    {
        uint32_t off;
        if (mod_memory_offset(phys, 2u, &off))
            return (uint16_t)mod_memory[off] |
                   ((uint16_t)mod_memory[off + 1u] << 8);
    }
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) return 0xFFFFu;
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        uint32_t off = phys - 0x1F800000u;
        return (uint16_t)scratchpad[off] | ((uint16_t)scratchpad[off + 1] << 8);
    }
    if (phys >= 0x1F801000u && phys <= 0x1F803FFFu) {
        return mmio_read16(phys);
    }
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) {
        uint32_t off = phys - 0x1FC00000u;
        return (uint16_t)bios_rom[off] | ((uint16_t)bios_rom[off + 1] << 8);
    }
    unmapped_fatal(addr, phys, "READ");
    return 0;
}

static void psx_write_half_raw(uint32_t addr, uint16_t val);
void psx_write_half(uint32_t addr, uint16_t val) {
    psx_memory_note_helper_width(addr, 1u, 2u);
    extern void (*g_overlay_flush_pending_cycles)(void);
    if (g_overlay_flush_pending_cycles) g_overlay_flush_pending_cycles();
    if (g_psx_render_pass_active) { render_pass_store(addr, val, 2); return; }
    if (g_ls_mode == 2) { ls_write_hook(addr, 2, val); return; }
    if (g_ds_recording) {
        if (g_dma_exec_depth > 0) ds_note_dma_write();
        else if (!psx_get_in_exception()) ds_note_write(addr, 2);
    }
    if (g_ls_mode != 1 || s_ls_op_active || g_ls_suppress_record || g_dma_exec_depth > 0) { psx_write_half_raw(addr, val); return; }
    if (!psx_get_in_exception()) ls_write_hook(addr, 2, val);
    s_ls_op_active = 1;
    psx_write_half_raw(addr, val);
    s_ls_op_active = 0;
}
static void psx_write_half_raw(uint32_t addr, uint16_t val) {
    g_guest_store_count++;
    if (g_psx_track_last_store) g_guest_last_store_addr = 0xFFFFFFFFu;
    if (cpu_store_isolated()) { isc_store(addr, val, 2); return; }

        /* KSEG2 guard — see psx_read_word_raw. */
    if (addr >= 0xC0000000u) { g_kseg2_ignored_writes++; return; }
    if (access_is_split(addr, 2u)) { write_split(addr, val, 2u); return; }
    uint32_t phys = psx_phys_addr_store(addr);
#if PSX_BOARD_EXTERNAL
    if (board_write(phys, 2u, val)) return;
#endif

    if (phys < RAM_SIZE) {
        debug_server_trace_write_check(phys, (uint32_t)read_ram_half(phys), (uint32_t)val, 2);
        parity_trace_note_write(phys, 2, effective_store_pc());
        card_data_writes_check(phys, (uint32_t)val, 2);
        dirty_ram_mark_kernel_write(phys);
        text_guard_note_write(phys, (uint32_t)val, 2);
        overlay_watch_note_write(phys, 2);
#ifdef PSX_COSIM
        { extern void cosim_note_ram_write(uint32_t,uint32_t); cosim_note_ram_write(phys, 2); }
#endif
        pgxp_untracked_store(phys, val, 2u);
        ram[phys]     = (uint8_t)(val);
        ram[phys + 1] = (uint8_t)(val >> 8);
        return;
    }
    {
        uint32_t off;
        if (mod_gpu_dma_memory_offset(phys, 2u, &off)) {
            pgxp_untracked_store(phys, val, 2u);
            mod_gpu_dma_memory[off] = (uint8_t)val;
            mod_gpu_dma_memory[off + 1u] = (uint8_t)(val >> 8);
            return;
        }
    }
    {
        uint32_t off;
        if (mod_memory_offset(phys, 2u, &off)) {
            pgxp_untracked_store(phys, val, 2u);
            mod_memory[off] = (uint8_t)val;
            mod_memory[off + 1u] = (uint8_t)(val >> 8);
            return;
        }
    }
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) return;
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        uint32_t off = phys - 0x1F800000u;
        debug_server_trace_write_check(phys,
            (uint32_t)scratchpad[off] | ((uint32_t)scratchpad[off + 1] << 8),
            (uint32_t)val, 2);
        pgxp_untracked_store(phys, val, 2u);
        scratchpad[off]     = (uint8_t)(val);
        scratchpad[off + 1] = (uint8_t)(val >> 8);
        return;
    }
    if (phys >= 0x1F801000u && phys <= 0x1F803FFFu) {
        mmio_write16(phys, val);
        return;
    }
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) {
        return; /* ROM: ignore */
    }
    unmapped_fatal(addr, phys, "WRITE");
}

static uint8_t psx_read_byte_raw(uint32_t addr);
static uint8_t psx_read_byte_guest(uint32_t addr);
/* Main-RAM read watch (debug): the flag is 0 in normal runs, so a guest
 * load pays one predictable branch. */
uint8_t psx_read_byte(uint32_t addr) {
    if (!g_ram_read_watch_active) return psx_read_byte_guest(addr);
    const uint32_t load_pc = ram_read_watch_take_pc();
    const uint8_t v = psx_read_byte_guest(addr);
    ram_read_watch_note(addr, v, 1u, load_pc);
    return v;
}
uint8_t psx_host_read_byte(uint32_t addr) {
    return psx_read_byte_guest(addr);
}
/* Untraced byte peek: see psx_peek_word_untraced. */
uint8_t psx_peek_byte_untraced(uint32_t addr) {
    return psx_read_byte_raw(addr);
}
static uint8_t psx_read_byte_guest(uint32_t addr) {
    psx_memory_note_helper_width(addr, 0u, 1u);
    if (g_ls_mode == 2) return (uint8_t)ls_read_hook(addr, 1, 0u);
    if (g_ds_recording && g_dma_exec_depth == 0 && !psx_get_in_exception())
        ds_note_read(addr, 1);
    if (g_ls_mode != 1 || s_ls_op_active || g_ls_suppress_record || g_dma_exec_depth > 0) return psx_read_byte_raw(addr);
    s_ls_op_active = 1;
    uint8_t v = psx_read_byte_raw(addr);
    s_ls_op_active = 0;
    if (!psx_get_in_exception()) ls_read_hook(addr, 1, v);
    return v;
}
static uint8_t psx_read_byte_raw(uint32_t addr) {
        /* KSEG2 guard — see psx_read_word_raw. */
    if (addr >= 0xC0000000u) { g_kseg2_ignored_reads++; return 0; }
    uint32_t phys = psx_phys_addr(addr);
#if PSX_BOARD_EXTERNAL
    { uint32_t value; if (board_read(phys, 1u, &value)) return (uint8_t)value; }
#endif

    if (phys < RAM_SIZE) {
        return ram[phys];
    }
    {
        uint32_t off;
        if (mod_gpu_dma_memory_offset(phys, 1u, &off))
            return mod_gpu_dma_memory[off];
    }
    {
        uint32_t off;
        if (mod_memory_offset(phys, 1u, &off)) return mod_memory[off];
    }
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) return 0xFFu;
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        return scratchpad[phys - 0x1F800000u];
    }
    if (phys >= 0x1F801000u && phys <= 0x1F803FFFu) {
        return mmio_read8(phys);
    }
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) {
        return bios_rom[phys - 0x1FC00000u];
    }
    unmapped_fatal(addr, phys, "READ");
    return 0;
}

/* ---- CPU guest-side data loads: faithful R3000A load-delay pipeline interlock ----
 * The R3000A has no usable D-cache (it is repurposed as the 1 KB scratchpad), so a
 * CPU data load from main DRAM stalls the pipeline. Beetle (cpu.cpp ReadMemory,
 * 364-451) models this as: a +2 "fudge" iff the predecessor committed no load, the
 * region wait (main RAM = +3, libretro.cpp:884), and a completion cost (+2 CPU /
 * +1 LWC2); the (region+completion) becomes a per-register LDAbsorb "give-back" that
 * following instructions consume instead of their own +1 base (pipeline write-back
 * overlap). The §1 base + GPR_DEPRES + DO_LDS that bracket this run in psx_cyc.h.
 *
 * These functions own the WHOLE per-instruction interlock for a CPU load (they call
 * psx_cyc_base/deps/lds), so the emitters/interp invoke them in place of the prior
 * cpu->read_* call and emit NO separate psx_cyc_step for the load. They return the
 * raw value via the UNCHARGED psx_read_* (cpu->read_* is now uncharged too — the
 * data-access cost is charged exactly once, here). Keyed on the runtime effective
 * physical address (KUSEG/KSEG0/KSEG1 alias the same DRAM).
 *
 * DMACycleSteal residual: Beetle adds the (dynamic) DMACycleSteal to EVERY read
 * (libretro.cpp:868-869). That is non-zero only while a DMA channel is actively
 * stealing the bus; modeling it needs the live steal count threaded out of the DMA
 * controller, and it can't be isolated by a static ruler. It remains an unmodeled
 * dynamic axis; the per-region device waits below are the static, validatable piece. */

/* Runtime-only production cycle charge for data-load timing.  Overlay DLLs
 * flush their local pending-cycle accumulator before entering these host
 * helpers, so this stays on the host side of that ABI boundary. */
#if defined(PSX_NO_DEBUG_TOOLS) && !defined(PSX_COSIM) && !STARVATION_RING_ENABLED
extern int g_event_step_conservative;
extern int g_ls_replay_active;
static inline void psx_load_charge_cycles(uint32_t cycles) {
    if (g_ls_replay_active || cycles == 0u) return;
    if (PSX_GCS_ACTIVE()) {
        psx_cpu_charge(cycles);
        return;
    }
    uint64_t next = psx_cycle_count + (uint64_t)cycles;
    if (!g_event_step_conservative && g_psx_cycle_fast_limit != 0u &&
        next >= psx_cycle_count && next <= g_psx_cycle_fast_limit) {
        psx_cycle_count = next;
        return;
    }
    psx_advance_cycles(cycles);
}
#else
static inline void psx_load_charge_cycles(uint32_t cycles) {
    psx_cpu_charge(cycles);
}
#endif

/* Beetle MemRW device-region READ wait (libretro.cpp:859-1131), the device-dependent
 * part of a load's access cost (added to the timestamp before the +completion). `size`
 * is the access width in bytes (1/2/4) — the SPU and CDC waits are width-dependent.
 * Reads only; writes are posted (~free) in MemRW. phys is the masked physical address. */
static inline uint32_t psx_mmio_read_wait(uint32_t phys, uint32_t size) {
    /* Main RAM, mirrored across phys 0..0x7FFFFF (libretro.cpp:874 `A < 0x00800000`). */
    if (phys < 0x00800000u) return 3u;
    /* BIOS ROM (905) and Expansion 1 / PIO (1134): no extra device wait. */
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) return 0u;
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) return 0u;
    /* Hardware MMIO window 0x1F801000..0x1F802FFF (921). */
    if (phys >= 0x1F801000u && phys <= 0x1F802FFFu) {
        /* Bisect gate (PSX_MMIO_WAIT=0): disable the device-region read waits
         * (the 9ae534d feature) to test whether they move the MMX6 cutscene
         * ordering. Read once. */
        static int s_mw = -1;
        if (s_mw < 0) { const char* e = getenv("PSX_MMIO_WAIT"); s_mw = (e && e[0] == '0') ? 0 : 1; }
        if (!s_mw) return 0u;
        if (phys >= 0x1F801C00u && phys <= 0x1F801FFFu)            /* SPU (929) */
            return (size == 4u) ? 36u : 16u;
        if (phys >= 0x1F801800u && phys <= 0x1F80180Fu)            /* CDC (979) */
            return 6u * size;
        if (phys >= 0x1F801810u && phys <= 0x1F801817u) return 1u; /* GPU (994) */
        if (phys >= 0x1F801820u && phys <= 0x1F801827u) return 1u; /* MDEC (1007) */
        if (phys >= 0x1F801000u && phys <= 0x1F801023u) return 1u; /* SysControl (1020) */
        if (phys >= 0x1F801040u && phys <= 0x1F80104Fu) return 1u; /* FrontIO/pad (1043) */
        if (phys >= 0x1F801050u && phys <= 0x1F80105Fu) return 1u; /* SIO (1055) */
        if (phys >= 0x1F801070u && phys <= 0x1F801077u) return 1u; /* IRQ (1094) */
        if (phys >= 0x1F801080u && phys <= 0x1F8010FFu) return 1u; /* DMA (1106) */
        if (phys >= 0x1F801100u && phys <= 0x1F80113Fu) return 1u; /* Timers (1119) */
        return 0u;   /* unmatched MMIO: Beetle adds no device wait */
    }
    return 0u;       /* unknown / open-bus region */
}

/* Beetle ReadMemory data-access timing (cpu.cpp:369-448), after §1/deps/DO_LDS.
 * compl_cost = 2 (CPU load) / 1 (LWC2); arm_rt = GPR to arm as pending load, or
 * 0x20 = none (LWC2, dest is a GTE reg). size = access width in bytes (1/2/4). */
static inline void psx_cyc_readmem(CPUState* cpu, uint32_t phys, uint32_t size,
                                   uint32_t compl_cost, uint32_t arm_rt) {
    /* ReadMemory start (369-370): clear the current give-back slot. */
    cpu->read_absorb[cpu->read_absorb_which] = 0u;
    cpu->read_absorb_which = 0u;
    /* Scratchpad (the D-cache): no wait, no give-back (414-422). */
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        cpu->ld_absorb = 0u;
        cpu->ld_which_t = (uint8_t)arm_rt;
        return;
    }
    /* fudge (424): +2 iff the predecessor committed no load (read_fudge==0x20).
     * Combined with region+completion into one advance — deadline catch-up
     * replays exact event boundaries, so splitting the charge is only host cost. */
    uint32_t region = psx_mmio_read_wait(phys, size);  /* device-region wait */
    uint32_t cost = region + compl_cost;               /* LDAbsorb = region + completion */
    uint32_t fudge = (uint32_t)((cpu->read_fudge >> 4) & 2u);
    cpu->ld_absorb = cost;
    psx_cpu_charge(fudge + cost);   /* CPU charge: [timing] guest_cycle_scale */
    cpu->ld_which_t = (uint8_t)arm_rt;
    /* PROOF GATE (PSX_POLL_PROOF=N, default 0/off): a FLAT, non-absorbed extra N
     * cycles per main-RAM data read — replicates the historical "+6 cyc/main-RAM
     * read" fix (mmx6_memcard_invalid_rootcause) that lengthened MMX6's card
     * busy-poll so it outlasts the VBlank-paced async card op. Unlike the
     * region+completion above (which arms ld_absorb and gets given back in a
     * tight loop), this is pure added cost. If setting this makes the MMX6 save
     * load, the card regression is confirmed as poll-vs-op timing. TEMPORARY —
     * the faithful fix models the uncached data-read cost properly. */
    if (phys < 0x00800000u) {
        static int s_pp = -1;
        if (s_pp < 0) { const char* e = getenv("PSX_POLL_PROOF"); s_pp = (e && e[0]) ? atoi(e) : 0; }
        if (s_pp > 0) psx_load_charge_cycles((uint32_t)s_pp);
    }
}

/* Resolve PSX_LOAD_DELAY once (shared with inlined psx_cyc.h helpers). */
int psx_load_delay_enabled(void) {
    if (g_psx_load_delay < 0) {
        const char* e = getenv("PSX_LOAD_DELAY");
        g_psx_load_delay = (e && e[0] == '0') ? 0 : 1;
    }
    return g_psx_load_delay;
}

/* The interlock half of a load (§1+deps+(cancel)+DO_LDS+ReadMemory). Gated on
 * PSX_ENABLE_BLOCK_CYCLES so the Beetle-oracle build (cycles off) does a plain read. */
static inline void psx_cyc_load_timing(CPUState* cpu, uint32_t addr, uint32_t size,
                                       uint32_t rt, uint32_t reg_mask) {
#ifdef PSX_ENABLE_BLOCK_CYCLES
    /* Bisect gate (PSX_LOAD_DELAY=0): disable the R3000A load-delay interlock
     * timing (the d8c4a8e/fade560/d597797 feature) to test whether it moves the
     * MMX6 cutscene ordering. Read once; default on. */
    if (!psx_load_delay_enabled()) {
        (void)addr; (void)size; (void)rt; (void)reg_mask;
        return;
    }
    psx_cyc_base(cpu);
    psx_cyc_deps(cpu, reg_mask);
    if (cpu->ld_which_t == rt) cpu->ld_which_t = 0u;   /* cancel pending load to same dest */
    psx_cyc_lds(cpu);
    psx_cyc_readmem(cpu, addr & 0x1FFFFFFFu, size, 2u, rt);
#else
    (void)cpu; (void)addr; (void)size; (void)rt; (void)reg_mask;
#endif
}

/* Production value-read fast path for the overwhelmingly common main-RAM
 * load. Timing has already run before this helper is consulted, so a device
 * deadline (and any DMA it services) remains ordered before the value read.
 *
 * Keep this host-local: generated overlay DLLs flush their pending cycles
 * before entering psx_cyc_load_* and must not depend on runtime globals. Every
 * mode with observable read-side instrumentation falls back to psx_read_*.
 * The physical-range test is done before the 2 MiB mirror fold so MMIO, BIOS,
 * scratchpad, KSEG2/cache-control and open-bus behavior remain canonical. */
#if defined(PSX_NO_DEBUG_TOOLS) && !defined(PSX_COSIM)
static inline int psx_cyc_main_ram_fast_addr(uint32_t addr, uint32_t width,
                                             uint32_t *phys_out) {
    if (g_ls_mode != 0 || g_ls_replay_active || g_ds_recording ||
        g_ram_read_watch_active ||
        g_dma_exec_depth > 0 || addr >= 0xC0000000u)
        return 0;
    uint32_t phys = addr & 0x1FFFFFFFu;
    if (phys >= 0x00800000u) return 0;
    {
        /* One live-mask load (psx_memory.h); size = mask + 1. */
        const uint32_t mask = g_psx_ram_mask;
        phys &= mask;
        /* Aligned guest loads cannot cross this boundary, but fail closed for
         * a malformed/unaligned caller instead of introducing a host OOB read. */
        if (phys > mask + 1u - width) return 0;
    }
    *phys_out = phys;
    return 1;
}
#endif

/* The load timing below can reach a device deadline and run its event, a DMA
 * included, before the value read. Any RAM read made there must not take the
 * PC this load published for ramread (debug_server.c), and must not be given
 * it: park the PC across the timing and publish it again for the read. */
#ifndef PSX_NO_DEBUG_TOOLS
#define PSX_LOAD_PC_PARK()   const uint32_t parked_load_pc = g_debug_last_load_pc; \
                             g_debug_last_load_pc = 0u
#define PSX_LOAD_PC_RESUME() g_debug_last_load_pc = parked_load_pc
#else
#define PSX_LOAD_PC_PARK()   ((void)0)
#define PSX_LOAD_PC_RESUME() ((void)0)
#endif

/* Slow paths for the inlined helpers in psx_cyc.h (MMIO / lockstep / shards). */
uint32_t psx_cyc_load_word_slow(CPUState* cpu, uint32_t addr, uint32_t rt, uint32_t reg_mask) {
    PSX_LOAD_PC_PARK();
    psx_cyc_load_timing(cpu, addr, 4u, rt, reg_mask);
    PSX_LOAD_PC_RESUME();
    return psx_read_word(addr);
}
uint16_t psx_cyc_load_half_slow(CPUState* cpu, uint32_t addr, uint32_t rt, uint32_t reg_mask) {
    PSX_LOAD_PC_PARK();
    psx_cyc_load_timing(cpu, addr, 2u, rt, reg_mask);
    PSX_LOAD_PC_RESUME();
    return psx_read_half(addr);
}
void psx_cyc_load_word_timing_only(CPUState* cpu, uint32_t addr,
                                   uint32_t rt, uint32_t reg_mask) {
    psx_cyc_load_timing(cpu, addr, 4u, rt, reg_mask);
}
uint8_t psx_cyc_load_byte(CPUState* cpu, uint32_t addr, uint32_t rt, uint32_t reg_mask) {
    PSX_LOAD_PC_PARK();
    psx_cyc_load_timing(cpu, addr, 1u, rt, reg_mask);
    PSX_LOAD_PC_RESUME();
#if defined(PSX_NO_DEBUG_TOOLS) && !defined(PSX_COSIM)
    uint32_t phys;
    if (psx_cyc_main_ram_fast_addr(addr, 1u, &phys)) {
        PSX_HR_RUNTIME_FAST_LOAD(0);
        return ram[phys];
    }
#endif
    return psx_read_byte(addr);
}

/* LWC2 (GTE load): §1/DO_LDS done by psx_cyc_step(cpu,0); the GTE deadline stall by
 * psx_gte_stall — both emitted before this call. 32-bit access, completion +1, no
 * LDWhich arm. */
uint32_t psx_cyc_lwc2_read(CPUState* cpu, uint32_t addr) {
#ifdef PSX_ENABLE_BLOCK_CYCLES
    PSX_LOAD_PC_PARK();
    psx_cyc_readmem(cpu, addr & 0x1FFFFFFFu, 4u, 1u, 0x20u);
    PSX_LOAD_PC_RESUME();
#else
    (void)cpu;
#endif
#if defined(PSX_NO_DEBUG_TOOLS) && !defined(PSX_COSIM)
    uint32_t phys;
    if (psx_cyc_main_ram_fast_addr(addr, 4u, &phys)) {
        PSX_HR_RUNTIME_FAST_LOAD(2);
        return (uint32_t)ram[phys]
             | ((uint32_t)ram[phys + 1] << 8)
             | ((uint32_t)ram[phys + 2] << 16)
             | ((uint32_t)ram[phys + 3] << 24);
    }
#endif
    return psx_read_word(addr);
}

/* Deprecated uncharged passthroughs (the +4 flat wait-state model is gone; load
 * timing now lives in psx_cyc_load_*). Kept so any stray reference stays valid. */
uint32_t psx_guest_read_word(uint32_t addr) { return psx_read_word(addr); }
uint16_t psx_guest_read_half(uint32_t addr) { return psx_read_half(addr); }
uint8_t  psx_guest_read_byte(uint32_t addr) { return psx_read_byte(addr); }

static void psx_write_byte_raw(uint32_t addr, uint8_t val);
void psx_write_byte(uint32_t addr, uint8_t val) {
    psx_memory_note_helper_width(addr, 1u, 1u);
    extern void (*g_overlay_flush_pending_cycles)(void);
    if (g_overlay_flush_pending_cycles) g_overlay_flush_pending_cycles();
    if (g_psx_render_pass_active) { render_pass_store(addr, val, 1); return; }
    if (g_ls_mode == 2) { ls_write_hook(addr, 1, val); return; }
    if (g_ds_recording) {
        if (g_dma_exec_depth > 0) ds_note_dma_write();
        else if (!psx_get_in_exception()) ds_note_write(addr, 1);
    }
    if (g_ls_mode != 1 || s_ls_op_active || g_ls_suppress_record || g_dma_exec_depth > 0) { psx_write_byte_raw(addr, val); return; }
    if (!psx_get_in_exception()) ls_write_hook(addr, 1, val);
    s_ls_op_active = 1;
    psx_write_byte_raw(addr, val);
    s_ls_op_active = 0;
}

/* Host stores: the same paths as a guest store, but never cache-isolated
 * (cpu_store_isolated). */
void psx_host_write_word(uint32_t addr, uint32_t val) {
#if PSX_BOARD_EXTERNAL
    int image=psx_board_write_image(addr,val,4);
    if (image>0) return;
    if (image<0) {psx_fatal_halt("board_image_write_preparation_failed");return;}
#endif
    g_host_store_depth++;
    psx_write_word(addr, val);
    g_host_store_depth--;
}
void psx_host_write_half(uint32_t addr, uint16_t val) {
#if PSX_BOARD_EXTERNAL
    int image=psx_board_write_image(addr,val,2);
    if (image>0) return;
    if (image<0) {psx_fatal_halt("board_image_write_preparation_failed");return;}
#endif
    g_host_store_depth++;
    psx_write_half(addr, val);
    g_host_store_depth--;
}
void psx_host_write_byte(uint32_t addr, uint8_t val) {
#if PSX_BOARD_EXTERNAL
    int image=psx_board_write_image(addr,val,1);
    if (image>0) return;
    if (image<0) {psx_fatal_halt("board_image_write_preparation_failed");return;}
#endif
    g_host_store_depth++;
    psx_write_byte(addr, val);
    g_host_store_depth--;
}

static void psx_write_byte_raw(uint32_t addr, uint8_t val) {
    g_guest_store_count++;
    if (g_psx_track_last_store) g_guest_last_store_addr = 0xFFFFFFFFu;
    if (cpu_store_isolated()) { isc_store(addr, val, 1); return; }
    store_byte(addr, val);
}

static void store_byte(uint32_t addr, uint8_t val) {
        /* KSEG2 guard — see psx_read_word_raw. */
    if (addr >= 0xC0000000u) { g_kseg2_ignored_writes++; return; }
    uint32_t phys = psx_phys_addr_store(addr);
#if PSX_BOARD_EXTERNAL
    if (board_write(phys, 1u, val)) return;
#endif

    if (phys < RAM_SIZE) {
        debug_server_trace_write_check(phys, (uint32_t)ram[phys], (uint32_t)val, 1);
        parity_trace_note_write(phys, 1, effective_store_pc());
        card_data_writes_check(phys, (uint32_t)val, 1);
        dirty_ram_mark_kernel_write(phys);
        text_guard_note_write(phys, (uint32_t)val, 1);
        overlay_watch_note_write(phys, 1);
#ifdef PSX_COSIM
        { extern void cosim_note_ram_write(uint32_t,uint32_t); cosim_note_ram_write(phys, 1); }
#endif
        pgxp_untracked_store(phys, val, 1u);
        ram[phys] = val;
        return;
    }
    {
        uint32_t off;
        if (mod_gpu_dma_memory_offset(phys, 1u, &off)) {
            pgxp_untracked_store(phys, val, 1u);
            mod_gpu_dma_memory[off] = val;
            return;
        }
    }
    {
        uint32_t off;
        if (mod_memory_offset(phys, 1u, &off)) {
            pgxp_untracked_store(phys, val, 1u);
            mod_memory[off] = val;
            return;
        }
    }
    if (phys >= 0x1F000000u && phys <= 0x1F7FFFFFu) return;
    if (phys >= 0x1F800000u && phys <= 0x1F8003FFu) {
        debug_server_trace_write_check(phys, (uint32_t)scratchpad[phys - 0x1F800000u],
                                       (uint32_t)val, 1);
        pgxp_untracked_store(phys, val, 1u);
        scratchpad[phys - 0x1F800000u] = val;
        return;
    }
    if (phys >= 0x1F801000u && phys <= 0x1F803FFFu) {
        mmio_write8(phys, val);
        return;
    }
    if (phys >= 0x1FC00000u && phys <= 0x1FC7FFFFu) {
        return; /* ROM: ignore */
    }
    unmapped_fatal(addr, phys, "WRITE");
}

/* Overlay ABI v37: pointers remain live across observer registration, restore,
 * RAM geometry and private-bus scopes. Module format is not an observer. */
const PSXDirectMemoryView *psx_direct_memory_host_view(void) {
    static const PSXDirectMemoryView view={
        sizeof(PSXDirectMemoryView),
#if defined(PSX_NATIVE_CPU_SPANS) && PSX_NATIVE_CPU_SPANS
        1,
#else
        0,
#endif
#if defined(PSX_DIRECT_GUEST_MEMORY) && PSX_DIRECT_GUEST_MEMORY
        1,
#else
        0,
#endif
#if defined(PSX_DIRECT_GUEST_MEMORY) && PSX_DIRECT_GUEST_MEMORY
        1,
#else
        0,
#endif
        &g_psx_ram,
        &g_psx_scratchpad,
        &g_psx_ram_mask,
        &g_psx_text_write_lo,
        &g_psx_text_write_hi,
        &g_psx_memory_sr_ptr,
        &g_parity_trace_armed,
        &g_card_data_write_armed,
        &g_host_store_depth,
        &g_dma_exec_depth,
        &g_psx_render_pass_active,
        &g_ls_mode,
        &g_ls_replay_active,
        &g_ds_recording,
        &g_ram_read_watch_active,
        &g_guest_store_count,
        &g_psx_track_last_store,
        &g_guest_last_store_addr,
        &g_guest_last_store_val,
        &g_psx_direct_memory_stats,
        g_psx_overlay_watch_bitmap,g_dirty_ram_exec_page_bitmap,
        &g_overlay_flush_pending_cycles,
#if defined(PSX_DISABLE_HEADROOM_COUNTERS) && PSX_DISABLE_HEADROOM_COUNTERS
        NULL,
#else
        &g_psx_memory_width_stats,
#endif
#if (defined(PSX_PGXP_OPERATIONS) && PSX_PGXP_OPERATIONS) || \
    (defined(PSX_PGXP_DEMAND_REGIONS) && PSX_PGXP_DEMAND_REGIONS)
        psx_direct_precision_write,
#else
        debug_server_trace_write_check,
#endif
        &g_debug_last_load_pc,
    };
    return &view;
}
