#ifndef PSX_BOOT_STATE_H
#define PSX_BOOT_STATE_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "cpu_state.h"
#include "psx_board_config.h"

/* Title adapters can require support before selecting HLE execution boundaries.
 * PSX_SAVESTATE_IMPL_TAG is a compile definition on boot_state.c, default zero. */
#define PSX_BOOT_STATE_IMPL_TAG_VERSION 1

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Boot snapshot (a.k.a. fast_boot) — a COMPLETE post-BIOS save-state.
 *
 * Model: first launch (and the first launch after ANY app/recompiler update)
 * runs the real recompiled BIOS normally, logos and all. At the moment the BIOS
 * dispatches into the game's PS-EXE entry_pc, we capture a complete hardware
 * snapshot. Every subsequent launch (same build) restores that snapshot and
 * presents the game's first frame — instant boot, no BIOS, no logos.
 *
 * This is NOT HLE: it persists the REAL hardware state produced by a real BIOS
 * run, then replays it. Nothing about BIOS behaviour is synthesized.
 *
 * Rebuild-proof: the file carries an integrity key (below) that includes the
 * codegen hash + ABI tag + codegen version. A user update changes those, so a
 * stale snapshot can NEVER silently load into a new build — it is rejected and
 * the next boot is a normal boot that recaptures. Graceful, automatic.
 *
 * Completeness is mandatory (v4 no-stub rule): a partial capture that leaves a
 * subsystem at reset while CPU/RAM assume it was configured is a latent stub.
 * Every mutable hardware subsystem gets a section here, and the capture is
 * proven complete by diffing a restored session's frames against a normal-boot
 * session's frames (see the "bootsnap" debug command). Host-side / recompiler-
 * derived state (dirty-RAM bitmap, overlay tables, debug rings) is NOT
 * serialized — it is re-derived from restored guest RAM on load.
 */

#define BOOT_STATE_MAGIC   0x50535842u  /* "PSXB" */
/* v1 = incomplete RAM-only; v2 = full machine but host-struct memcpy (padding);
 * v3 = little-endian field wire (portable Win/Linux/macOS ARM);
 * v4 = v3 + optional zlib on large sections (section pad bit0 = compressed);
 * v5 = v4 + CD-ROM Sub-Q replacement state;
 * v6 = v5 + per-word GPU DMA2 linked-list progress;
 * v7 = v6 + pending XA DATA_END IRQ state. */
#define BOOT_STATE_VERSION 20u
/* v11 adds timer one-shot/reset state; v12 also requires trusted-title host
 * state. Older execution snapshots do not contain the new timer latches. */
#define BOOT_STATE_VERSION_WITHOUT_HOST 19u
/* v13 always carries the canonical CPU load-delay window (old operand and
 * successor PC). v14 also requires trusted-title host state. */
/* v8 added allocated enhancement memory (vanilla v8-era writers kept v7); older
 * runtimes must not accept enhanced snapshots while ignoring their arenas. */
/* v9 persists the BIOS-to-game handoff latch. Engine overlays may have
 * replaced the original entry code by the time a gameplay state is loaded. */
/* v15 adds the CDF7 resident-stream hold; v16 requires host state too.
 * v17 adds the CDF8 queued CD command latency, the CDF9 CD pickup position and
 * pause, and the CDFA XA output resampler; v18 requires host state too.
 * v19 adds the multitap's pending reply (SIO), the CDFB seek spread generator
 * and 24-bit shaded polyline colours (GPU); v20 requires host state too.
 * Reject all earlier snapshots at the header before changing the live machine. */
#define BOOT_STATE_VERSION_MIN_READ 19u
/* A state saved to a file records what a later build must share with this one,
 * and a player's own load accepts it from another build when all of that
 * matches. Netplay, rewind, replays and checkpoints need the exact build.
 *
 * Raise this when a section changes in a way that BOOT_STATE_VERSION does not
 * cover. tests/test_save_state_format.py fails until one of the two rises.
 * It sees only the code that reads and writes sections: raise this too when
 * other code gives a saved value a new meaning. */
#define BOOT_STATE_FORMAT_REVISION 1u
/* An arcade board runs native code only, so a state of another build could
 * resume where this one has none. Its states need the exact build. */
#define BOOT_STATE_ANY_BUILD (!PSX_BOARD_EXTERNAL)
/* Section pad bit0: payload is u32 LE uncompressed_len + zlib deflate bytes. */
#define BOOT_STATE_SEC_ZLIB 1u

/*
 * On-disk header (v3): nine little-endian uint32 fields at offset 0 (36 bytes),
 * followed by the section stream. ALL key fields must match the running build
 * or the snapshot is rejected. Do not fwrite() this struct — use pst_wire.
 */
typedef struct {
    uint32_t magic;          /* BOOT_STATE_MAGIC                                  */
    uint32_t version;        /* writer v19 without providers, v20 with host state */
    /* ---- integrity key (every field must match to accept) ---- */
    uint32_t bios_checksum;  /* sum of all uint32 words in the BIOS ROM           */
    uint32_t entry_pc;       /* game PS-EXE entry PC                              */
    uint32_t codegen_hash;   /* PSX_OVERLAY_CODEGEN_HASH (auto-gen by cmake)      */
    int32_t  abi_tag;        /* PSX_OVERLAY_ABI_TAG (abi version | flavor<<16)    */
    uint32_t codegen_ver;    /* codegen version XOR build PSX_SAVESTATE_IMPL_TAG  */
    /* ---- layout ---- */
    uint32_t section_count;  /* number of sections that follow                    */
    uint32_t reserved;       /* enhancement-memory, RAM, execution and host cookie */
} BootStateHeader;

#define BOOT_STATE_HEADER_WIRE_BYTES 36u

/*
 * Section stream (v3/v4): section_count records, each laid out as
 *     uint32_t tag;        LE (one of BS_SEC_*)
 *     uint32_t pad;        LE flags (v3: 0; v4: BOOT_STATE_SEC_ZLIB optional)
 *     uint64_t len;        LE payload byte count
 *     uint8_t  payload[len];   (module payloads are LE field wires too)
 * When BOOT_STATE_SEC_ZLIB is set, payload = u32 LE raw_len + zlib(raw).
 * Unknown tags are skipped for forward compatibility. A malformed known section
 * or a missing required section on load is a hard reject (incomplete restore is
 * never allowed) -> normal boot + recapture.
 */
enum {
    /* CPU_EXEC is required architectural pipeline state in every v13+ save.
     * The other resume sections remain optional debug checkpoint data. */
    BS_SEC_CPU_EXEC   = 0x17, /* 9 u32: old operand, successor PC, 3 reserved
                                 zero words, rt, loaded value, age, armed */
    BS_SEC_SCHED      = 0x18, /* 4 u32: scheduler switch-back TCB, 3 zero */
    BS_SEC_MEMCTRL    = 0x1A, /* 18 u32: memory control, RAM_SIZE, CACHE_CTRL */
    BS_SEC_IRQ_TIMING = 0x1F, /* 64 B: IRQ cooldown, SIO progress and the
                                 deferred thread switch; layout in boot_state.c */
    BS_SEC_BUILD = 0x444C4942, /* "BILD", 8 u32: record version, format revision,
                                  enhanced profile, implementation tag, codegen
                                  version, ABI tag, execution cookie, game id.
                                  Files only, not ring snapshots. */
    BS_SEC_MOD_HOST = 0x16, /* enabled trusted-title host snapshot providers */
    BS_SEC_GAME_START = 0x12, /* u32 LE boolean: BIOS-to-game handoff completed */
    BS_SEC_MODMEM = 0x11,  /* allocated opt-in CPU/GPU enhancement arenas */
    BS_SEC_CPU    = 0x01,  /* CPUState: gpr/pc/hi/lo/cop0/gte_data/gte_ctrl       */
    BS_SEC_RAM    = 0x02,  /* 2 MB main RAM                                       */
    BS_SEC_SPAD   = 0x03,  /* 1 KB scratchpad                                     */
    BS_SEC_IRQ    = 0x04,  /* i_stat / i_mask / cycles_since_vblank (12B; 8B ok)  */
    BS_SEC_TIMER  = 0x05,  /* 3 root counters (counter/mode/target/irq/frac)      */
    BS_SEC_CLOCK  = 0x06,  /* psx_cycle_count                                     */
    BS_SEC_GPU    = 0x07,  /* GPU regs: display/draw-area/offset/mask/texpage/xfer*/
    BS_SEC_VRAM   = 0x08,  /* 1 MB VRAM (1024x512x16)                             */
    BS_SEC_SPU    = 0x09,  /* SPU regs + 24 voice decode/ADSR state + latches     */
    BS_SEC_SPURAM = 0x0A,  /* 512 KB SPU RAM                                      */
    BS_SEC_CDROM  = 0x0B,  /* CD-ROM controller FSM (regs/FIFOs/seek/read/pending)*/
    BS_SEC_DMA    = 0x0C,  /* DMA channels[7] + dpcr/dicr + async-transfer state  */
    BS_SEC_SIO    = 0x0D,  /* SIO regs + pad-config FSM + memcard FSM             */
    BS_SEC_DIRTY  = 0x0E,  /* dirty-RAM page bitmap (guest-written code pages)    */
    BS_SEC_MDEC   = 0x0F,  /* MDEC command/FIFOs/quant/scale (FMV decode resume)  */
    BS_SEC_SPUCD  = 0x15,  /* SPU CD-input frames queued (u32 n + n*(l,r) s16) */
    BS_SEC_CPUTIM = 0x14,  /* [timing] in-flight CPU stall state, relative to
                              the clock: GTE / mul-div cycles left, the load-
                              delay give-back (read_absorb[33], which, fudge,
                              ld_which_t, ld_absorb). Absent => anchored at the
                              restored clock (pre-0x14 behaviour). */
    BS_SEC_GCS    = 0x13,  /* [timing] guest_cycle_scale: carried fraction + gate
                              state (3 u32). Written only when the title's
                              scale is not 1, so faithful states are unchanged;
                              absent => fraction 0, gates as they are. */
    BS_SEC_ICACHE = 0x10,  /* R3000A I-cache tag/valid words (1024 u32) — fetch
                              cost model. Host-persistent otherwise: a warm load
                              without it replays with the pre-load timeline's
                              cache, so fetch-miss cycles differ per peer/retry
                              and IRQ delivery lands a few wait-loop iterations
                              apart (MotK abort@940: fin cyc Δ8, v0 5c83/5c86
                              from identical baselines). Optional on load for
                              old blobs (left untouched when absent).          */
};

/* 1 when saves add the checkpoint resume sections (BS_SEC_CPU_EXEC, SCHED,
 * MEMCTRL, IRQ_TIMING): PSX_TAS_SAVE_STATE_AT or PSX_TAS_SAVE_STATE_PATH is
 * set. Always 0 under PSX_NO_DEBUG_TOOLS. With it 0 every save is byte for
 * byte what it was without the feature. Loads apply the sections whenever
 * a state has them. */
int  boot_state_resume_sections_enabled(void);

/* Save a COMPLETE snapshot at game handoff. Returns 1 on success. */
int  boot_state_save(const CPUState* cpu, uint32_t bios_checksum,
                     uint32_t entry_pc, const char* path);

/* The shared persistence owner publishes a complete streamed snapshot. The
 * serializer writes through its bounded sink; failure keeps the previous file.
 * No additional whole-state buffer or worker is introduced. */
struct RecompAtomicFile;
int  boot_state_write_file_atomic(const char* path,
                                  int (*write)(struct RecompAtomicFile*, void* ctx), void* ctx);

/* Same as boot_state_save, but into a malloc'd buffer (caller frees *out_data).
 * Compresses large sections (disk-oriented). */
int  boot_state_save_buffer(const CPUState* cpu, uint32_t bios_checksum,
                            uint32_t entry_pc, uint8_t** out_data,
                            size_t* out_len);

/* In-memory ring snaps: same sections, no zlib. Load accepts either form.
 * Avoids compress2 on ~3.5 MiB RAM+VRAM+SPU every live/resim snap (FPS). */
int  boot_state_save_buffer_raw(const CPUState* cpu, uint32_t bios_checksum,
                                uint32_t entry_pc, uint8_t** out_data,
                                size_t* out_len);

/* Capture into an unpublished owned allocation. The selected native writer
 * reuses/grows *data; the reference writer replaces it after a successful save.
 * On either outcome the data/capacity remain caller-owned and free-compatible;
 * *out_len is zero on failure. Never pass a still-visible ring entry here.
 * No pointer into the allocation survives a subsequent capture. */
int boot_state_capture_raw(const CPUState* cpu, uint32_t bios_checksum,
                            uint32_t entry_pc, uint8_t** data,
                            size_t* capacity, size_t* out_len);

/* §96 telemetry: after the latest save, how many VRAM scanlines were dirty
 * and whether the incremental mirror path patched (vs full memcpy). */
uint32_t boot_state_last_vram_dirty_rows(void);
int      boot_state_last_vram_incremental(void);

/* Drop the §96 VRAM mirror (RB shutdown / before re-enable). */
void boot_state_vram_mirror_reset(void);

/* Load + validate (integrity key) + restore the full machine. On any mismatch
 * or incompleteness returns 0 (caller then boots normally and recaptures). */
int  boot_state_load(const char* path, uint32_t bios_checksum,
                     uint32_t entry_pc, CPUState* cpu);

/* Same as boot_state_load, but from an already-buffered .pst image (netplay). */
int  boot_state_load_buffer(const uint8_t* file, size_t file_len,
                            uint32_t bios_checksum, uint32_t entry_pc,
                            CPUState* cpu);

/* Transactional frontend loads: judge the resume PC using restored RAM before
 * notifying successful-load observers. If accept refuses, the machine has
 * been applied; the caller MUST restore its pre-load rollback image quietly.
 * Structural/integrity refusals leave the machine untouched, so there is
 * nothing to restore then: boot_state_load_unfinished() tells the two apart. */
typedef int (*BootStateResumeAccept)(uint32_t pc);
int boot_state_load_buffer_checked(const uint8_t* file, size_t file_len,
                                   uint32_t bios_checksum, uint32_t entry_pc,
                                   CPUState* cpu, BootStateResumeAccept accept);
int boot_state_load_checked(const char* path, uint32_t bios_checksum,
                            uint32_t entry_pc, CPUState* cpu,
                            BootStateResumeAccept accept);
/* Rollback restores state without announcing a user-visible timeline jump. */
int boot_state_load_buffer_quiet(const uint8_t* file, size_t file_len,
                                 uint32_t bios_checksum, uint32_t entry_pc,
                                 CPUState* cpu);
/* 1 when a refused load has changed the machine and no load has completed
 * since. */
int boot_state_load_unfinished(void);

/* Header-only integrity check (no section inflate/apply). Returns 1 if this
 * build can load the image; 0 and fills reason (when non-NULL) on reject. */
int  boot_state_check_buffer(const uint8_t* file, size_t file_len,
                             uint32_t bios_checksum, uint32_t entry_pc,
                             char* reason, size_t reason_cap);

/* The two calls above for a player's own load: they also accept a state from
 * another build whose BS_SEC_BUILD record, BIOS, game, memory size, mods and
 * resume addresses (every runnable thread's) fit this one. */
int  boot_state_check_buffer_any_build(const uint8_t* file, size_t file_len,
                                       uint32_t bios_checksum, uint32_t entry_pc,
                                       char* reason, size_t reason_cap);
int  boot_state_load_any_build(const char* path, uint32_t bios_checksum,
                               uint32_t entry_pc, CPUState* cpu,
                               BootStateResumeAccept accept);
/* 1 when any build can resume at pc: an instruction in main RAM above the
 * kernel, which the interpreter runs when it has no compiled entry. A BIOS
 * address needs an entry that another build may not have. */
int  boot_state_resume_pc_portable(uint32_t pc);
/* Names the executable this build was generated from, for BS_SEC_BUILD: discs
 * of one game can share an entry PC. 0 = unknown. Set it before any save. */
void boot_state_set_game_id(uint32_t id);

/* Register a deferred capture: when boot_state_trigger_capture() fires (from
 * fntrace at game-start), serialize to path. One-shot. */
void boot_state_set_capture(const char* path, uint32_t bios_checksum,
                             uint32_t entry_pc);

/* Called from fntrace when the game entry PC first dispatches. */
void boot_state_trigger_capture(const CPUState* cpu);

#ifdef __cplusplus
}
#endif

#endif /* PSX_BOOT_STATE_H */
