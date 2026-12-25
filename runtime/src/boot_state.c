#include "boot_state.h"
#include "execution_profile.h"
#include "fntrace.h"
#include "mod_memory.h"
#include "mod_snapshot.h"
#include "overlay_api.h"   /* PSX_OVERLAY_CODEGEN_HASH / _ABI_TAG / _CODEGEN_VER */

/* Build-selected HLE may use private execution boundaries. Zero preserves
 * the existing snapshot key for titles that do not select an implementation. */
#ifndef PSX_SAVESTATE_IMPL_TAG
#define PSX_SAVESTATE_IMPL_TAG 0u
#endif
#define BOOT_STATE_IMPLEMENTATION_KEY ((uint32_t)PSX_OVERLAY_CODEGEN_VER ^ (uint32_t)PSX_SAVESTATE_IMPL_TAG)
#include "dirty_ram_interp.h"
#include "gpu.h"           /* gpu_get_vram — CPU-auth mirror under dual-raster   */
#include "gpu_render.h"    /* gr_vram_transfer_in / gr_vram_transfer_out          */
#include "gpu_vram_dirty.h"
#include "cpu_state.h"     /* gte_canonicalize_cpu_state after CPU wire restore   */
#include "interrupts.h"
#include "psx_cycles.h"
#include "psx_icache.h"    /* g_psx_icache_tv — fetch-cost tags in BS_SEC_ICACHE */
#include "psx_memory.h"
#include "psx_scheduler.h" /* switch-back TCB in BS_SEC_SCHED */
#include "pst_wire.h"
#include "boot_state_profile_override.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#ifndef PSX_NATIVE_CAPTURE_JOBS
#define PSX_NATIVE_CAPTURE_JOBS 0
#endif
#if defined(_WIN32)
#  include <windows.h>
#else
#  include <time.h>
#endif

/* boot_state_write_file_atomic(). Included here
 * rather than built as its own source so every target that compiles or
 * includes boot_state.c gets them without another source in its list. */
#include "boot_state_replace.inc"

static double boot_state_mono_ms(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1.0e6;
#endif
}

/* Compress payloads at/above this size (RAM/VRAM/SPU/dirty dominate I/O). */
#define BOOT_STATE_ZLIB_MIN 256u

#define SPAD_SIZE  (1024u)
#define VRAM_W     1024
#define VRAM_H     PSX_GPU_VRAM_HEIGHT
#define VRAM_SIZE  ((uint32_t)(VRAM_W * VRAM_H * 2))  /* 1 MB, 16bpp */

/* ---- core accessors (existing runtime modules) ---- */
extern uint8_t*  memory_get_ram_ptr(void);
extern uint32_t  memory_get_ram_bytes(void);
extern uint8_t*  memory_get_scratchpad_ptr(void);
extern uint32_t  i_stat;
extern uint32_t  i_mask;
extern uint64_t  psx_cycle_count;
extern void timers_get_snapshot(uint16_t counter[3], uint32_t mode[3],
                                uint16_t target[3], int32_t irq_line[3],
                                uint32_t frac[3]);
extern void timers_set_snapshot(const uint16_t counter[3], const uint32_t mode[3],
                                const uint16_t target[3], const int32_t irq_line[3],
                                const uint32_t frac[3]);

/* ---- per-subsystem complete-state accessors (defined in each module) ---- */
extern uint32_t gpu_snapshot_bytes(void);
extern void     gpu_snapshot_write(uint8_t* p);
extern int      gpu_snapshot_read(const uint8_t* p, uint32_t len);
extern uint32_t spu_snapshot_bytes(void);
extern void     spu_snapshot_write(uint8_t* p);
extern int      spu_snapshot_read(const uint8_t* p, uint32_t len);
extern int      spu_snapshot_len_ok(uint32_t len);
extern uint8_t* spu_get_ram_ptr(void);
extern uint32_t spu_get_ram_bytes(void);
extern uint32_t cdrom_snapshot_bytes(void);
extern int      cdrom_snapshot_validate(const uint8_t* p, uint32_t len);
extern void     cdrom_snapshot_write(uint8_t* p);
extern int      cdrom_snapshot_read(const uint8_t* p, uint32_t len);
extern uint32_t dma_snapshot_bytes(void);
extern void     dma_snapshot_write(uint8_t* p);
extern int      dma_snapshot_read(const uint8_t* p, uint32_t len);
extern uint32_t sio_snapshot_bytes(void);
extern void     sio_snapshot_write(uint8_t* p);
extern int      sio_snapshot_read(const uint8_t* p, uint32_t len);
extern uint32_t mdec_snapshot_bytes(void);
extern void     mdec_snapshot_write(uint8_t* p);
extern int      mdec_snapshot_read(const uint8_t* p, uint32_t len);
/* Non-mutating pre-checks for the readers whose acceptance is not just an
 * exact length (the two-pass load below). */
extern int      sio_snapshot_validate(const uint8_t* p, uint32_t len);
extern int      mdec_snapshot_validate(const uint8_t* p, uint32_t len);

/* Header compatibility cookie (h.reserved): enhancement-memory layout, live
 * RAM geometry, execution implementation and enabled host-provider schemas.
 * Reject incompatible snapshots before any section changes the live machine. */
#define BOOT_STATE_RAM_8MB_COOKIE 0x384D4252u  /* "RBM8" */
static uint32_t boot_state_ram_cookie(void) {
    return psx_ram_8mb_active() ? BOOT_STATE_RAM_8MB_COOKIE : 0u;
}
static uint32_t boot_state_layout_cookie(void) {
    return psx_mod_memory_layout_cookie() ^ boot_state_ram_cookie() ^ PSX_EXECUTION_COOKIE ^
           psx_mod_snapshot_layout_cookie();
}
/* PSX_X_STATE_ALLOW_PROFILE_MISMATCH (dev-only, OFF by default): see
 * boot_state_profile_override.h. Returns 1 and logs when a cookie mismatch is
 * accepted as an execution-profile-only difference. */
__attribute__((constructor)) static void boot_state_profile_override_announce(void) {
    const char *env = getenv(PSX_STATE_PROFILE_OVERRIDE_ENV);
    const int mode = psx_state_profile_override_mode(env);
    fprintf(stderr, "[state] %s %s%s%s\n", PSX_STATE_PROFILE_OVERRIDE_ENV,
            mode ? "ON" : "OFF", mode == 2 ? " cookies=" : (mode ? " (any saved profile)" : ""),
            mode == 2 ? env : "");
}
static int boot_state_profile_override_accepts(uint32_t reserved) {
    const char *env = getenv(PSX_STATE_PROFILE_OVERRIDE_ENV);
    if (!psx_state_profile_override_mode(env)) return 0;
    const uint32_t saved = reserved ^ psx_mod_memory_layout_cookie() ^ boot_state_ram_cookie() ^
                           psx_mod_snapshot_layout_cookie();
    if (saved == PSX_EXECUTION_COOKIE) return 0; /* not a profile-only mismatch */
    if (!psx_state_profile_override_allows(env, saved)) {
        fprintf(stderr, "[state] profile override: saved=%08x not in %s=%s (now=%08x)\n",
                (unsigned)saved, PSX_STATE_PROFILE_OVERRIDE_ENV, env, (unsigned)PSX_EXECUTION_COOKIE);
        return 0;
    }
    fprintf(stderr, "[state] LOADED WITH PROFILE MISMATCH saved=%08x now=%08x (%s)\n",
            (unsigned)saved, (unsigned)PSX_EXECUTION_COOKIE, PSX_EXECUTION_ID);
    fflush(stderr);
    return 1;
}

/* CPU regs wire: 32+3+32+32+32 LE u32 = 131 * 4 = 524 bytes (no padding). */
#define CPU_REGS_WIRE_BYTES (524u)
/* Timer wire: 3*u16 + 3*u32 + 3*u16 + 3*i32 + 3*u32 = 48 bytes (no pad holes). */
#define TIMER_REGS_WIRE_BYTES (48u)
/* CPU stall wire: 2*u32 + 33 + 3*u8 + u32 = 48 bytes. */
#define BS_CPUTIM_BYTES (48u)
/* Set by a BS_SEC_CPUTIM load; psx_cycles_resync_after_restore consumes it. */
int g_boot_state_cpu_timing_restored;

/* ---- execution pipeline and optional debug resume sections ----
 * CPU_EXEC is required in every current snapshot: its pending load and old
 * successor operand are guest state even outside debug/TAS checkpoints.
 * Three additional sections retain debug checkpoint scheduler, IRQ timing
 * and memory-control state; these remain gated by the existing TAS feature. */
#define BS_CPU_EXEC_BYTES   36u
#define BS_SCHED_BYTES      16u
#define BS_IRQ_TIMING_BYTES 64u
#define BS_MEMCTRL_BYTES    (PSX_MEMORY_CONTROL_WORDS * 4u)
#define BS_RESUME_SECTIONS  3u
#define BS_BUILD_VERSION    1u
#define BS_BUILD_WORDS      8u

int boot_state_resume_sections_enabled(void) {
#ifdef PSX_NO_DEBUG_TOOLS
    return 0;
#else
    const char *at = getenv("PSX_TAS_SAVE_STATE_AT");
    const char *path = getenv("PSX_TAS_SAVE_STATE_PATH");
    return (at && at[0]) || (path && path[0]);
#endif
}

static int resume_cpu_exec_parse(const uint8_t *p, uint32_t len, DirtyRamLoadDelay *d) {
    PstR r;
    uint32_t v[9];
    if (len != BS_CPU_EXEC_BYTES) return 0;
    pst_r_init(&r, p, len);
    for (unsigned i = 0; i < 9u; i++)
        if (!pst_r_u32(&r, &v[i])) return 0;
    /* The old operand and successor PC are guest pipeline state. The other
     * three prefix words stay reserved; host cookie epochs are not saved. */
    if (v[2] | v[3] | v[4]) return 0;
    if (v[5] > 31u || v[7] > 1u || v[8] > 1u) return 0;
    if (v[8] && (v[5] == 0u || (v[1] & 3u))) return 0;
    memset(d, 0, sizeof *d);
    d->old = v[0];
    d->next = v[1];
    d->rt = v[5];
    d->val = v[6];
    d->age = v[7];
    d->armed = (int)v[8];
    return 1;
}

/* tcb is 0 or a TCB in the kernel table named by RAM words 0x110 (base)
 * and 0x114 (size), entries 0xC0 bytes apart. ram is the state's RAM. */
static int resume_sched_parse(const uint8_t *p, uint32_t len, const uint8_t *ram,
                              uint32_t *tcb) {
    PstR r;
    uint32_t reserved[3], base = 0, size = 0;
    if (len != BS_SCHED_BYTES) return 0;
    pst_r_init(&r, p, len);
    if (!pst_r_u32(&r, tcb) || !pst_r_u32(&r, &reserved[0]) ||
        !pst_r_u32(&r, &reserved[1]) || !pst_r_u32(&r, &reserved[2]))
        return 0;
    if (reserved[0] | reserved[1] | reserved[2]) return 0;
    if (!*tcb) return 1;
    if (!ram) return 0;
    pst_r_init(&r, ram + 0x110u, 8u);
    if (!pst_r_u32(&r, &base) || !pst_r_u32(&r, &size)) return 0;
    return base && size && *tcb - base < size && (*tcb - base) % 0xC0u == 0u;
}

/* IRQ_TIMING wire, little-endian, 64 bytes:
 *   u32 reserved[5]          zero
 *   u32 sio_seq_seen
 *   u64 sio_progress_cycle
 *   u64 cooldown_until
 *   u32 reserved[3]          zero
 *   u32 defer_from, defer_target, defer_pending (0 or 1)                   */
static int resume_irq_timing_parse(const uint8_t *p, uint32_t len, PsxIrqResumeTiming *t) {
    PstR r;
    uint32_t zero[8];
    if (len != BS_IRQ_TIMING_BYTES) return 0;
    pst_r_init(&r, p, len);
    for (unsigned i = 0; i < 5u; i++)
        if (!pst_r_u32(&r, &zero[i])) return 0;
    if (!pst_r_u32(&r, &t->sio_seq_seen) || !pst_r_u64(&r, &t->sio_progress_cycle) ||
        !pst_r_u64(&r, &t->cooldown_until))
        return 0;
    for (unsigned i = 5u; i < 8u; i++)
        if (!pst_r_u32(&r, &zero[i])) return 0;
    if (!pst_r_u32(&r, &t->defer_from) || !pst_r_u32(&r, &t->defer_target) ||
        !pst_r_u32(&r, &t->defer_pending))
        return 0;
    for (unsigned i = 0; i < 8u; i++)
        if (zero[i]) return 0;
    return t->defer_pending <= 1u;
}

static int resume_memctrl_parse(const uint8_t *p, uint32_t len,
                                uint32_t words[PSX_MEMORY_CONTROL_WORDS]) {
    PstR r;
    if (len != BS_MEMCTRL_BYTES) return 0;
    pst_r_init(&r, p, len);
    for (unsigned i = 0; i < PSX_MEMORY_CONTROL_WORDS; i++)
        if (!pst_r_u32(&r, &words[i])) return 0;
    return 1;
}

/* ---- deferred capture state (armed before first boot, fired at handoff) ---- */
static char     s_capture_path[512];
static uint32_t s_capture_checksum;
static uint32_t s_capture_entry_pc;

/* §96: persistent VRAM mirror for raw ring snaps — patch dirty scanlines only. */
static uint16_t s_vram_mirror[VRAM_W * VRAM_H];
static int      s_vram_mirror_valid;
static uint32_t s_last_vram_dirty_rows;
static int      s_last_vram_incremental;

uint32_t boot_state_last_vram_dirty_rows(void)
{
    return s_last_vram_dirty_rows;
}

int boot_state_last_vram_incremental(void)
{
    return s_last_vram_incremental;
}

void boot_state_vram_mirror_reset(void)
{
    s_vram_mirror_valid = 0;
    s_last_vram_dirty_rows = VRAM_H;
    s_last_vram_incremental = 0;
}

/* Build s_vram_mirror from live CPU VRAM using dirty rows when possible.
 * Always emits a full 1 MiB BS_SEC_VRAM (loads stay independent).
 * Only used while gpu_vram_dirty_tracking() (rollback netplay). */
static int sync_vram_mirror_for_save(void)
{
    const uint16_t *live = gpu_get_vram();
    uint32_t dirty_n;
    uint32_t y;

    if (!gpu_vram_dirty_tracking()) {
        /* Should not be called offline — full refresh fallback. */
        if (live)
            memcpy(s_vram_mirror, live, VRAM_SIZE);
        else
            gr_vram_transfer_out(0, 0, VRAM_W, VRAM_H, s_vram_mirror);
        s_vram_mirror_valid = 1;
        s_last_vram_dirty_rows = VRAM_H;
        s_last_vram_incremental = 0;
        return 1;
    }

    dirty_n = gpu_vram_dirty_row_count();
    s_last_vram_dirty_rows = dirty_n;

    if (!live) {
        gr_vram_transfer_out(0, 0, VRAM_W, VRAM_H, s_vram_mirror);
        s_vram_mirror_valid = 1;
        s_last_vram_dirty_rows = VRAM_H;
        s_last_vram_incremental = 0;
        gpu_vram_dirty_clear();
        return 1;
    }

    if (!s_vram_mirror_valid || dirty_n >= VRAM_H) {
        memcpy(s_vram_mirror, live, VRAM_SIZE);
        s_vram_mirror_valid = 1;
        s_last_vram_incremental = 0;
    } else if (dirty_n == 0u) {
        /* Mirror already matches live. */
        s_last_vram_incremental = 1;
    } else {
        const uint64_t *mask = gpu_vram_dirty_mask();
        for (y = 0; y < VRAM_H; y++) {
            if (mask[y >> 6] & ((uint64_t)1u << (y & 63u))) {
                memcpy(s_vram_mirror + (size_t)y * VRAM_W,
                       live + (size_t)y * VRAM_W,
                       (size_t)VRAM_W * sizeof(uint16_t));
            }
        }
        s_last_vram_incremental = 1;
    }

    if (gpu_vram_dirty_verify_enabled()) {
        uint16_t *full = (uint16_t *)malloc(VRAM_SIZE);
        if (full) {
            gr_vram_transfer_out(0, 0, VRAM_W, VRAM_H, full);
            if (memcmp(full, s_vram_mirror, VRAM_SIZE) != 0) {
                fprintf(stderr,
                        "psxrecomp: VRAM dirty VERIFY FAIL dirty_rows=%u "
                        "incr=%d — forcing full mirror\n",
                        (unsigned)dirty_n, s_last_vram_incremental);
                fflush(stderr);
                memcpy(s_vram_mirror, full, VRAM_SIZE);
                s_last_vram_incremental = 0;
                s_last_vram_dirty_rows = VRAM_H;
            }
            free(full);
        }
    }

    gpu_vram_dirty_clear();
    return 1;
}

/* File or growable memory sink — both save paths share one serializer. */
typedef struct BsOut {
    RecompAtomicFile* f; /* non-NULL => stream to the shared file owner */
    uint8_t* data;    /* memory sink (owned by caller / save_buffer) */
    size_t   len;
    size_t   cap;
    int      no_zlib; /* 1 => always raw sections (netplay snap ring) */
} BsOut;

#if PSX_NATIVE_CAPTURE_JOBS
/* Raw captures retain one ring-owned allocation rather than reserving 12 MiB
 * and faulting a fresh allocation for every snapshot. Round growth modestly
 * for changing CD/audio/arena lengths; never shrink a reusable spare. */
static int bs_reserve(BsOut *o, size_t needed) {
    size_t cap;
    uint8_t *data;
    if (needed <= o->cap) return 1;
    cap = needed;
    if (cap <= SIZE_MAX - 65535u) cap = (cap + 65535u) & ~(size_t)65535u;
    data = (uint8_t *)realloc(o->data, cap);
    if (!data) return 0;
    o->data = data;
    o->cap = cap;
    return 1;
}

/* A pointer is exposed only after the complete header+payload is reserved.
 * Writers finish before any later section can grow the allocation. */
static uint8_t *bs_raw_payload(BsOut *o, uint32_t tag, size_t size) {
    uint8_t *data;
    PstW w;
    if (o->len > SIZE_MAX - 16u || size > SIZE_MAX - o->len - 16u ||
        !bs_reserve(o, o->len + 16u + size)) return NULL;
    data = o->data + o->len;
    pst_w_init(&w, data, 16u);
    if (!pst_w_u32(&w, tag) || !pst_w_u32(&w, 0) || !pst_w_u64(&w, size))
        return NULL;
    o->len += 16u + size;
    return data + 16u;
}

static int bs_raw_capture_reserve(BsOut *o, const CPUState *cpu,
                                  uint32_t host_bytes, int resume) {
    extern uint32_t spu_cd_snapshot_bytes(void);
    size_t total = BOOT_STATE_HEADER_WIRE_BYTES;
    uint32_t mod = psx_mod_memory_snapshot_bytes();
    uint64_t sizes[] = {
        CPU_REGS_WIRE_BYTES, memory_get_ram_bytes(), SPAD_SIZE,
        12u, TIMER_REGS_WIRE_BYTES, 8u, gpu_snapshot_bytes(), VRAM_SIZE,
        spu_snapshot_bytes(), spu_get_ram_bytes(), cdrom_snapshot_bytes(),
        dma_snapshot_bytes(), sio_snapshot_bytes(), mdec_snapshot_bytes(),
        1024u * 4u, (uint64_t)dirty_ram_get_bitmap_word_count() * 4u,
        4u, spu_cd_snapshot_bytes()
    };
    size_t i;
    for (i = 0; i < sizeof sizes / sizeof sizes[0]; ++i) {
        if (total > SIZE_MAX - 16u || sizes[i] > SIZE_MAX - total - 16u) return 0;
        total += 16u + (size_t)sizes[i];
    }
    if (mod) {
        if (total > SIZE_MAX - 16u || mod > SIZE_MAX - total - 16u) return 0;
        total += 16u + mod;
    }
    if (host_bytes) {
        if (total > SIZE_MAX - 16u || host_bytes > SIZE_MAX - total - 16u) return 0;
        total += 16u + host_bytes;
    }
    if (cpu) {
        if (total > SIZE_MAX - 16u - BS_CPUTIM_BYTES) return 0;
        total += 16u + BS_CPUTIM_BYTES;
    }
    if (psx_guest_cycle_scale_config() != 1u) {
        if (total > SIZE_MAX - 16u - PSX_GCS_SNAPSHOT_BYTES) return 0;
        total += 16u + PSX_GCS_SNAPSHOT_BYTES;
    }
    if (total > SIZE_MAX - 16u - BS_CPU_EXEC_BYTES) return 0;
    total += 16u + BS_CPU_EXEC_BYTES;
    if (resume) {
        const size_t bytes = 3u * 16u + BS_SCHED_BYTES +
                             BS_IRQ_TIMING_BYTES + BS_MEMCTRL_BYTES;
        if (total > SIZE_MAX - bytes) return 0;
        total += bytes;
    }
    return bs_reserve(o, total);
}
#endif

static int bs_write(BsOut* o, const void* p, size_t n) {
    if (!n) return 1;
    if (o->f)
        return recomp_atomic_file_write(o->f, p, n);
#if PSX_NATIVE_CAPTURE_JOBS
    if (o->no_zlib) {
        if (n > SIZE_MAX - o->len || !bs_reserve(o, o->len + n)) return 0;
    } else
#endif
    {
    if (o->len + n > o->cap) {
        size_t nc = o->cap ? o->cap * 2u : (256u * 1024u);
        uint8_t* nd;
        while (nc < o->len + n) {
            if (nc > (SIZE_MAX / 2u)) return 0;
            nc *= 2u;
        }
        nd = (uint8_t*)realloc(o->data, nc);
        if (!nd) return 0;
        o->data = nd;
        o->cap = nc;
    }
    }
    memcpy(o->data + o->len, p, n);
    o->len += n;
    return 1;
}

static int write_header_le(BsOut* o, const BootStateHeader* h) {
    uint8_t buf[BOOT_STATE_HEADER_WIRE_BYTES];
    PstW w;
    pst_w_init(&w, buf, sizeof buf);
    if (!pst_w_u32(&w, h->magic) ||
        !pst_w_u32(&w, h->version) ||
        !pst_w_u32(&w, h->bios_checksum) ||
        !pst_w_u32(&w, h->entry_pc) ||
        !pst_w_u32(&w, h->codegen_hash) ||
        !pst_w_i32(&w, h->abi_tag) ||
        !pst_w_u32(&w, h->codegen_ver) ||
        !pst_w_u32(&w, h->section_count) ||
        !pst_w_u32(&w, h->reserved) ||
        w.written != BOOT_STATE_HEADER_WIRE_BYTES)
        return 0;
    return bs_write(o, buf, sizeof buf);
}

static int write_section_raw(BsOut* o, uint32_t tag, uint32_t flags,
                             const void* data, uint64_t len) {
    uint8_t hdr[16];
    PstW w;
    pst_w_init(&w, hdr, sizeof hdr);
    if (!pst_w_u32(&w, tag) || !pst_w_u32(&w, flags) || !pst_w_u64(&w, len))
        return 0;
    if (!bs_write(o, hdr, sizeof hdr)) return 0;
    if (len && !bs_write(o, data, (size_t)len)) return 0;
    return 1;
}

/* Prefer zlib for large blobs (smaller disk + faster load on slow storage).
 * Falls back to raw if compressBound/compress fails.
 * o->no_zlib skips compress entirely (in-memory netplay ring). */
static int write_section(BsOut* o, uint32_t tag, const void* data, uint64_t len) {
    if (!data && len) return 0;
    if (!o->no_zlib && len >= BOOT_STATE_ZLIB_MIN && len <= 0xffffffffu) {
        uLong bound = compressBound((uLong)len);
        uint8_t* packed = (uint8_t*)malloc(4u + (size_t)bound);
        if (packed) {
            PstW lw;
            uLong dest_len = bound;
            pst_w_init(&lw, packed, 4);
            if (pst_w_u32(&lw, (uint32_t)len) &&
                compress2(packed + 4, &dest_len, (const Bytef*)data, (uLong)len,
                          Z_BEST_SPEED) == Z_OK) {
                uint64_t payload = 4u + (uint64_t)dest_len;
                int ok = write_section_raw(o, tag, BOOT_STATE_SEC_ZLIB,
                                           packed, payload);
                free(packed);
                return ok;
            }
            free(packed);
        }
    }
    return write_section_raw(o, tag, 0u, data, len);
}

static int write_module_section(BsOut* o, uint32_t tag,
                                uint32_t (*bytes)(void),
                                void (*write)(uint8_t*)) {
    uint32_t n = bytes();
#if PSX_NATIVE_CAPTURE_JOBS
    if (!o->f && o->no_zlib) {
        uint8_t *payload = bs_raw_payload(o, tag, n);
        if (!payload) return 0;
        write(payload);
        return 1;
    }
#endif
    uint8_t* buf = (uint8_t*)malloc(n ? n : 1);
    if (!buf) return 0;
    write(buf);
    int ok = write_section(o, tag, buf, n);
    free(buf);
    return ok;
}

static int write_cpu_section(BsOut* o, const CPUState* cpu) {
    uint8_t buf[CPU_REGS_WIRE_BYTES];
    PstW w;
    pst_w_init(&w, buf, sizeof buf);
    for (int i = 0; i < 32; i++)
        if (!pst_w_u32(&w, cpu->gpr[i])) return 0;
    if (!pst_w_u32(&w, cpu->pc) || !pst_w_u32(&w, cpu->hi) || !pst_w_u32(&w, cpu->lo))
        return 0;
    for (int i = 0; i < 32; i++)
        if (!pst_w_u32(&w, cpu->cop0[i])) return 0;
    for (int i = 0; i < 32; i++) {
        uint32_t v = cpu->gte_data[i];
        /* LZCR is derived from LZCS (what MFC2 31 returns, and what a load
         * recomputes). Serialize the derived value: the raw backing stays 0
         * until the first LZCS write, so a live save and a replayed save of
         * the same tick differed here although no guest could tell. */
        if (i == 31) {
            uint32_t bits = (cpu->gte_data[30] & 0x80000000u) ? ~cpu->gte_data[30]
                                                             : cpu->gte_data[30];
            v = 0;
            if (bits == 0) v = 32;
            else while (!(bits & 0x80000000u)) { bits <<= 1; ++v; }
        }
        if (!pst_w_u32(&w, v)) return 0;
    }
    for (int i = 0; i < 32; i++)
        if (!pst_w_u32(&w, cpu->gte_ctrl[i])) return 0;
    if (w.written != CPU_REGS_WIRE_BYTES) return 0;
    return write_section(o, BS_SEC_CPU, buf, CPU_REGS_WIRE_BYTES);
}

static int write_timer_section(BsOut* o) {
    uint16_t counter[3], target[3];
    uint32_t mode[3], frac[3];
    int32_t irq_line[3];
    uint8_t buf[TIMER_REGS_WIRE_BYTES];
    PstW w;
    timers_get_snapshot(counter, mode, target, irq_line, frac);
    pst_w_init(&w, buf, sizeof buf);
    for (int i = 0; i < 3; i++)
        if (!pst_w_u16(&w, counter[i])) return 0;
    for (int i = 0; i < 3; i++)
        if (!pst_w_u32(&w, mode[i])) return 0;
    for (int i = 0; i < 3; i++)
        if (!pst_w_u16(&w, target[i])) return 0;
    for (int i = 0; i < 3; i++)
        if (!pst_w_i32(&w, irq_line[i])) return 0;
    for (int i = 0; i < 3; i++)
        if (!pst_w_u32(&w, frac[i])) return 0;
    if (w.written != TIMER_REGS_WIRE_BYTES) return 0;
    return write_section(o, BS_SEC_TIMER, buf, TIMER_REGS_WIRE_BYTES);
}

/* ============================ SAVE ============================ */

static int write_resume_sections(BsOut *o, int debug_resume) {
    {
        uint8_t b[BS_CPU_EXEC_BYTES];
        DirtyRamLoadDelay d;
        PstW w;
        dirty_ram_ld_delay_save(&d);
        /* Retired pipeline scratch is not canonical guest state. */
        /* Equal integer words need no architectural delay. PGXP may retain
         * a local old/new lineage window, which must not change the digest. */
        if (!d.armed || d.old == d.val) memset(&d, 0, sizeof d);
        if (d.rt > 31u || d.age > 1u || (d.armed && (d.rt == 0u || (d.next & 3u))))
            return 0;
        pst_w_init(&w, b, sizeof b);
        if (!pst_w_u32(&w, d.old) || !pst_w_u32(&w, d.next)) return 0;
        for (unsigned i = 0; i < 3u; i++)
            if (!pst_w_u32(&w, 0u)) return 0;
        if (!pst_w_u32(&w, d.rt) || !pst_w_u32(&w, d.val) || !pst_w_u32(&w, d.age) ||
            !pst_w_u32(&w, d.armed ? 1u : 0u) || w.written != sizeof b ||
            !write_section(o, BS_SEC_CPU_EXEC, b, sizeof b))
            return 0;
    }
    if (!debug_resume) return 1;
    {
        uint8_t b[BS_SCHED_BYTES];
        PstW w;
        pst_w_init(&w, b, sizeof b);
        if (!pst_w_u32(&w, psx_scheduler_return_tcb()) || !pst_w_u32(&w, 0u) ||
            !pst_w_u32(&w, 0u) || !pst_w_u32(&w, 0u) || w.written != sizeof b ||
            !write_section(o, BS_SEC_SCHED, b, sizeof b))
            return 0;
    }
    {
        uint8_t b[BS_IRQ_TIMING_BYTES];
        PsxIrqResumeTiming t;
        PstW w;
        interrupts_resume_timing_get(&t);
        pst_w_init(&w, b, sizeof b);
        for (unsigned i = 0; i < 5u; i++)
            if (!pst_w_u32(&w, 0u)) return 0;
        if (!pst_w_u32(&w, t.sio_seq_seen) || !pst_w_u64(&w, t.sio_progress_cycle) ||
            !pst_w_u64(&w, t.cooldown_until))
            return 0;
        for (unsigned i = 0; i < 3u; i++)
            if (!pst_w_u32(&w, 0u)) return 0;
        if (!pst_w_u32(&w, t.defer_from) || !pst_w_u32(&w, t.defer_target) ||
            !pst_w_u32(&w, t.defer_pending ? 1u : 0u) || w.written != sizeof b ||
            !write_section(o, BS_SEC_IRQ_TIMING, b, sizeof b))
            return 0;
    }
    {
        uint8_t b[BS_MEMCTRL_BYTES];
        uint32_t words[PSX_MEMORY_CONTROL_WORDS];
        PstW w;
        memory_control_get(words);
        pst_w_init(&w, b, sizeof b);
        for (unsigned i = 0; i < PSX_MEMORY_CONTROL_WORDS; i++)
            if (!pst_w_u32(&w, words[i])) return 0;
        if (w.written != sizeof b || !write_section(o, BS_SEC_MEMCTRL, b, sizeof b))
            return 0;
    }
    return 1;
}

/* Classic full VRAM section (offline / zlib / tracking off). */
static int write_vram_section_full(BsOut *o)
{
#if PSX_NATIVE_CAPTURE_JOBS && defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    if (!o->f && o->no_zlib && (o->len & 1u) == 0u) {
        uint8_t *payload = bs_raw_payload(o, BS_SEC_VRAM, VRAM_SIZE);
        if (!payload) return 0;
        gr_vram_transfer_out(0, 0, VRAM_W, VRAM_H, (uint16_t *)payload);
        s_last_vram_dirty_rows = VRAM_H;
        s_last_vram_incremental = 0;
        return 1;
    }
#endif
    uint16_t *vbuf = (uint16_t *)malloc(VRAM_SIZE);
    int ok;
    if (!vbuf)
        return 0;
    gr_vram_transfer_out(0, 0, VRAM_W, VRAM_H, vbuf);
    s_last_vram_dirty_rows = VRAM_H;
    s_last_vram_incremental = 0;
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
    ok = write_section(o, BS_SEC_VRAM, vbuf, VRAM_SIZE);
#else
    {
        uint8_t *wire = (uint8_t *)malloc(VRAM_SIZE);
        if (!wire) {
            free(vbuf);
            return 0;
        }
        {
            PstW w;
            pst_w_init(&w, wire, VRAM_SIZE);
            ok = pst_w_pod(&w, vbuf, VRAM_SIZE, 2) &&
                 write_section(o, BS_SEC_VRAM, wire, VRAM_SIZE);
        }
        free(wire);
    }
#endif
    free(vbuf);
    return ok;
}

static uint32_t s_game_id;
void boot_state_set_game_id(uint32_t id) { s_game_id = id; }

static void boot_state_build_words(uint32_t out[BS_BUILD_WORDS]) {
    out[0] = BS_BUILD_VERSION;
    out[1] = BOOT_STATE_FORMAT_REVISION;
    out[2] = PSX_EXECUTION_ENHANCED;
    out[3] = (uint32_t)PSX_SAVESTATE_IMPL_TAG;
    out[4] = (uint32_t)PSX_OVERLAY_CODEGEN_VER;
    out[5] = (uint32_t)PSX_OVERLAY_ABI_TAG;
    out[6] = PSX_EXECUTION_COOKIE;
    out[7] = s_game_id;
}
static int write_build_section(BsOut* o) {
    uint32_t words[BS_BUILD_WORDS];
    uint8_t b[BS_BUILD_WORDS * 4u];
    PstW w;
    boot_state_build_words(words);
    pst_w_init(&w, b, sizeof b);
    for (unsigned i = 0; i < BS_BUILD_WORDS; i++)
        if (!pst_w_u32(&w, words[i])) return 0;
    return write_section(o, BS_SEC_BUILD, b, sizeof b);
}

static int boot_state_save_to(BsOut* o, const CPUState* cpu,
                              uint32_t bios_checksum, uint32_t entry_pc) {
    BootStateHeader h;
    uint8_t *host_state = NULL;
    uint32_t host_bytes = 0;
    const int resume = boot_state_resume_sections_enabled();
    int ok;
    if (!psx_mod_snapshot_ready()) return 0;
    /* Publish deferred cycle charges before ANY section: IRQ (cycles since
     * VBlank) and the root counters were written before the old flush point
     * (just ahead of CLOCK), so they lagged the saved clock by whatever batch
     * was pending -- a host-path quantity (live vs rollback replay). */
    psx_cyc_batch_flush();
    /* Devices (root counters, VBlank phase, CD/SPU/DMA) are serviced lazily
     * up to the next event deadline, so between deadlines they lag the clock
     * by a host-path amount. A load re-anchors them at the restored clock,
     * dropping that lag: live and replay saves of one tick then differed in
     * cycles_since_vblank and the counters at the same clock. Bring every
     * device to the clock first so the snap is the canonical machine at it
     * (service_to_now replays the exact event-bounded timeline). */
    psx_devices_service_to_now();
    /* The SPU renders in whole samples when the host audio pump or a guest
     * SPU access asks; between those it lags the clock by a path-dependent
     * amount (live pumps at VBlank, rollback replay suppresses output). */
    { extern void spu_catch_up(void); spu_catch_up(); }

    /* Layout/identity describe the canonical state after service callbacks. */
    memset(&h, 0, sizeof h);
    h.magic         = BOOT_STATE_MAGIC;
    h.version       = BOOT_STATE_VERSION_WITHOUT_HOST;
    h.reserved      = boot_state_layout_cookie();
    h.bios_checksum = bios_checksum;
    h.entry_pc      = entry_pc;
    h.codegen_hash  = (uint32_t)PSX_OVERLAY_CODEGEN_HASH;
    h.abi_tag       = (int32_t)PSX_OVERLAY_ABI_TAG;
    h.codegen_ver   = BOOT_STATE_IMPLEMENTATION_KEY;
    h.section_count = 19 + (cpu ? 1u : 0u) + (psx_mod_memory_snapshot_bytes() ? 1u : 0u) +
                      (psx_guest_cycle_scale_config() != 1u ? 1u : 0u) +
                      (resume ? BS_RESUME_SECTIONS : 0u);
    if (!o->no_zlib) ++h.section_count; /* files, not ring snapshots */

    /* Measure/write/validate the complete host payload before emitting any
     * section. Failed providers cannot leave a usable partial snapshot. */
    if (!psx_mod_snapshot_capture(&host_state, &host_bytes)) return 0;
    if (host_bytes) {
        h.version = BOOT_STATE_VERSION;
        ++h.section_count;
    }

#if PSX_NATIVE_CAPTURE_JOBS
    /* Dynamic lengths are queried only after canonical catch-up. Neither
     * preallocation nor buffer reuse moves the caller's capture point. */
    if (!o->f && o->no_zlib && !bs_raw_capture_reserve(o, cpu, host_bytes, resume)) {
        free(host_state);
        return 0;
    }
#endif

    ok = write_header_le(o, &h);

    if (ok) ok = write_cpu_section(o, cpu);
    if (ok) ok = write_section(o, BS_SEC_RAM,  memory_get_ram_ptr(),        memory_get_ram_bytes());
    if (ok) ok = write_section(o, BS_SEC_SPAD, memory_get_scratchpad_ptr(), SPAD_SIZE);
    if (ok && psx_mod_memory_snapshot_bytes())
        ok = write_module_section(o, BS_SEC_MODMEM, psx_mod_memory_snapshot_bytes,
                                  psx_mod_memory_snapshot_write);
    if (ok) {
        /* 12B: i_stat, i_mask, cycles_since_vblank. Zeroing csv on warm load
         * rebased every tip to phase 0 and forked MotK wait-loop resim
         * (IRQ at CD54 vs CDA0). Selfcheck already restored csv out-of-band. */
        uint8_t irq[12];
        PstW w;
        pst_w_init(&w, irq, sizeof irq);
        ok = pst_w_u32(&w, i_stat) && pst_w_u32(&w, i_mask) &&
             pst_w_u32(&w, interrupts_get_cycles_since_vblank()) &&
             write_section(o, BS_SEC_IRQ, irq, 12);
    }
    if (ok) ok = write_timer_section(o);
    if (ok) {
        uint8_t cyc[8];
        PstW w;
        pst_w_init(&w, cyc, sizeof cyc);
        /* Publish deferred load-charge batch before snapshotting the clock. */
        psx_cyc_batch_flush();
        ok = pst_w_u64(&w, psx_cycle_count) &&
             write_section(o, BS_SEC_CLOCK, cyc, 8);
    }
    if (ok) ok = write_module_section(o, BS_SEC_GPU, gpu_snapshot_bytes, gpu_snapshot_write);
    if (ok) {
        /* §96 incremental mirror only while RB dirty-tracking is on.
         * Offline / delay-sync / zlib disk: classic full transfer_out. */
        if (o->no_zlib && gpu_vram_dirty_tracking()) {
            ok = sync_vram_mirror_for_save();
            if (ok) {
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
                ok = write_section(o, BS_SEC_VRAM, s_vram_mirror, VRAM_SIZE);
#else
                {
                    uint8_t* wire = (uint8_t*)malloc(VRAM_SIZE);
                    if (!wire) ok = 0;
                    else {
                        PstW w;
                        pst_w_init(&w, wire, VRAM_SIZE);
                        ok = pst_w_pod(&w, s_vram_mirror, VRAM_SIZE, 2) &&
                             write_section(o, BS_SEC_VRAM, wire, VRAM_SIZE);
                        free(wire);
                    }
                }
#endif
            }
        } else {
            ok = write_vram_section_full(o);
        }
    }
    if (ok) ok = write_module_section(o, BS_SEC_SPU, spu_snapshot_bytes, spu_snapshot_write);
    if (ok) ok = write_section(o, BS_SEC_SPURAM, spu_get_ram_ptr(), spu_get_ram_bytes());
    if (ok) ok = write_module_section(o, BS_SEC_CDROM, cdrom_snapshot_bytes, cdrom_snapshot_write);
    if (ok) ok = write_module_section(o, BS_SEC_DMA,   dma_snapshot_bytes,   dma_snapshot_write);
    if (ok) ok = write_module_section(o, BS_SEC_SIO,   sio_snapshot_bytes,   sio_snapshot_write);
    if (ok) ok = write_module_section(o, BS_SEC_MDEC,  mdec_snapshot_bytes,  mdec_snapshot_write);
    if (ok) {
        /* I-cache tags: warm loads must replay with the fetch-cost state the
         * live timeline had, or miss cycles differ per peer/retry and IRQ
         * delivery forks a few wait-loop iterations (MotK abort@940). */
        uint8_t ib[1024u * 4u];
        PstW w;
        pst_w_init(&w, ib, sizeof ib);
        ok = 1;
        for (uint32_t i = 0; ok && i < 1024u; i++)
            ok = pst_w_u32(&w, g_psx_icache_tv[i]);
        if (ok) ok = write_section(o, BS_SEC_ICACHE, ib, sizeof ib);
    }
    if (ok) {
        uint32_t wc = dirty_ram_get_bitmap_word_count();
        uint64_t nbytes = (uint64_t)wc * 4u;
#if PSX_NATIVE_CAPTURE_JOBS
        if (!o->f && o->no_zlib) {
            uint8_t *db = nbytes <= SIZE_MAX ? bs_raw_payload(o, BS_SEC_DIRTY, (size_t)nbytes) : NULL;
            PstW w;
            if (!db) return 0;
            pst_w_init(&w, db, (size_t)nbytes);
            for (uint32_t i = 0; ok && i < wc; ++i)
                ok = pst_w_u32(&w, dirty_ram_get_bitmap_word(i));
        } else
#endif
        {
        uint8_t* db = (uint8_t*)malloc(nbytes ? (size_t)nbytes : 1);
        if (!db) ok = 0;
        else {
            PstW w;
            pst_w_init(&w, db, (size_t)nbytes);
            ok = 1;
            for (uint32_t i = 0; ok && i < wc; i++)
                ok = pst_w_u32(&w, dirty_ram_get_bitmap_word(i));
            if (ok) ok = write_section(o, BS_SEC_DIRTY, db, nbytes);
            free(db);
        }
        }
    }
    if (ok) {
        uint8_t handoff[4];
        PstW w;
        pst_w_init(&w, handoff, sizeof handoff);
        ok = pst_w_u32(&w, fntrace_is_game_started() ? 1u : 0u) &&
             write_section(o, BS_SEC_GAME_START, handoff, sizeof handoff);
    }
    if (ok) {
        extern uint32_t spu_cd_snapshot_bytes(void);
        extern void spu_cd_snapshot_write(uint8_t *p);
        ok = write_module_section(o, BS_SEC_SPUCD, spu_cd_snapshot_bytes, spu_cd_snapshot_write);
    }
    if (ok && cpu) {
        /* In-flight CPU stalls, relative to the clock. They used to be
         * re-anchored at the restored clock on every load, so a GTE / mul-div
         * op or load give-back in flight at the snap point cost the live run
         * its remaining stall but the replay nothing: replaying a snap with
         * the same rows ran a few cycles short of the live tick
         * (PSX_RB_DET_SELFTEST: IRQ/TIMER drift at equal clock). */
        uint8_t tb[BS_CPUTIM_BYTES];
        PstW w;
        uint64_t now = psx_cycle_count;
        uint32_t gte_rem = cpu->gte_ts_done > now ? (uint32_t)(cpu->gte_ts_done - now) : 0u;
        uint32_t md_rem = cpu->muldiv_ts_done > now ? (uint32_t)(cpu->muldiv_ts_done - now) : 0u;
        pst_w_init(&w, tb, sizeof tb);
        ok = pst_w_u32(&w, gte_rem) && pst_w_u32(&w, md_rem) &&
             pst_w_bytes(&w, cpu->read_absorb, sizeof cpu->read_absorb) &&
             pst_w_u8(&w, cpu->read_absorb_which) && pst_w_u8(&w, cpu->read_fudge) &&
             pst_w_u8(&w, cpu->ld_which_t) && pst_w_u32(&w, cpu->ld_absorb) &&
             w.written == BS_CPUTIM_BYTES &&
             write_section(o, BS_SEC_CPUTIM, tb, sizeof tb);
    }
    if (ok && psx_guest_cycle_scale_config() != 1u) {
        /* Rollback re-simulation must resume with the same carried fraction
         * and gate verdicts, or scaled charges land a cycle apart. */
        uint32_t g[3];
        uint8_t gb[PSX_GCS_SNAPSHOT_BYTES];
        PstW w;
        psx_guest_cycle_scale_snapshot(g);
        pst_w_init(&w, gb, sizeof gb);
        ok = pst_w_u32(&w, g[0]) && pst_w_u32(&w, g[1]) && pst_w_u32(&w, g[2]) &&
             write_section(o, BS_SEC_GCS, gb, sizeof gb);
    }
    if (ok) ok = write_resume_sections(o, resume);
    if (ok && !o->no_zlib) ok = write_build_section(o);
    if (ok && host_bytes) ok = write_section(o, BS_SEC_MOD_HOST, host_state, host_bytes);
    free(host_state);
    return ok;
}

typedef struct {
    const CPUState* cpu;
    uint32_t        bios_checksum;
    uint32_t        entry_pc;
} BsFileSave;

static int boot_state_file_writer(RecompAtomicFile* f, void* ctx) {
    const BsFileSave* s = (const BsFileSave*)ctx;
    BsOut o;
    memset(&o, 0, sizeof o);
    o.f = f;
    return boot_state_save_to(&o, s->cpu, s->bios_checksum, s->entry_pc);
}

/* The shared snapshot transaction replaces `path` only when complete, so
 * a refused or failed save keeps the previous state file intact instead of
 * truncating it. */
int boot_state_save(const CPUState* cpu, uint32_t bios_checksum,
                    uint32_t entry_pc, const char* path) {
    BsFileSave s;
    if (!psx_mod_snapshot_ready()) return 0;
    s.cpu = cpu;
    s.bios_checksum = bios_checksum;
    s.entry_pc = entry_pc;
    return boot_state_write_file_atomic(path, boot_state_file_writer, &s);
}

static int boot_state_save_buffer_ex(const CPUState* cpu, uint32_t bios_checksum,
                                     uint32_t entry_pc, uint8_t** out_data,
                                     size_t* out_len, int no_zlib) {
    BsOut o;
    if (!out_data || !out_len) return 0;
    *out_data = NULL;
    *out_len = 0;
#if PSX_NATIVE_CAPTURE_JOBS
    if (no_zlib) {
        size_t capacity = 0;
        if (boot_state_capture_raw(cpu, bios_checksum, entry_pc, out_data,
                                   &capacity, out_len)) return 1;
        free(*out_data);
        *out_data = NULL;
        return 0;
    }
#endif
    memset(&o, 0, sizeof o);
    o.no_zlib = no_zlib ? 1 : 0;
    /* Compressed MotK ~1.3-1.5 MiB; raw ~3.5-4 MiB (2 MB RAM) or ~9.5 MiB (8 MB). */
    o.cap = no_zlib ? (12u * 1024u * 1024u) : (2u * 1024u * 1024u);
    o.data = (uint8_t*)malloc(o.cap);
    if (!o.data) return 0;
    if (!boot_state_save_to(&o, cpu, bios_checksum, entry_pc)) {
        free(o.data);
        return 0;
    }
    *out_data = o.data;
    *out_len = o.len;
    return 1;
}

int boot_state_save_buffer(const CPUState* cpu, uint32_t bios_checksum,
                           uint32_t entry_pc, uint8_t** out_data,
                           size_t* out_len) {
    return boot_state_save_buffer_ex(cpu, bios_checksum, entry_pc, out_data,
                                     out_len, 0);
}

int boot_state_save_buffer_raw(const CPUState* cpu, uint32_t bios_checksum,
                               uint32_t entry_pc, uint8_t** out_data,
                               size_t* out_len) {
    return boot_state_save_buffer_ex(cpu, bios_checksum, entry_pc, out_data,
                                     out_len, 1);
}

/* ============================ LOAD ============================ */

int boot_state_capture_raw(const CPUState* cpu, uint32_t bios_checksum,
                            uint32_t entry_pc, uint8_t** data,
                            size_t* capacity, size_t* out_len) {
    if (out_len) *out_len = 0;
    if (!data || !capacity || !out_len || ((!*data) != (!*capacity))) return 0;
#if PSX_NATIVE_CAPTURE_JOBS
    BsOut o;
    int ok;
    memset(&o, 0, sizeof o);
    o.data = *data;
    o.cap = *capacity;
    o.no_zlib = 1;
    ok = boot_state_save_to(&o, cpu, bios_checksum, entry_pc);
    *data = o.data;
    *capacity = o.cap;
    if (ok) *out_len = o.len;
    return ok;
#else
    uint8_t *fresh = NULL;
    size_t len = 0;
    if (!boot_state_save_buffer_raw(cpu, bios_checksum, entry_pc, &fresh, &len)) return 0;
    free(*data);
    *data = fresh;
    *capacity = len;
    *out_len = len;
    return 1;
#endif
}

static int apply_section(uint32_t tag, const uint8_t* p, uint32_t len,
                         CPUState* cpu, uint32_t entry_pc) {
    switch (tag) {
    case BS_SEC_CPU: {
        PstR r;
        if (len != CPU_REGS_WIRE_BYTES) return 0;
        pst_r_init(&r, p, len);
        for (int i = 0; i < 32; i++)
            if (!pst_r_u32(&r, &cpu->gpr[i])) return 0;
        if (!pst_r_u32(&r, &cpu->pc) || !pst_r_u32(&r, &cpu->hi) ||
            !pst_r_u32(&r, &cpu->lo))
            return 0;
        (void)entry_pc;
        for (int i = 0; i < 32; i++)
            if (!pst_r_u32(&r, &cpu->cop0[i])) return 0;
        for (int i = 0; i < 32; i++)
            if (!pst_r_u32(&r, &cpu->gte_data[i])) return 0;
        for (int i = 0; i < 32; i++)
            if (!pst_r_u32(&r, &cpu->gte_ctrl[i])) return 0;
        /* Architectural normalize + drop host-only projection provenance that
         * belonged to the pre-load timeline (not part of the wire format). */
        gte_canonicalize_cpu_state(cpu);
        return 1;
    }
    case BS_SEC_RAM:
        if (len != memory_get_ram_bytes()) return 0;
        memcpy(memory_get_ram_ptr(), p, memory_get_ram_bytes());
        {
            extern void psx_kernel_bless_note_range(uint32_t phys, uint32_t l);
            psx_kernel_bless_note_range(0, memory_get_ram_bytes());
        }
        return 1;
    case BS_SEC_SPAD:
        if (len != SPAD_SIZE) return 0;
        memcpy(memory_get_scratchpad_ptr(), p, SPAD_SIZE);
        return 1;
    case BS_SEC_IRQ: {
        PstR r;
        uint32_t st, mk, csv;
        if (len != 8 && len != 12) return 0;
        pst_r_init(&r, p, len);
        if (!pst_r_u32(&r, &st) || !pst_r_u32(&r, &mk)) return 0;
        i_stat = st;
        i_mask = mk;
        if (len == 12) {
            if (!pst_r_u32(&r, &csv)) return 0;
            interrupts_set_cycles_since_vblank(csv);
        } else {
            /* Legacy UI/disk snaps: no phase — rebase like pre-csv saves. */
            interrupts_set_cycles_since_vblank(0);
        }
        return 1;
    }
    case BS_SEC_TIMER: {
        uint16_t counter[3], target[3];
        uint32_t mode[3], frac[3];
        int32_t irq_line[3];
        PstR r;
        if (len != TIMER_REGS_WIRE_BYTES) return 0;
        pst_r_init(&r, p, len);
        for (int i = 0; i < 3; i++)
            if (!pst_r_u16(&r, &counter[i])) return 0;
        for (int i = 0; i < 3; i++)
            if (!pst_r_u32(&r, &mode[i])) return 0;
        for (int i = 0; i < 3; i++)
            if (!pst_r_u16(&r, &target[i])) return 0;
        for (int i = 0; i < 3; i++)
            if (!pst_r_i32(&r, &irq_line[i])) return 0;
        for (int i = 0; i < 3; i++)
            if (!pst_r_u32(&r, &frac[i])) return 0;
        timers_set_snapshot(counter, mode, target, irq_line, frac);
        return 1;
    }
    case BS_SEC_CLOCK: {
        PstR r;
        uint64_t cyc;
        if (len != 8) return 0;
        pst_r_init(&r, p, len);
        if (!pst_r_u64(&r, &cyc)) return 0;
        psx_cycle_count = cyc;
        g_psx_gcs_frac = 0u;   /* BS_SEC_GCS (if present) restores it */
        return 1;
    }
    case BS_SEC_GPU:
        return gpu_snapshot_read(p, len);
    case BS_SEC_VRAM: {
        if (len != VRAM_SIZE) return 0;
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
        /* Wire == host layout: upload straight from the section buffer. */
        gr_vram_transfer_in(0, 0, VRAM_W, VRAM_H, (const uint16_t*)p);
        if (gpu_vram_dirty_tracking()) {
            memcpy(s_vram_mirror, p, VRAM_SIZE);
            s_vram_mirror_valid = 1;
            gpu_vram_dirty_clear();
        } else {
            s_vram_mirror_valid = 0;
        }
        return 1;
#else
        {
            uint16_t* vbuf;
            PstR r;
            vbuf = (uint16_t*)malloc(VRAM_SIZE);
            if (!vbuf) return 0;
            pst_r_init(&r, p, len);
            if (!pst_r_pod(&r, vbuf, VRAM_SIZE, 2)) {
                free(vbuf);
                return 0;
            }
            gr_vram_transfer_in(0, 0, VRAM_W, VRAM_H, vbuf);
            if (gpu_vram_dirty_tracking()) {
                memcpy(s_vram_mirror, vbuf, VRAM_SIZE);
                s_vram_mirror_valid = 1;
                gpu_vram_dirty_clear();
            } else {
                s_vram_mirror_valid = 0;
            }
            free(vbuf);
            return 1;
        }
#endif
    }
    case BS_SEC_SPU:
        return spu_snapshot_read(p, len);
    case BS_SEC_SPURAM:
        if (len != spu_get_ram_bytes()) return 0;
        memcpy(spu_get_ram_ptr(), p, len);
        return 1;
    case BS_SEC_CDROM:
        return cdrom_snapshot_read(p, len);
    case BS_SEC_DMA:
        return dma_snapshot_read(p, len);
    case BS_SEC_SIO:
        return sio_snapshot_read(p, len);
    case BS_SEC_MDEC:
        return mdec_snapshot_read(p, len);
    case BS_SEC_DIRTY: {
        uint32_t wc;
        uint32_t* words;
        PstR r;
        if (len % 4u) return 0;
        wc = len / 4u;
        words = (uint32_t*)malloc(len ? len : 1);
        if (!words) return 0;
        pst_r_init(&r, p, len);
        for (uint32_t i = 0; i < wc; i++) {
            if (!pst_r_u32(&r, &words[i])) {
                free(words);
                return 0;
            }
        }
        dirty_ram_set_bitmap_words(words, wc);
        free(words);
        return 1;
    }
    case BS_SEC_MODMEM:
        return psx_mod_memory_snapshot_read(p, len);
    case BS_SEC_GAME_START:
        fntrace_restore_game_started(p[0]);
        return 1;
    case BS_SEC_SPUCD: {
        extern int spu_cd_snapshot_read(const uint8_t *p, uint32_t len);
        return spu_cd_snapshot_read(p, len);
    }
    case BS_SEC_CPUTIM: {
        PstR r;
        uint32_t gte_rem, md_rem;
        if (len != BS_CPUTIM_BYTES || !cpu) return 0;
        pst_r_init(&r, p, len);
        if (!pst_r_u32(&r, &gte_rem) || !pst_r_u32(&r, &md_rem) ||
            !pst_r_bytes(&r, cpu->read_absorb, sizeof cpu->read_absorb) ||
            !pst_r_u8(&r, &cpu->read_absorb_which) || !pst_r_u8(&r, &cpu->read_fudge) ||
            !pst_r_u8(&r, &cpu->ld_which_t) || !pst_r_u32(&r, &cpu->ld_absorb))
            return 0;
        /* CLOCK precedes this section, so psx_cycle_count is restored. */
        cpu->gte_ts_done = psx_cycle_count + gte_rem;
        cpu->muldiv_ts_done = psx_cycle_count + md_rem;
        g_boot_state_cpu_timing_restored = 1;
        return 1;
    }
    case BS_SEC_GCS: {
        PstR r;
        uint32_t g[3];
        if (len != PSX_GCS_SNAPSHOT_BYTES) return 0;
        pst_r_init(&r, p, len);
        if (!pst_r_u32(&r, &g[0]) || !pst_r_u32(&r, &g[1]) || !pst_r_u32(&r, &g[2]))
            return 0;
        psx_guest_cycle_scale_restore(g);
        return 1;
    }
    case BS_SEC_CPU_EXEC: {
        DirtyRamLoadDelay d;
        if (!resume_cpu_exec_parse(p, len, &d)) return 0;
        dirty_ram_ld_delay_restore_from_state(&d);
        return 1;
    }
    case BS_SEC_SCHED: {
        /* The TCB was checked against the state's RAM in pass 1. */
        PstR r;
        uint32_t tcb;
        if (len != BS_SCHED_BYTES) return 0;
        pst_r_init(&r, p, len);
        if (!pst_r_u32(&r, &tcb)) return 0;
        psx_scheduler_set_return_tcb(tcb);
        return 1;
    }
    case BS_SEC_IRQ_TIMING: {
        PsxIrqResumeTiming t;
        if (!resume_irq_timing_parse(p, len, &t)) return 0;
        interrupts_resume_timing_set(&t);
        return 1;
    }
    case BS_SEC_MEMCTRL: {
        uint32_t words[PSX_MEMORY_CONTROL_WORDS];
        if (!resume_memctrl_parse(p, len, words)) return 0;
        memory_control_set(words);
        return 1;
    }
    case BS_SEC_ICACHE: {
        PstR r;
        if (len != 1024u * 4u) return 0;
        pst_r_init(&r, p, len);
        for (uint32_t i = 0; i < 1024u; i++)
            if (!pst_r_u32(&r, &g_psx_icache_tv[i])) return 0;
        return 1;
    }
    default:
        /* Unknown section: SKIP, never fail. This was `return 0`, which made
         * every state written by a build with one extra section a poison pill
         * for every build without it -- and worse than unloadable: the apply
         * loop had already restored RAM/VRAM/CPU by the time it hit the
         * unknown tag, so the refusal left a HALF-RESTORED machine that
         * wedged or died at PC=0. A sectioned state format exists precisely
         * so readers can step over what they do not know. */
        return 1;
    }
}

/* Pass-1 acceptance of one section: 1 iff apply_section(tag, p, len) cannot
 * fail. It mutates nothing, so the loader can refuse a state before the first
 * byte of machine state changes. Every check here is the exact precondition
 * the corresponding reader applies; readers that only ever read fixed-width
 * fields fail only on length. Unknown tags are skipped, as in apply_section. */
/* One framed section, inflated if needed, held until pass 2 has applied it. */
typedef struct {
    uint32_t       tag;
    const uint8_t* p;
    uint32_t       len;
    uint8_t*       owned;   /* inflated payload (NULL when p points into file) */
} BsSection;
/* Current writers emit 16-17 sections; the cap only bounds a hostile count. */
#define BOOT_STATE_MAX_SECTIONS 256u

static int validate_section(uint32_t tag, const uint8_t* p, uint32_t len) {
    switch (tag) {
    case BS_SEC_CPU:    return len == CPU_REGS_WIRE_BYTES;
    case BS_SEC_RAM:    return len == memory_get_ram_bytes();
    case BS_SEC_SPAD:   return len == SPAD_SIZE;
    case BS_SEC_IRQ:    return len == 8u || len == 12u;
    case BS_SEC_TIMER:  return len == TIMER_REGS_WIRE_BYTES;
    case BS_SEC_CLOCK:  return len == 8u;
    case BS_SEC_GPU:    return len == gpu_snapshot_bytes();
    case BS_SEC_VRAM:   return len == VRAM_SIZE;
    case BS_SEC_SPU:    return spu_snapshot_len_ok(len);
    case BS_SEC_SPURAM: return len == spu_get_ram_bytes();
    case BS_SEC_CDROM:  return cdrom_snapshot_validate(p, len);
    case BS_SEC_DMA:    return len == dma_snapshot_bytes();
    case BS_SEC_SIO:    return sio_snapshot_validate(p, len);
    case BS_SEC_MDEC:   return mdec_snapshot_validate(p, len);
    /* A longer dirty bitmap than the live RAM has pages is a state from a
     * larger geometry; shorter (older) bitmaps zero-fill as before. */
    case BS_SEC_DIRTY:  return len % 4u == 0u &&
                               len / 4u <= dirty_ram_get_bitmap_word_count();
    case BS_SEC_MODMEM: return psx_mod_memory_snapshot_validate(p, len);
    case BS_SEC_MOD_HOST: return psx_mod_snapshot_validate(p, len);
    case BS_SEC_GAME_START:
        return len == 4u && p[0] <= 1u && !p[1] && !p[2] && !p[3];
    case BS_SEC_ICACHE: return len == 1024u * 4u;
    case BS_SEC_GCS:    return len == PSX_GCS_SNAPSHOT_BYTES;
    case BS_SEC_CPUTIM: return len == BS_CPUTIM_BYTES;
    case BS_SEC_SPUCD:  return len >= 4u && (len - 4u) % 4u == 0u;
    case BS_SEC_CPU_EXEC: {
        DirtyRamLoadDelay d;
        return resume_cpu_exec_parse(p, len, &d);
    }
    case BS_SEC_IRQ_TIMING: {
        PsxIrqResumeTiming t;
        return resume_irq_timing_parse(p, len, &t);
    }
    case BS_SEC_MEMCTRL: {
        uint32_t words[PSX_MEMORY_CONTROL_WORDS];
        return resume_memctrl_parse(p, len, words);
    }
    /* SCHED's TCB is checked against the state's RAM after pass 1. */
    case BS_SEC_SCHED:  return len == BS_SCHED_BYTES;
    default:            return 1;
    }
}

static int boot_state_parse_header(const uint8_t* file, size_t file_len,
                                   BootStateHeader* h_out) {
    PstR hr;
    if (!file || !h_out || file_len < BOOT_STATE_HEADER_WIRE_BYTES ||
        file_len > 64u * 1024u * 1024u) {
        return 0;
    }
    pst_r_init(&hr, file, BOOT_STATE_HEADER_WIRE_BYTES);
    memset(h_out, 0, sizeof(*h_out));
    if (!pst_r_u32(&hr, &h_out->magic) ||
        !pst_r_u32(&hr, &h_out->version) ||
        !pst_r_u32(&hr, &h_out->bios_checksum) ||
        !pst_r_u32(&hr, &h_out->entry_pc) ||
        !pst_r_u32(&hr, &h_out->codegen_hash) ||
        !pst_r_i32(&hr, &h_out->abi_tag) ||
        !pst_r_u32(&hr, &h_out->codegen_ver) ||
        !pst_r_u32(&hr, &h_out->section_count) ||
        !pst_r_u32(&hr, &h_out->reserved)) {
        return 0;
    }
    return 1;
}

static void boot_state_append_reason(char* reason, size_t reason_cap,
                                     const char* part) {
    size_t n;
    if (!reason || reason_cap == 0 || !part || !part[0]) return;
    n = strlen(reason);
    if (n + 1 >= reason_cap) return;
    if (n > 0) {
        reason[n++] = ',';
        reason[n] = '\0';
        if (n + 1 >= reason_cap) return;
    }
    snprintf(reason + n, reason_cap - n, "%s", part);
}

/* The first `want` bytes of a section, inflated if needed (malloc'd, or NULL). */
static uint8_t* boot_state_section_head(const uint8_t* payload, size_t len,
                                        int compressed, uint32_t want) {
    uint8_t* out;
    z_stream z;
    int rc;
    if (!want || (!compressed && len < want) || !(out = (uint8_t*)malloc(want)))
        return NULL;
    if (!compressed) {
        memcpy(out, payload, want);
        return out;
    }
    memset(&z, 0, sizeof(z));
    if (inflateInit(&z) != Z_OK) { free(out); return NULL; }
    z.next_in = (Bytef*)payload;
    z.avail_in = (uInt)len;
    z.next_out = out;
    z.avail_out = want;
    rc = inflate(&z, Z_SYNC_FLUSH);
    inflateEnd(&z);
    if ((rc != Z_OK && rc != Z_STREAM_END) || z.avail_out) { free(out); return NULL; }
    return out;
}

/* What the sections say about the build and machine that saved the state. */
typedef struct {
    uint32_t ram_bytes, resume_pc, build[BS_BUILD_WORDS];
    unsigned builds;
    const uint8_t* ram;   /* the RAM section's payload, still compressed */
    size_t ram_len;
    int ram_compressed;
} BsSavedParts;

/* Returns 0 when the sections cannot be read, as in a damaged file. */
static int boot_state_saved_parts(const uint8_t* file, size_t file_len,
                                  const BootStateHeader* h, BsSavedParts* parts) {
    const uint8_t* cur = file + BOOT_STATE_HEADER_WIRE_BYTES;
    const uint8_t* const end = file + file_len;

    memset(parts, 0, sizeof(*parts));
    if (h->section_count > BOOT_STATE_MAX_SECTIONS) return 0;
    for (uint32_t i = 0; i < h->section_count; i++) {
        PstR r;
        uint32_t tag, flags, raw_len, want;
        uint64_t len;
        const uint8_t* payload;
        uint8_t* head;
        int ok = 1;
        if ((size_t)(end - cur) < 16u) return 0;
        pst_r_init(&r, cur, 16);
        if (!pst_r_u32(&r, &tag) || !pst_r_u32(&r, &flags) || !pst_r_u64(&r, &len))
            return 0;
        cur += 16;
        if (len > 64u * 1024u * 1024u || (uint64_t)(end - cur) < len) return 0;
        payload = cur;
        cur += (size_t)len;
        if (tag != BS_SEC_RAM && tag != BS_SEC_CPU && tag != BS_SEC_BUILD) continue;
        raw_len = (uint32_t)len;
        if (flags == BOOT_STATE_SEC_ZLIB) {
            if (len < 4u) return 0;
            pst_r_init(&r, payload, 4);
            if (!pst_r_u32(&r, &raw_len)) return 0;
            payload += 4;
            len -= 4u;
        } else if (flags) {
            return 0;
        }
        if (tag == BS_SEC_RAM) {
            parts->ram_bytes = raw_len;
            parts->ram = payload;
            parts->ram_len = (size_t)len;
            parts->ram_compressed = flags == BOOT_STATE_SEC_ZLIB;
            continue;
        }
        want = tag == BS_SEC_CPU ? 33u * 4u : BS_BUILD_WORDS * 4u;
        if (raw_len < want || (tag == BS_SEC_BUILD && raw_len != want)) return 0;
        head = boot_state_section_head(payload, (size_t)len,
                                       flags == BOOT_STATE_SEC_ZLIB, want);
        if (!head) return 0;
        pst_r_init(&r, head, want);
        if (tag == BS_SEC_CPU) {
            for (unsigned w = 0; ok && w < 33u; w++)  /* gpr[0..31], then pc */
                ok = pst_r_u32(&r, &parts->resume_pc);
        } else {
            for (unsigned w = 0; ok && w < BS_BUILD_WORDS; w++)
                ok = pst_r_u32(&r, &parts->build[w]);
            parts->builds++;
        }
        free(head);
        if (!ok) return 0;
    }
    return parts->ram_bytes != 0;
}

int boot_state_check_buffer(const uint8_t* file, size_t file_len,
                            uint32_t bios_checksum, uint32_t entry_pc,
                            char* reason, size_t reason_cap) {
    BootStateHeader h;
    char part[96];

    if (reason && reason_cap)
        reason[0] = '\0';

    if (!file || file_len < BOOT_STATE_HEADER_WIRE_BYTES) {
        boot_state_append_reason(reason, reason_cap, "missing_or_truncated");
        return 0;
    }
    if (file_len > 64u * 1024u * 1024u) {
        boot_state_append_reason(reason, reason_cap, "too_large");
        return 0;
    }
    if (!boot_state_parse_header(file, file_len, &h)) {
        boot_state_append_reason(reason, reason_cap, "header_parse");
        return 0;
    }

    if (h.magic != BOOT_STATE_MAGIC) {
        snprintf(part, sizeof(part), "magic=%08X(want %08X)",
                 (unsigned)h.magic, (unsigned)BOOT_STATE_MAGIC);
        boot_state_append_reason(reason, reason_cap, part);
    }
    if (h.version < BOOT_STATE_VERSION_MIN_READ || h.version > BOOT_STATE_VERSION) {
        snprintf(part, sizeof(part), "Save state belongs to another build (version %u; expected %u..%u)",
                 (unsigned)h.version, (unsigned)BOOT_STATE_VERSION_MIN_READ,
                 (unsigned)BOOT_STATE_VERSION);
        boot_state_append_reason(reason, reason_cap, part);
        return 0;
    }
    const uint32_t non_provider_cookie = boot_state_layout_cookie() ^
                                        psx_mod_snapshot_layout_cookie();
    int override_accepted = 0;
    if (!psx_mod_snapshot_layout_cookie_matches(h.reserved ^ non_provider_cookie)) {
        if ((h.reserved ^ BOOT_STATE_RAM_8MB_COOKIE) == boot_state_layout_cookie()) {
            snprintf(part, sizeof(part), "main_ram=%uMiB(want %uMiB)",
                     psx_ram_8mb_active() ? 2u : 8u,
                     (unsigned)(memory_get_ram_bytes() >> 20));
            boot_state_append_reason(reason, reason_cap, part);
        } else if (!boot_state_profile_override_accepts(h.reserved)) {
            boot_state_append_reason(reason, reason_cap, "enhancement_memory_layout_or_execution_profile_or_host_provider");
            return 0;
        } else {
            override_accepted = 1;
        }
        if (!override_accepted) return 0;
    }
    if (h.bios_checksum != bios_checksum) {
        snprintf(part, sizeof(part), "bios=%08X(want %08X)",
                 (unsigned)h.bios_checksum, (unsigned)bios_checksum);
        boot_state_append_reason(reason, reason_cap, part);
    }
    if (h.entry_pc != entry_pc) {
        snprintf(part, sizeof(part), "entry=%08X(want %08X)",
                 (unsigned)h.entry_pc, (unsigned)entry_pc);
        boot_state_append_reason(reason, reason_cap, part);
    }
    if (h.codegen_hash != (uint32_t)PSX_OVERLAY_CODEGEN_HASH) {
        snprintf(part, sizeof(part), "codegen_hash=%08X(want %08X)",
                 (unsigned)h.codegen_hash,
                 (unsigned)PSX_OVERLAY_CODEGEN_HASH);
        boot_state_append_reason(reason, reason_cap, part);
    }
    if (h.abi_tag != (int32_t)PSX_OVERLAY_ABI_TAG) {
        snprintf(part, sizeof(part), "abi_tag=%d(want %d)",
                 (int)h.abi_tag, (int)PSX_OVERLAY_ABI_TAG);
        boot_state_append_reason(reason, reason_cap, part);
    }
    if (h.codegen_ver != BOOT_STATE_IMPLEMENTATION_KEY) {
        snprintf(part, sizeof(part), "codegen_ver=%u(want %u)",
                 (unsigned)h.codegen_ver, (unsigned)BOOT_STATE_IMPLEMENTATION_KEY);
        boot_state_append_reason(reason, reason_cap, part);
    }

    if (reason && reason_cap && reason[0])
        return 0;
    return 1;
}

int boot_state_resume_pc_portable(uint32_t pc) {
    const uint32_t phys = pc & 0x1FFFFFFFu;
    return !(pc & 3u) && phys >= 0x10000u && phys < memory_get_ram_bytes();
}

static uint32_t saved_word(const uint8_t* ram, uint32_t at) {
    PstR r;
    uint32_t v = 0;
    pst_r_init(&r, ram + at, 4u);
    (void)pst_r_u32(&r, &v);
    return v;
}

/* A thread that is not running resumes at the address in its control block,
 * which can be inside the BIOS while the running one is in the game. Returns
 * the first such address that another build may not have, or 0. The kernel's
 * RAM words: 0x108 points at the current block's address, 0x110 and 0x114 hold
 * the table's address and size; a block has its state at 0, its PC at 0x88. */
static uint32_t boot_state_bios_thread_pc(const BsSavedParts* parts) {
    uint32_t current, table, size, end, found = 0;
    uint8_t* ram = boot_state_section_head(parts->ram, parts->ram_len,
                                           parts->ram_compressed, 0x118u);
    if (!ram) return 0; /* damaged: the loader refuses it */
    current = saved_word(ram, 0x108u) & 0x1FFFFFFFu;
    table   = saved_word(ram, 0x110u) & 0x1FFFFFFFu;
    size    = saved_word(ram, 0x114u);
    free(ram);
    if (!table || table >= parts->ram_bytes || size > parts->ram_bytes - table ||
        current > parts->ram_bytes - 4u)
        return 0; /* no threads yet */
    end = table + size;
    if (end < current + 4u) end = current + 4u;
    ram = boot_state_section_head(parts->ram, parts->ram_len, parts->ram_compressed, end);
    if (!ram) return 0;
    current = saved_word(ram, current) & 0x1FFFFFFFu;
    for (uint32_t at = table; !found && size >= 0xC0u; at += 0xC0u, size -= 0xC0u) {
        const uint32_t pc = saved_word(ram, at + 0x88u);
        if (at != current && saved_word(ram, at) == 0x4000u &&
            !boot_state_resume_pc_portable(pc))
            found = pc ? pc : 1u;
    }
    free(ram);
    return found;
}

int boot_state_check_buffer_any_build(const uint8_t* file, size_t file_len,
                                      uint32_t bios_checksum, uint32_t entry_pc,
                                      char* reason, size_t reason_cap) {
    BootStateHeader h;
    BsSavedParts saved;
    uint32_t now[BS_BUILD_WORDS], providers, thread_pc;
    char why[256], part[96];

    if (reason && reason_cap) reason[0] = '\0';
    if (boot_state_check_buffer(file, file_len, bios_checksum, entry_pc, why, sizeof why))
        return 1;
    if (!BOOT_STATE_ANY_BUILD) {
        boot_state_append_reason(reason, reason_cap, why);
        return 0;
    }
    if (!boot_state_parse_header(file, file_len, &h) || h.magic != BOOT_STATE_MAGIC ||
        h.version < BOOT_STATE_VERSION_MIN_READ || h.version > BOOT_STATE_VERSION ||
        !boot_state_saved_parts(file, file_len, &h, &saved) || saved.builds != 1u) {
        boot_state_append_reason(reason, reason_cap, why);
        boot_state_append_reason(reason, reason_cap, "no_build_record");
        return 0;
    }

    why[0] = '\0';
    boot_state_build_words(now);
#define BS_MUST_MATCH(name, was, want) do { \
        if ((was) != (want)) { \
            snprintf(part, sizeof part, "%s=%08X(want %08X)", name, \
                     (unsigned)(was), (unsigned)(want)); \
            boot_state_append_reason(why, sizeof why, part); \
        } \
    } while (0)
    BS_MUST_MATCH("bios", h.bios_checksum, bios_checksum);
    BS_MUST_MATCH("entry", h.entry_pc, entry_pc);
    BS_MUST_MATCH("game", saved.build[7], now[7]);
    BS_MUST_MATCH("build_record", saved.build[0], now[0]);
    BS_MUST_MATCH("format_revision", saved.build[1], now[1]);
    BS_MUST_MATCH("enhanced_profile", saved.build[2], now[2]);
    BS_MUST_MATCH("implementation_tag", saved.build[3], now[3]);
    BS_MUST_MATCH("codegen_flavor", saved.build[5] >> 16, now[5] >> 16);
    BS_MUST_MATCH("main_ram", saved.ram_bytes, memory_get_ram_bytes());
    /* The record and the header must describe the same build. */
    BS_MUST_MATCH("record_codegen_ver", h.codegen_ver, saved.build[4] ^ saved.build[3]);
    BS_MUST_MATCH("record_abi_tag", (uint32_t)h.abi_tag, saved.build[5]);
    /* The rest of the header's layout cookie: enhancement memory and mods. */
    providers = h.reserved ^ saved.build[6] ^ psx_mod_memory_layout_cookie() ^
                boot_state_ram_cookie();
    if (saved.ram_bytes == memory_get_ram_bytes() &&
        !psx_mod_snapshot_layout_cookie_matches(providers))
        BS_MUST_MATCH("mods_or_memory", providers, psx_mod_snapshot_layout_cookie());
#undef BS_MUST_MATCH
    if (!boot_state_resume_pc_portable(saved.resume_pc)) {
        snprintf(part, sizeof part, "resume_pc=%08X(inside the BIOS)", (unsigned)saved.resume_pc);
        boot_state_append_reason(why, sizeof why, part);
    } else if ((thread_pc = boot_state_bios_thread_pc(&saved)) != 0u) {
        snprintf(part, sizeof part, "thread_pc=%08X(inside the BIOS)", (unsigned)thread_pc);
        boot_state_append_reason(why, sizeof why, part);
    }
    boot_state_append_reason(reason, reason_cap, why);
    return !why[0];
}

static int s_load_unfinished;
int boot_state_load_unfinished(void) { return s_load_unfinished; }

static int boot_state_load_buffer_impl(const uint8_t* file, size_t file_len,
                            uint32_t bios_checksum, uint32_t entry_pc,
                            CPUState* cpu, BootStateResumeAccept accept,
                            int notify_loaded, int any_build) {
    const uint8_t* cur;
    const uint8_t* end;
    BootStateHeader h;
    char reject[256];
    const uint32_t required =
        (1u<<BS_SEC_CPU)|(1u<<BS_SEC_RAM)|(1u<<BS_SEC_SPAD)|(1u<<BS_SEC_IRQ)|
        (1u<<BS_SEC_TIMER)|(1u<<BS_SEC_CLOCK)|(1u<<BS_SEC_GPU)|(1u<<BS_SEC_VRAM)|
        (1u<<BS_SEC_SPU)|(1u<<BS_SEC_SPURAM)|(1u<<BS_SEC_CDROM)|(1u<<BS_SEC_DMA)|
        (1u<<BS_SEC_SIO)|(1u<<BS_SEC_MDEC)|(1u<<BS_SEC_DIRTY)|(1u<<BS_SEC_CPU_EXEC)|
        (psx_mod_memory_snapshot_bytes() ? (1u<<BS_SEC_MODMEM) : 0u) |
        (psx_mod_snapshot_layout_cookie() ? (1u<<BS_SEC_MOD_HOST) : 0u);
    uint32_t seen = 0;
    int ok = 1;
    const double t0 = boot_state_mono_ms();
    double inflate_ms = 0.0;
    double apply_ram_ms = 0.0;
    double apply_vram_ms = 0.0;
    double apply_spuram_ms = 0.0;
    double apply_other_ms = 0.0;
    BsSection* sections = NULL;
    const BsSection* host_section = NULL;
    const BsSection* ram_section = NULL;
    const BsSection* sched_section = NULL;
    const uint32_t once =
        (1u<<BS_SEC_GAME_START)|(1u<<BS_SEC_CPU_EXEC)|(1u<<BS_SEC_SCHED)|
        (1u<<BS_SEC_IRQ_TIMING)|(1u<<BS_SEC_MEMCTRL);
    uint32_t n_sections = 0;

    if (!psx_mod_snapshot_ready()) return 0;
    if (!(any_build ? boot_state_check_buffer_any_build : boot_state_check_buffer)(
            file, file_len, bios_checksum, entry_pc, reject, sizeof(reject))) {
        fprintf(stderr, "boot_state: reject — %s\n",
                reject[0] ? reject : "unknown");
        return 0;
    }
    if (!boot_state_parse_header(file, file_len, &h))
        return 0;
    if (any_build && !boot_state_check_buffer(file, file_len, bios_checksum, entry_pc,
                                              reject, sizeof(reject)))
        fprintf(stderr, "boot_state: this state is from another build (%s)\n", reject);
    if (h.section_count == 0u || h.section_count > BOOT_STATE_MAX_SECTIONS)
        return 0;
    sections = (BsSection*)calloc(h.section_count, sizeof(*sections));
    if (!sections) return 0;

    cur = file + BOOT_STATE_HEADER_WIRE_BYTES;
    end = file + file_len;

    /* PASS 1 -- frame, inflate and validate EVERY section; mutate nothing.
     * The old single pass applied each section as it was parsed, so a state
     * rejected at section N (a RAM section of the other geometry, a corrupt
     * tail, a missing required section) left sections 0..N-1 -- the CPU
     * first of all -- already restored: savestate/rewind/netplay then
     * reported a failed load over a half-overwritten machine. */
    for (uint32_t i = 0; ok && i < h.section_count; i++) {
        PstR sh;
        uint32_t tag = 0, pad = 0;
        uint64_t len = 0;
        const uint8_t* payload;
        BsSection* s = &sections[n_sections];

        if ((size_t)(end - cur) < 16u) { ok = 0; break; }
        pst_r_init(&sh, cur, 16);
        if (!pst_r_u32(&sh, &tag) || !pst_r_u32(&sh, &pad) || !pst_r_u64(&sh, &len)) {
            ok = 0; break;
        }
        cur += 16;
        if (len > 64u * 1024u * 1024u || (uint64_t)(end - cur) < len) {
            ok = 0; break;
        }
        payload = cur;
        cur += (size_t)len;

        if (h.version >= 4u && pad == BOOT_STATE_SEC_ZLIB) {
            PstR lr;
            uint32_t raw_len = 0;
            uLong dest_len;
            double t_inf;
            if (len < 4u) { ok = 0; break; }
            pst_r_init(&lr, payload, 4);
            if (!pst_r_u32(&lr, &raw_len) || raw_len == 0 ||
                raw_len > 64u * 1024u * 1024u) {
                ok = 0; break;
            }
            s->owned = (uint8_t*)malloc(raw_len);
            if (!s->owned) { ok = 0; break; }
            n_sections++;   /* owned buffer is freed below on every path */
            dest_len = (uLong)raw_len;
            t_inf = boot_state_mono_ms();
            if (uncompress(s->owned, &dest_len, payload + 4,
                           (uLong)(len - 4u)) != Z_OK ||
                dest_len != (uLong)raw_len) {
                ok = 0;
                break;
            }
            inflate_ms += boot_state_mono_ms() - t_inf;
            s->p = s->owned;
            s->len = raw_len;
        } else if (pad != 0u) {
            /* v3 requires pad==0; v4 unknown/extra flags are a hard reject. */
            ok = 0;
            break;
        } else {
            if (len > 0xffffffffu) { ok = 0; break; }
            n_sections++;
            s->p = payload;
            s->len = (uint32_t)len;
        }
        s->tag = tag;
        if (tag == BS_SEC_MOD_HOST) {
            if (h.version < BOOT_STATE_VERSION || host_section) { ok = 0; break; }
            host_section = s;
        }
        if (!validate_section(tag, s->p, s->len)) { ok = 0; break; }
        if (tag < 32 && (once & (1u << tag)) && (seen & (1u << tag))) {
            ok = 0; break;
        }
        if (tag == BS_SEC_RAM) ram_section = s;
        if (tag == BS_SEC_SCHED) sched_section = s;
        if (tag < 32) seen |= (1u << tag);
    }
    if (ok && sched_section) {
        uint32_t tcb;
        ok = ram_section && resume_sched_parse(sched_section->p, sched_section->len,
                                               ram_section->p, &tcb);
    }
    if (ok && (seen & required) != required)
        ok = 0;
    if (ok && h.version >= 9u && !(seen & (1u << BS_SEC_GAME_START)))
        ok = 0;
    if (ok && h.version >= BOOT_STATE_VERSION && !host_section)
        ok = 0;

    /* PASS 2 -- apply. Every section passed validate_section, whose checks
     * are exactly the preconditions apply_section can fail on, so this pass
     * does not fail on well-framed input; the check below stays as the
     * backstop. test_boot_state_load_atomic pins both passes. */
    if (ok) s_load_unfinished = 1;
    for (uint32_t i = 0; ok && i < n_sections; i++) {
        const double t_sec = boot_state_mono_ms();
        if (sections[i].tag == BS_SEC_MOD_HOST) continue;
        if (!apply_section(sections[i].tag, sections[i].p, sections[i].len,
                           cpu, entry_pc))
            ok = 0;
        {
            const double dt = boot_state_mono_ms() - t_sec;
            if (sections[i].tag == BS_SEC_RAM) apply_ram_ms += dt;
            else if (sections[i].tag == BS_SEC_VRAM) apply_vram_ms += dt;
            else if (sections[i].tag == BS_SEC_SPURAM) apply_spuram_ms += dt;
            else apply_other_ms += dt;
        }
    }
    /* Host providers consume only prevalidated bytes, after every guest and
     * device section, regardless of where the input placed the host section. */
    if (ok && host_section)
        psx_mod_snapshot_read(host_section->p, host_section->len);
    for (uint32_t i = 0; i < n_sections; i++)
        free(sections[i].owned);
    free(sections);
    if (!ok)
        return 0;

    /* RAM was memcpy'd; force overlay revalidation before resume. */
    overlay_watch_invalidate_after_ram_restore();
    /* Dispatchability can depend on the restored RAM. Transactional callers
     * hold a rollback image and decide acceptance before observers see a
     * successful load. Rollback itself must never create a new input segment. */
    if (accept && !accept(cpu->pc)) {
        fprintf(stderr, "boot_state: reject restored resume pc=0x%08X\n", cpu->pc);
        return 0;
    }
    s_load_unfinished = 0;
    if (notify_loaded)
        psx_mod_snapshot_notify_loaded(file, (uint32_t)file_len);

    {
        const double total_ms = boot_state_mono_ms() - t0;
        fprintf(stderr,
                "savestate: load_timing read=0.0 inflate=%.1f "
                "apply_ram=%.1f apply_vram=%.1f apply_spuram=%.1f "
                "apply_other=%.1f total=%.1f ms (file=%zu)\n",
                inflate_ms,
                apply_ram_ms, apply_vram_ms, apply_spuram_ms,
                apply_other_ms, total_ms, file_len);
    }
    return 1;
}

int boot_state_load_buffer(const uint8_t* file, size_t file_len,
                           uint32_t bios_checksum, uint32_t entry_pc,
                           CPUState* cpu) {
    return boot_state_load_buffer_impl(file, file_len, bios_checksum, entry_pc,
                                       cpu, NULL, 1, 0);
}

int boot_state_load_buffer_checked(const uint8_t* file, size_t file_len,
                                   uint32_t bios_checksum, uint32_t entry_pc,
                                   CPUState* cpu, BootStateResumeAccept accept) {
    return boot_state_load_buffer_impl(file, file_len, bios_checksum, entry_pc,
                                       cpu, accept, 1, 0);
}

int boot_state_load_buffer_quiet(const uint8_t* file, size_t file_len,
                                 uint32_t bios_checksum, uint32_t entry_pc,
                                 CPUState* cpu) {
    return boot_state_load_buffer_impl(file, file_len, bios_checksum, entry_pc,
                                       cpu, NULL, 0, 0);
}

static int boot_state_load_file(const char* path, uint32_t bios_checksum,
                                uint32_t entry_pc, CPUState* cpu,
                                BootStateResumeAccept accept, int any_build) {
    FILE* f = fopen(path, "rb");
    long sz;
    uint8_t* file = NULL;
    size_t file_len = 0;
    int ok;
    const double t0 = boot_state_mono_ms();
    double t_after_read;

    if (!f) {
        fprintf(stderr, "boot_state: reject — missing %s\n",
                path ? path : "(null)");
        return 0;
    }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    sz = ftell(f);
    if (sz < (long)BOOT_STATE_HEADER_WIRE_BYTES || sz > 64L * 1024L * 1024L) {
        fprintf(stderr, "boot_state: reject — bad size %ld for %s\n",
                sz, path ? path : "(null)");
        fclose(f);
        return 0;
    }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    file_len = (size_t)sz;
    file = (uint8_t*)malloc(file_len);
    if (!file) { fclose(f); return 0; }
    if (fread(file, 1, file_len, f) != file_len) {
        free(file);
        fclose(f);
        return 0;
    }
    fclose(f);
    t_after_read = boot_state_mono_ms();
    (void)t0;
    (void)t_after_read;

    ok = boot_state_load_buffer_impl(file, file_len, bios_checksum, entry_pc,
                                     cpu, accept, 1, any_build);
    free(file);
    return ok;
}

int boot_state_load_checked(const char* path, uint32_t bios_checksum,
                            uint32_t entry_pc, CPUState* cpu,
                            BootStateResumeAccept accept) {
    return boot_state_load_file(path, bios_checksum, entry_pc, cpu, accept, 0);
}

int boot_state_load_any_build(const char* path, uint32_t bios_checksum,
                              uint32_t entry_pc, CPUState* cpu,
                              BootStateResumeAccept accept) {
    return boot_state_load_file(path, bios_checksum, entry_pc, cpu, accept, 1);
}

int boot_state_load(const char* path, uint32_t bios_checksum,
                    uint32_t entry_pc, CPUState* cpu) {
    return boot_state_load_checked(path, bios_checksum, entry_pc, cpu, NULL);
}

void boot_state_set_capture(const char* path, uint32_t bios_checksum,
                            uint32_t entry_pc) {
    strncpy(s_capture_path, path, sizeof(s_capture_path) - 1);
    s_capture_path[sizeof(s_capture_path) - 1] = '\0';
    s_capture_checksum = bios_checksum;
    s_capture_entry_pc = entry_pc;
}

void boot_state_trigger_capture(const CPUState* cpu) {
    if (!s_capture_path[0]) return;
    boot_state_save(cpu, s_capture_checksum, s_capture_entry_pc, s_capture_path);
    s_capture_path[0] = '\0';
}
