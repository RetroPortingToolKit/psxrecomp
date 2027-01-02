#ifndef PSXRECOMP_MEMCARD_H
#define PSXRECOMP_MEMCARD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MEMCARD_SIZE         (128 * 1024)   /* 128KB per card */
#define MEMCARD_SECTOR_SIZE  128
#define MEMCARD_SECTORS      1024
#define MEMCARD_TEST_SECTOR  63             /* written to test a card; holds nothing */
#define MEMCARD_EXTENSION_MAX 131072u
#define MEMCARD_PATH_MAX     4096           /* longer names are refused, never cut */

/* Optional game-owned metadata after the standard 128KiB image. The serial
 * device and raw export see only the standard image. A missing codec preserves
 * a loaded opaque tail unchanged; its title-specific binding may become stale.
 * Callbacks run on the emulation thread and must not re-enter card I/O.
 * load: zero accepts, negative blocks flushing until a successful reload.
 * save: return tail byte count (zero = raw card), negative aborts the flush.
 * Both callbacks are required. Reset before each mod session's activation.
 * Selecting a codec blocks existing cards until initialization/reload has
 * successfully validated them with that codec's load callback.
 * The codec must define native save fallback, slot identity and restore policy;
 * this transport cannot infer those from an opaque tail. */
typedef int (*MemcardExtensionLoad)(int card, const uint8_t* base,
                                  const uint8_t* tail, uint32_t tail_size);
typedef int (*MemcardExtensionSave)(int card, const uint8_t* base,
                                  uint8_t* tail, uint32_t capacity);
void memcard_set_extension_codec(MemcardExtensionLoad load,
                                MemcardExtensionSave save);
/* Register codecs during activation. Extended-card transport is offline-only. */
int memcard_extension_codec_active(void);
/* Last attempted disk flush: 0 success, -1 I/O failure, -2 extension rejected.
 * On failure the card stays dirty and the original file stays intact. */
int memcard_last_flush_result(int card);

/* Initialize memcard subsystem. dir = directory for .mcd files (can be NULL).
 * Loads (or formats+creates) card1.mcd / card2.mcd in `dir` for both slots. */
void memcard_init(const char* dir);

/* Per-slot configuration for memcard_init_slots(). */
typedef struct {
    const char* path;     /* explicit .mcd path; NULL => derive <dir>/card<N>.mcd */
    int         enabled;  /* 0 => slot is empty (no card inserted, never present) */
} MemcardSlotConfig;

/* Initialize memcard subsystem with per-slot paths + enable flags. A disabled
 * slot is left absent (memcard_is_present() returns 0, SIO reports no device).
 * An enabled slot loads its file, or formats+creates it if missing. `dir` is
 * only used to derive default paths for slots whose path is NULL. */
void memcard_init_slots(const char* dir, const MemcardSlotConfig slots[2]);

/* Why an enabled slot was left empty by the last init. The file, when there is
 * one, is as it was: a card is only created where there is no file or an empty one. */
typedef enum {
    MEMCARD_PROBLEM_NONE = 0,
    MEMCARD_PROBLEM_UNREADABLE,     /* there is a file, but it does not open */
    MEMCARD_PROBLEM_SIZE,           /* the file is smaller than a card */
    MEMCARD_PROBLEM_NOT_CREATED,    /* no card yet, and none could be made */
    MEMCARD_PROBLEM_PATH_TOO_LONG
} MemcardProblem;
MemcardProblem memcard_slot_problem(int card);

/* Stateless on-disk introspection (used by the launcher before boot). Parses a
 * .mcd file's directory frames without touching the live card array. */
typedef struct {
    int       exists;        /* file present and readable */
    int       valid;         /* complete 128KB base and "MC" magic in frame 0 */
    int       used_blocks;   /* directory frames in use (0..15) */
    int       total_blocks;  /* always 15 */
    uint8_t   block_used[15];/* per-block: 1 = occupied, 0 = free */
    long long mtime;         /* file mtime (unix seconds); 0 if unknown */
    long long size_bytes;    /* on-disk file size */
} MemcardSummary;

/* Parse `path` into `out`. Returns 0 always (out->exists/valid report failure).
 * Returns -1 only for a NULL argument. */
int memcard_summary_path(const char* path, MemcardSummary* out);

/* Write a freshly formatted (blank) 128KB card image to `path`, creating or
 * overwriting it. Returns 0 on success, -1 on I/O failure. */
int memcard_format_file(const char* path);

/* Read/write 128-byte sectors */
int memcard_read_sector(int card, int sector, uint8_t* buf);
int memcard_write_sector(int card, int sector, const uint8_t* buf);

/* Whole single-block files on ordinary, intact cards. Exact zero-padded
 * directory names. Read returns 1 for a match, 0 if absent, -1 on error.
 * A zero-length read tests existence. Store returns 0 only after publishing
 * the new card and extension together (memory only during replay). */
#define MEMCARD_BLOCK_BYTES 8192
int memcard_block_files_supported(int card);
int memcard_read_block_file(int card, const uint8_t name[20], uint8_t *dst, uint32_t count);
int memcard_store_block_file(int card, const uint8_t name[20], const uint8_t *data);

/* Flush pending writes to disk */
/* Store now if anything is not in the file yet, and return once it is. */
void memcard_flush(int card);
void memcard_flush_all(void);
/* memcard_flush_all for an exit handler. 0: a signal stopped this thread inside
 * the card code, nothing was stored and no other call here may follow. */
int memcard_flush_at_exit(void);
/* For the game's own sector writes: copy the card and its tail now, and store
 * the newest copy in the background once the writes pause (250 ms) or have
 * gone on for 3 s. memcard_last_flush_result is then 0 for "accepted"; a tail
 * the codec rejects is still refused at once. After a store that failed, each
 * write is stored at once again and answered with its real result, until one
 * works. Every other call here waits for the copy to land first. */
void memcard_flush_deferred(int card);
/* Once per VBlank, emulation thread: a card (0 or 1) whose background store
 * failed and has not been made good since, each failure once, or -1. *path is
 * the file, until the next call. The card stays dirty and the next flush tries
 * again. */
int memcard_store_poll(const char **path);
typedef struct {
    uint32_t sectors;          /* guest sector writes accepted                */
    uint32_t stores;           /* background file stores, failed ones included */
    uint32_t skipped;          /* sector writes that needed no store of their own */
    uint32_t failures;
    uint32_t waiting_sectors;  /* in the copy, as of the last sector write     */
    uint32_t last_sectors, most_sectors;   /* in one store                     */
    uint32_t waits;            /* callers that had to wait for a store         */
    uint64_t wait_ms;
} MemcardStoreStats;
void memcard_store_stats(MemcardStoreStats *out);

/* Check if card is present */
int memcard_is_present(int card);

/* Debug accessors: file path used for slot, magic at offset 0..1, total bytes loaded.
 * Returns 0 on success, -1 if slot index is out of range. */
int memcard_debug_info(int card, const char **path_out,
                       uint8_t magic_out[2], int *present_out,
                       int *dirty_out);

/* Copy raw bytes out of the in-memory card image. Used by the debug server
 * to verify that what the runtime loaded matches the on-disk file.
 * Returns the number of bytes copied (0 if slot empty / range invalid). */
int memcard_debug_read_buffer(int card, uint32_t offset, uint32_t len,
                              uint8_t *dst);

/* Export / import a full 128KB card image (present cards only for export).
 * import marks dirty and flushes to the bound filepath, but refuses a slot with
 * a memcard_slot_problem(). Returns 0 on success. */
int memcard_export_raw(int card, uint8_t *dst);
int memcard_import_raw(int card, const uint8_t *src);

/* Redirect on-disk paths for both slots (e.g. guest netplay sandbox) without
 * reloading RAM. Subsequent flushes write to the new paths. Returns 0, or -1
 * when a name does not fit: that card then has no file. */
int memcard_rebind_dir(const char *dir);

/* Restore explicit per-slot filepaths (from a prior snapshot). NULL path skips. */
int memcard_rebind_paths(const char *path0, const char *path1);

/* Rebind ONE slot's on-disk path without touching RAM. An empty/NULL path
 * unbinds the slot (no file, not present) — the way to put back a slot the
 * player had disabled after a sandbox bound it. Returns 0, -1 on bad slot or
 * when the name does not fit (the slot is then unbound). */
int memcard_rebind_path(int card, const char *path);

/* Reload in-memory images from the currently bound filepaths (0 = ok). */
int memcard_reload_bound(void);

/* Replay playback: the guest sees `images` (two MEMCARD_SIZE images, slot
 * order; bit n of `mask` inserts card n+1) and its writes stay in memory.
 * The player's cards are flushed first and come back, untouched, with
 * memcard_replay_end. While a replay holds the cards, init, rebind and reload
 * leave them alone. Refused (-1) when an extended-card codec or a card's
 * extension data is active, since a raw image would drop it. */
int memcard_replay_supported(void);
int memcard_replay_begin(const uint8_t *images, uint32_t mask);
void memcard_replay_end(void);

#ifdef __cplusplus
}
#endif

#endif /* PSXRECOMP_MEMCARD_H */
