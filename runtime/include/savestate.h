#ifndef PSX_SAVESTATE_H
#define PSX_SAVESTATE_H

#include <stddef.h>
#include <stdint.h>
#include "cpu_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * User save states (F7 save-state menu by default; 12 slots).
 *
 * A thin wrapper over boot_state.c's complete full-machine serializer
 * (boot_state_save / boot_state_load — CPU/RAM/scratchpad/VRAM/SPU/CDROM/DMA/SIO/
 * timers/IRQ/clock/dirty-bitmap). Format is BOOT_STATE_VERSION 3: little-endian
 * field wires portable across Win/Linux/macOS ARM (see pst_wire.h). Integrity
 * key still rejects incompatible builds. The only additions here are: per-slot paths,
 * deferred execution at a safe block-leader boundary (so cpu->pc is a valid
 * resume PC and in_exception == 0), and a restore that unwinds to the scheduler
 * and re-dispatches (psx_scheduler_resume_at).
 */

#define SAVESTATE_SLOTS 12
/* Independent quick-save file; the manual menu still has twelve slots. */
#define SAVESTATE_QUICK_SLOT SAVESTATE_SLOTS
#define SAVESTATE_THUMB_W 128
#define SAVESTATE_THUMB_H 96

/* Session-only trusted-title policy. Blocking cancels pending requests and
 * refuses user and synchronized-protocol save/load; it never alters files.
 * main resets this before each mod activation (including soft returns). */
void savestate_set_title_blocked(int blocked);
int savestate_title_blocked(void);

/* Configure the slot directory + integrity key (from main, after config load).
 *
 * When bios_token is non-empty (e.g. "openbios" / "scph1001"):
 *   dir is the per-game memcard/save ROOT; slots land at
 *   <dir>/<bios_token>/state_<entry_pc>_slotNN.pst.
 *   Loose legacy <dir>/state_*.pst files are migrated once by .pst header
 *   bios_checksum (openbios_wordsum → openbios/; else → scph1001/).
 *
 * When bios_token is NULL/empty: dir is used as-is (netplay guest sandbox /
 * leave restore of an already-scoped path). */
void savestate_configure(const char* dir, uint32_t bios_checksum, uint32_t entry_pc,
                         const char* bios_token, uint32_t openbios_wordsum);

/* The <bios_token> folder for the image a build boots (PS1B-291): "openbios"
 * when bundled, else the profile id lower-cased without punctuation
 * ("SCPH-5552" -> "scph5552"); "scph1001" when the id is unknown.
 * Execution snapshots are build-specific; older snapshots are not moved. */
void savestate_bios_token_for_image(const char* image_id, int bundled,
                                    char* out, size_t cap);

/* Scope savestates to one disc of a multi-image set. The disc appears as a
 * token in the slot FILENAME inside the existing BIOS directory:
 * <saves>/<bios>/state_<entry>_disc<N>_slot<NN>.pst. Call before
 * savestate_configure().
 *
 * A savestate is whole-machine state, so restoring one taken on disc 2 while
 * disc 1 is mounted resumes a guest that believes it is reading disc 2 -- the
 * slot list gives no hint, because every disc of a set shares one entry_pc and
 * the existing key is entry_pc. The BIOS stays a directory because a state is
 * invalid across BIOS images whatever disc it came from; the disc only has to
 * not collide within one, which a filename token does without another level to
 * browse, back up and migrate.
 *
 * disc_number is 1-based; 0 disables scoping. Single-disc titles must pass 0
 * so their existing paths are untouched. */
void savestate_set_disc_scope(int disc_number);

/* The disc number in the current file names; 0 when scoping is off. */
int savestate_disc_scope(void);

/* The discs of the set a load may mount, as numbered in the file names (the
 * roster positions cdrom_disc_select() uses). With none set, a slot shows
 * only the mounted disc's state. */
#define SAVESTATE_MAX_DISCS 8
void savestate_set_disc_roster(const int* disc_numbers, int count);

/* Whether a slot may show another disc's state. On by default; off while a
 * recorded input replay plays, whose baseline is the mounted disc's file. */
void savestate_set_cross_disc(int enabled);

/* The disc whose state the slot shows: the mounted disc's when it has one,
 * else the newest state another disc of the roster left in that slot. 0 when
 * the slot is empty or scoping is off. Netplay sees only the mounted disc.
 * Loading another disc's state mounts that disc first, with no lid event
 * (cdrom_disc_restore_begin); saving always writes the mounted disc's file. */
int savestate_slot_disc(int slot);

/* Namespace slot files and their sidecars by a committed content-plan SHA-256.
 * NULL/empty restores historical paths; invalid input blocks saves/loads rather
 * than falling back to shared slots. Changing scope cancels pending requests.
 * Memory-card paths and the configured save root are unaffected. */
int savestate_set_content_scope(const char* fingerprint);

/* Current slot directory (empty if not configured). */
const char* savestate_dir(void);

/* Memcard/save root remembered from the last bios-scoped configure
 * (empty until a non-empty bios_token was passed). */
const char* savestate_root_dir(void);

/* Last bios_token / openbios_wordsum from a bios-scoped configure
 * (token empty when never scoped; used to restore after netplay sandbox). */
const char* savestate_bios_token(void);
uint32_t savestate_openbios_wordsum(void);

/* Integrity key last passed to savestate_configure (for sandbox rebind). */
void savestate_get_integrity(uint32_t* bios_checksum, uint32_t* entry_pc);

/* Checkpoint capture (tas_checkpoint.c): call fn once, at the next boundary
 * where a slot save could be written, with the CPU state a save would hold.
 * Unlike a slot save it waits for a safe resume PC without a time limit.
 * Returns 0 when a capture is already staged. */
typedef void (*savestate_checkpoint_fn)(const CPUState* snap, uint32_t bios_checksum,
                                        uint32_t entry_pc);
int savestate_request_checkpoint(savestate_checkpoint_fn fn);

/* Path for a manual slot or SAVESTATE_QUICK_SLOT. Returns 1 on success. */
int savestate_slot_path(int slot, char* out, size_t cap);

/* Read/write a slot file (malloc'd buffer for read). Returns 1 on success. */
int savestate_read_slot(int slot, uint8_t** data_out, size_t* size_out);
int savestate_write_slot(int slot, const void* data, size_t size);

/* 1 if the slot file exists and is non-empty. */
int savestate_slot_exists(int slot);

/* Slot file modified time, seconds since the Unix epoch. */
int savestate_slot_mtime(int slot, int64_t* out_time);

/* Per-slot screenshot thumbnails captured after a successful save. */
int savestate_capture_thumb(int slot);
int savestate_read_thumb(int slot, uint32_t* out_argb,
                         int out_w, int out_h);

/* 1 if a load of the slot would be accepted now: a state of this build, or of
 * another build that fits (boot_state_check_buffer_any_build). Netplay and
 * input recording need this build. 0 + optional reason when missing or refused
 * — use before netplay load probe so incompatible saves never enter the
 * post-load barrier. */
int savestate_slot_compatible(int slot, char* reason, size_t reason_cap);

/* Stage a save/load of a manual slot or SAVESTATE_QUICK_SLOT. Executed at the next safe
 * boundary by savestate_poll (called every block from psx_check_interrupts).
 * A player's request waits until the title has finished writing its memory card.
 * Safe to call from the SDL key handler or a debug-server command.
 * Returns 1 if staged, 0 if refused (not configured, bad slot, LLE load, or
 * netplay guest — only the match host may initiate user save/load). */
int savestate_request_save(int slot);
int savestate_request_load(int slot);

/* Netplay follow-host sync only. Bypasses the guest user-initiation guard so
 * the guest can write/apply the host-authoritative slot during probe/transfer. */
int savestate_request_save_protocol(int slot);
int savestate_request_load_protocol(int slot);

/* Netplay LOAD transfer: stage an in-memory .pst (no disk write). Copied
 * internally; applied by savestate_poll like a normal slot load. */
int savestate_request_load_blob_protocol(const void* data, size_t size);
/* The same, for a replay anchor: no load toast and no input guard. */
int savestate_request_load_blob_quiet(const void* data, size_t size);
/* Read a state in place and stage a quiet load, with no slot file writes. */
int savestate_request_load_file_quiet(const char* path);
/* Replay anchor: save the machine to memory at the next safe boundary and
 * reload it quietly. take: 1 = *data (malloc'd; the caller frees it) holds
 * the state and the reload is done, -1 = failed, 0 = pending. */
int savestate_request_anchor(void);
/* Card bytes/mask are captured at the same safe boundary as the anchor. */
int savestate_take_anchor(uint8_t** data, size_t* size, uint8_t* cards, uint32_t* mask);

/* 1 while a staged save/load has not yet been consumed by savestate_poll. */
int savestate_pending(void);

/* Read-only hot-path hint for interrupt maintenance. Updated with staged
 * requests; actual execution still passes every savestate_poll safety gate. */
extern int g_psx_savestate_pending;

/* Machine-readable lifecycle receipt for deterministic debug harnesses. */
void savestate_status_json(char* buf, size_t cap);
typedef struct PSXSavestateStatus {
    uint32_t generation;
    int pending, last_ok, last_load, last_slot;
} PSXSavestateStatus;
void savestate_get_status(PSXSavestateStatus* out);

/* 1 once after a successful load restore (before scheduler longjmp). Clears. */
int savestate_take_load_completed(void);

/* 1 once after a staged load failed in savestate_poll (missing/mismatched).
 * Clears. Netplay uses this to abort the load barrier instead of hanging. */
int savestate_take_load_failed(void);

/* 1 once after a staged save failed in savestate_poll (no safe resume PC,
 * I/O error, etc.). Clears. Netplay aborts SAVE coord instead of transferring
 * a stale/null-PC .pst. */
int savestate_take_save_failed(void);

/* Resume PC stamped into the last successful slot save (0 if none / failed). */
uint32_t savestate_last_save_pc(void);

/* Frontend hook (main.cpp): restage VRAM present path after a successful load. */
void psx_frontend_on_savestate_loaded(void);
/* Rollback snap apply: depth24 hold clear + restage without FMV cutover thrash. */
void psx_frontend_on_rb_snap_loaded(void);

/* Frontend hook (main.cpp): host OSD toast after a user save/load settles.
 * is_load: 0 = save, 1 = load. slot is 0-based. ok: 1 on success. */
void psx_frontend_on_savestate_notify(int is_load, int slot, int ok);
/* Frontend hook (main.cpp): a user save/load was refused before it was staged
 * (so no notify follows). `reason` is short, plain text for the OSD. */
void psx_frontend_on_savestate_refused(int is_load, int slot, const char *reason);
/* Frontend hook (main.cpp): a staged user save/load has to wait, for example
 * for the end of a memory card write. The notify follows when it is done. */
void psx_frontend_on_savestate_waiting(int is_load, int slot, const char *reason);

/* Called every block from psx_check_interrupts (in_exception == 0). If a save is
 * pending, serialize with cpu->pc = resume_pc; if a load is pending, restore and
 * longjmp to the scheduler (never returns in that case). Near-free when idle. */
void savestate_poll(CPUState* cpu, uint32_t resume_pc);
/* Host request latch for the IRQ maintenance fast paths. Read-only outside
 * savestate.c: a staged request must not wait thousands of quiet block edges. */
extern int g_psx_savestate_pending;

#ifdef __cplusplus
}
#endif

#endif /* PSX_SAVESTATE_H */
