/*
 * memcard.c -- PS1 memory card image I/O
 *
 * 128KB per card, organized as 1024 sectors of 128 bytes each.
 * Stored as raw .mcd files on disk.
 *
 * Pure hardware simulation. No BIOS state, no HLE, no stubs.
 *
 * Ported from v3 with audit:
 *   - Removed all fprintf (CLAUDE.md rule #3)
 *   - No BIOS manipulation found (clean)
 *   - No fake events found (clean)
 */

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "memcard.h"
#include <recomp_persistence/atomic_file.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

#define MAX_CARDS 2

typedef struct {
    uint8_t data[MEMCARD_SIZE];
    char filepath[MEMCARD_PATH_MAX];
    int present;
    int dirty;
    uint8_t* extension;
    uint32_t extension_size;
    int extension_read_failed;
    int extension_codec_failed;
    int flush_result;
    int store_failed;   /* the last file store failed: store at once, and tell the game */
    MemcardProblem problem;
} MemCard;

static MemCard cards[MAX_CARDS];
static MemcardExtensionLoad extension_load;
static MemcardExtensionSave extension_save;
/* Replay playback: the player's cards, put back by memcard_replay_end. */
static MemCard player_cards[MAX_CARDS];
static int replay_active;

static void settle(int card);

void memcard_set_extension_codec(MemcardExtensionLoad load,
                                MemcardExtensionSave save) {
    for (int i = 0; i < MAX_CARDS; ++i) settle(i);
    extension_load = load && save ? load : NULL;
    extension_save = load && save ? save : NULL;
    /* A newly selected codec has not validated any currently mounted card.
     * Registration must not turn a rejected load into permission to encode.
     * Session initialization/reload runs the loader before publication. */
    for (int i = 0; i < MAX_CARDS; ++i)
        cards[i].extension_codec_failed = extension_load && cards[i].present;
}

int memcard_last_flush_result(int card) {
    return card >= 0 && card < MAX_CARDS ? cards[card].flush_result : -1;
}

MemcardProblem memcard_slot_problem(int card) {
    return card >= 0 && card < MAX_CARDS ? cards[card].problem : MEMCARD_PROBLEM_NONE;
}

int memcard_extension_codec_active(void) {
    return extension_load != NULL && extension_save != NULL;
}

static void discard_extension(MemCard* card) {
    free(card->extension);
    card->extension = NULL;
    card->extension_size = 0;
    card->extension_read_failed = card->extension_codec_failed = 0;
}

static void notify_extension_load(int card) {
    MemCard* c = &cards[card];
    c->extension_codec_failed = extension_load &&
        extension_load(card, c->data, c->extension, c->extension_size) < 0;
}

/* Read one extra byte to distinguish an exactly bounded tail from overflow.
 * Overflow/allocation/read failures block publication, rather than truncating
 * bytes that the device cannot see but the owning game still needs. */
static int load_card_image(int card, FILE* f) {
    MemCard* c = &cards[card];
    int first;
    discard_extension(c);
    if (fread(c->data, 1, MEMCARD_SIZE, f) != MEMCARD_SIZE) return -1;
    first = fgetc(f);
    if (first != EOF) {
        c->extension = (uint8_t*)malloc(MEMCARD_EXTENSION_MAX + 1u);
        if (!c->extension) { c->extension_read_failed = 1; return 0; }
        c->extension[0] = (uint8_t)first;
        size_t count = 1u + fread(c->extension + 1, 1, MEMCARD_EXTENSION_MAX, f);
        if (count > MEMCARD_EXTENSION_MAX || ferror(f)) {
            discard_extension(c);
            c->extension_read_failed = 1;
            return 0;
        }
        c->extension_size = (uint32_t)count;
    } else if (ferror(f)) {
        c->extension_read_failed = 1;
        return 0;
    }
    notify_extension_load(card);
    return 0;
}

/* Base and tail as one allocation, as they are at this moment. */
static uint8_t* card_image(const MemCard* c, const uint8_t* tail, uint32_t size) {
    if (size && !tail) return NULL;
    if ((size_t)size > SIZE_MAX - MEMCARD_SIZE) return NULL;
    uint8_t* image = (uint8_t*)malloc(MEMCARD_SIZE + (size_t)size);
    if (!image) return NULL;
    memcpy(image, c->data, MEMCARD_SIZE);
    if (size) memcpy(image + MEMCARD_SIZE, tail, size);
    return image;
}

/* Publish base and tail together. The exclusive temporary is beside the card,
 * so rename never crosses filesystems. Failed writes never replace the card. */
static int publish_card(const MemCard* c, const uint8_t* tail, uint32_t size) {
    uint8_t* image = card_image(c, tail, size);
    if (!image) return -1;
    const int ok = recomp_atomic_file_store(c->filepath, image, MEMCARD_SIZE + (size_t)size);
    free(image);
    return ok ? 0 : -1;
}

/* ---- the game's own writes, stored by a background thread -----------------
 * A save is 64 sectors or more, and each one used to replace the whole card
 * file while the game stood still. memcard_flush_deferred() copies the card
 * and its tail at each sector, as they are then, and only the newest copy is
 * stored: one file store for the run of sectors.
 *
 * `waiting` is that newest copy. The thread takes it once the writes pause
 * (STORE_IDLE_MS) or have gone on for STORE_LIMIT_MS, or at once when `urgent`
 * is set; `storing` is the one it holds. One thread stores one copy at a time,
 * so an older one never lands after a newer one. `finished` is the result for
 * the emulation thread, which alone touches MemCard.
 *
 * Everything else that reads, replaces or rebinds a card or its file calls
 * settle() (or wait_stored()) first, and then sees what it always saw. */

/* Sectors of one save follow each other within about 40 ms, and a block takes
 * under 3 s (15 blocks in under 40 s, see CARD_WRITE_PAUSE_CYCLES in sio.c). */
#define STORE_IDLE_MS  250u
#define STORE_LIMIT_MS 3000u

typedef struct {
    uint8_t* image;          /* NULL: none */
    size_t size;
    int coded;               /* the tail came from the extension codec */
    uint32_t sectors;        /* guest sector writes since the last store */
    uint64_t first_ms, last_ms;
    char path[MEMCARD_PATH_MAX];
} CardCopy;
typedef struct {
    CardCopy waiting, finished;
    int finished_result;     /* of `finished`: 0 or -1 */
    int storing, urgent;
} CardStore;

static CardStore stores[MAX_CARDS];   /* under store_lock */
static MemcardStoreStats store_stats;
static enum { STORE_THREAD_NONE, STORE_THREAD_RUNS, STORE_THREAD_REFUSED } store_thread;
/* Emulation thread: the file a store failed on, until the caller of
 * memcard_store_poll is told or a later store reaches that same file. */
static char failed_path[MAX_CARDS][MEMCARD_PATH_MAX];

#ifdef _WIN32
static SRWLOCK store_mutex = SRWLOCK_INIT;
static CONDITION_VARIABLE store_changed = CONDITION_VARIABLE_INIT;
static void store_lock(void) { AcquireSRWLockExclusive(&store_mutex); }
static int store_try_lock(void) { return TryAcquireSRWLockExclusive(&store_mutex) != 0; }
static void store_unlock(void) { ReleaseSRWLockExclusive(&store_mutex); }
static void store_wake(void) { WakeAllConditionVariable(&store_changed); }
static void store_wait(uint32_t ms) {
    SleepConditionVariableSRW(&store_changed, &store_mutex, ms ? ms : INFINITE, 0);
}
static uint64_t store_now_ms(void) { return GetTickCount64(); }
static void store_sleep_ms(unsigned ms) { Sleep(ms); }
#else
static pthread_mutex_t store_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t store_changed = PTHREAD_COND_INITIALIZER;
static void store_lock(void) { pthread_mutex_lock(&store_mutex); }
static int store_try_lock(void) { return pthread_mutex_trylock(&store_mutex) == 0; }
static void store_unlock(void) { pthread_mutex_unlock(&store_mutex); }
static void store_wake(void) { pthread_cond_broadcast(&store_changed); }
static void store_wait(uint32_t ms) {
    if (!ms) { pthread_cond_wait(&store_changed, &store_mutex); return; }
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += (long)(ms % 1000u) * 1000000L;
    until.tv_sec += (time_t)(ms / 1000u) + until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
    pthread_cond_timedwait(&store_changed, &store_mutex, &until);
}
static uint64_t store_now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u;
}
static void store_sleep_ms(unsigned ms) {
    const struct timespec pause = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    nanosleep(&pause, NULL);
}
#endif

static int copy_due(const CardStore* s, uint64_t now) {
    return s->waiting.image && (s->urgent || now - s->waiting.last_ms >= STORE_IDLE_MS ||
                                now - s->waiting.first_ms >= STORE_LIMIT_MS);
}

/* Store the waiting copy. Called and returns with the lock held, which is let
 * go while the file is written. */
static void store_waiting(CardStore* s) {
    CardCopy copy = s->waiting;
    s->waiting.image = NULL;
    s->waiting.sectors = 0;
    s->storing = 1;
    store_unlock();
    const int ok = recomp_atomic_file_store(copy.path, copy.image, copy.size);
    store_lock();
    s->storing = 0;
    s->urgent = 0;
    free(s->finished.image);
    s->finished = copy;
    s->finished_result = ok ? 0 : -1;
    ++store_stats.stores;
    if (!ok) ++store_stats.failures;
    store_stats.last_sectors = copy.sectors;
    if (copy.sectors > store_stats.most_sectors) store_stats.most_sectors = copy.sectors;
    store_wake();
}

static void store_loop(void) {
    store_lock();
    for (;;) {
        const uint64_t now = store_now_ms();
        int any = 0;
        CardStore* due = NULL;
        for (int i = 0; i < MAX_CARDS; ++i) {
            any |= stores[i].waiting.image != NULL;
            if (copy_due(&stores[i], now) &&
                (!due || stores[i].waiting.last_ms < due->waiting.last_ms)) due = &stores[i];
        }
        if (due) store_waiting(due);
        else store_wait(any ? 50u : 0u);
    }
}
#ifdef _WIN32
static unsigned __stdcall store_main(void* arg) { (void)arg; store_loop(); return 0; }
static int start_store_thread(void) {
    const uintptr_t thread = _beginthreadex(NULL, 0, store_main, NULL, 0, NULL);
    if (!thread) return 0;
    CloseHandle((HANDLE)thread);
    return 1;
}
#else
static void* store_main(void* arg) { (void)arg; store_loop(); return NULL; }
static int start_store_thread(void) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, store_main, NULL) != 0) return 0;
    pthread_detach(thread);
    return 1;
}
#endif

/* Return once no copy of this card is waiting or being stored. */
static void wait_stored(int card) {
    CardStore* s = &stores[card];
    store_lock();
    if (s->waiting.image || s->storing) {
        const uint64_t start = store_now_ms();
        ++store_stats.waits;
        while (s->waiting.image || s->storing) {
            if (store_thread != STORE_THREAD_RUNS) { store_waiting(s); continue; }
            s->urgent = 1;
            store_wake();
            store_wait(50u);
        }
        store_stats.wait_ms += store_now_ms() - start;
    }
    store_unlock();
}

/* Emulation thread: take the result of a finished store into the card, as the
 * store itself used to. A failed one leaves the card dirty for the next flush,
 * unless a newer copy is already on its way. */
static void collect(int card) {
    CardStore* s = &stores[card];
    MemCard* c = &cards[card];
    store_lock();
    CardCopy copy = s->finished;
    const int result = s->finished_result;
    const int newer = s->waiting.image || s->storing;
    s->finished.image = NULL;
    store_unlock();
    if (!copy.image) return;
    c->store_failed = result != 0;
    if (result != 0) {
        memcpy(failed_path[card], copy.path, sizeof copy.path);
        c->flush_result = -1;
        if (!newer) c->dirty = 1;
        free(copy.image);
        return;
    }
    if (c->flush_result == -1) c->flush_result = 0;   /* an earlier store's */
    if (strcmp(failed_path[card], copy.path) == 0) failed_path[card][0] = '\0';
    if (copy.coded) {
        const uint32_t size = (uint32_t)(copy.size - MEMCARD_SIZE);
        uint8_t* tail = size ? (uint8_t*)malloc(size) : NULL;
        if (tail) memcpy(tail, copy.image + MEMCARD_SIZE, size);
        if (tail || !size) {
            free(c->extension);
            c->extension = tail;
            c->extension_size = size;
        }
    }
    free(copy.image);
}

static void settle(int card) {
    wait_stored(card);
    collect(card);
}

/* XOR checksum of bytes 0x00-0x7E, stored at 0x7F. */
static uint8_t frame_checksum(const uint8_t *frame) {
    uint8_t xor_val = 0;
    for (int i = 0; i < 127; i++)
        xor_val ^= frame[i];
    return xor_val;
}

/* Format a 128KB card image to match a real PS1 blank card.
 * Layout per PSX-SPX controllersandmemorycards, "Memory Card Data Format":
 * header frame, directory frames (free A0h, next FFFFh), broken sector
 * list (FFFFFFFFh = none) and the write test frame 63. */
static void memcard_format(uint8_t *data) {
    memset(data, 0xFF, MEMCARD_SIZE);

    /* Frame 0: Header ("MC" magic) */
    memset(&data[0], 0x00, 128);
    data[0] = 'M';
    data[1] = 'C';
    data[0x7F] = frame_checksum(&data[0]);

    /* Frames 1-15: Directory entries (all free) */
    for (int s = 1; s <= 15; s++) {
        int off = s * 128;
        memset(&data[off], 0x00, 128);
        data[off + 0] = 0xA0;  /* status: free/available */
        data[off + 8] = 0xFF;  /* next block pointer = none */
        data[off + 9] = 0xFF;
        data[off + 0x7F] = frame_checksum(&data[off]);
    }

    /* Frames 16-35: Broken sector list (no broken sectors) */
    for (int s = 16; s <= 35; s++) {
        int off = s * 128;
        memset(&data[off], 0x00, 128);
        data[off + 0] = 0xFF;
        data[off + 1] = 0xFF;
        data[off + 2] = 0xFF;
        data[off + 3] = 0xFF;
        data[off + 8] = 0xFF;
        data[off + 9] = 0xFF;
        data[off + 0x7F] = frame_checksum(&data[off]);
    }

    /* Frames 36-62: Broken sector replacement data + unused */
    for (int s = 36; s <= 62; s++) {
        memset(&data[s * 128], 0x00, 128);
    }

    /* Frame 63: Write test frame (copy of frame 0) */
    memcpy(&data[63 * 128], &data[0], 128);
}

/* mkdir -p: create each path component (guest sandbox is <memcard>/netplay). */
static void memcard_ensure_dir(const char* dir) {
    char tmp[MEMCARD_PATH_MAX];
    size_t len;
    size_t i;
    if (!dir || !dir[0]) return;
    len = strlen(dir);
    if (len >= sizeof(tmp)) return;
    memcpy(tmp, dir, len + 1);
    while (len > 1 && (tmp[len - 1] == '/' || tmp[len - 1] == '\\')) {
        tmp[--len] = '\0';
    }
    for (i = 1; i < len; i++) {
        if (tmp[i] == '/' || tmp[i] == '\\') {
#ifdef _WIN32
            if (i == 2 && tmp[1] == ':')
                continue;
#endif
            tmp[i] = '\0';
#ifdef _WIN32
            (void)_mkdir(tmp);
#else
            (void)mkdir(tmp, 0755);
#endif
            tmp[i] = '/';
        }
    }
#ifdef _WIN32
    (void)_mkdir(tmp);
#else
    (void)mkdir(tmp, 0755);
#endif
}

/* The slot's file: `path`, or the usual name in `dir`. A name that does not fit
 * leaves the slot without a file, since a cut one would name another. */
static int bind_file(MemCard* c, const char* path, const char* dir) {
    c->problem = MEMCARD_PROBLEM_NONE;
    const int n = path && path[0]
        ? snprintf(c->filepath, sizeof(c->filepath), "%s", path)
        : snprintf(c->filepath, sizeof(c->filepath), "%s/card%d.mcd", dir, (int)(c - cards) + 1);
    if (n > 0 && (size_t)n < sizeof(c->filepath)) return 0;
    c->filepath[0] = '\0';
    return -1;
}

/* Open a card's file for reading. `missing` is set only when there is no such
 * file. One that another program (a backup, a virus scanner) holds for a moment
 * is tried again. */
static FILE* open_card(const char* path, int* missing) {
    for (int tries = 0;; ++tries) {
        errno = 0;
        FILE* f = fopen(path, "rb");
        *missing = !f && (errno == ENOENT || errno == ENOTDIR);
        if (f || *missing || tries == 10) return f;
#ifdef _WIN32
        Sleep(20);
#else
        const struct timespec pause = { 0, 20 * 1000 * 1000 };
        nanosleep(&pause, NULL);
#endif
    }
}

void memcard_init_slots(const char* dir, const MemcardSlotConfig slots[2]) {
    if (replay_active) return;
    for (int i = 0; i < MAX_CARDS; ++i) { settle(i); discard_extension(&cards[i]); }
    memset(cards, 0, sizeof(cards));
    memcard_ensure_dir(dir);

    for (int i = 0; i < MAX_CARDS; i++) {
        cards[i].present = 0;
        cards[i].dirty = 0;

        const int enabled = slots ? slots[i].enabled : 1;
        const char* path  = slots ? slots[i].path : NULL;
        if (!enabled) continue;  /* slot empty: no card inserted */

        if (!(path && path[0]) && !dir)
            continue;  /* no path and no dir: cannot resolve a file */
        if (bind_file(&cards[i], path, dir) != 0) {
            cards[i].problem = MEMCARD_PROBLEM_PATH_TOO_LONG;
            continue;
        }

        int missing;
        FILE* f = open_card(cards[i].filepath, &missing);
        if (f) {
            if (load_card_image(i, f) == 0)
                cards[i].present = 1;
            else if (ferror(f))
                cards[i].problem = MEMCARD_PROBLEM_UNREADABLE;
            else if (fseek(f, 0, SEEK_END) == 0 && ftell(f) == 0)
                missing = 1;   /* no bytes, so no saves: a first write that was cut off */
            else
                cards[i].problem = MEMCARD_PROBLEM_SIZE;
            fclose(f);
        }
        if (cards[i].present) continue;
        if (missing) {
            memcard_format(cards[i].data);
            if (publish_card(&cards[i], NULL, 0) == 0) {
                cards[i].present = 1;
                notify_extension_load(i);
            } else {
                cards[i].problem = MEMCARD_PROBLEM_NOT_CREATED;
            }
        } else if (!f) {
            cards[i].problem = MEMCARD_PROBLEM_UNREADABLE;
        }
    }
}

void memcard_init(const char* dir) {
    const MemcardSlotConfig both[2] = { { NULL, 1 }, { NULL, 1 } };
    memcard_init_slots(dir, both);
}

/* These two take a path, which may be a bound card's: its last copy lands first. */
int memcard_format_file(const char* path) {
    if (!path || !path[0]) return -1;
    for (int i = 0; i < MAX_CARDS; ++i) wait_stored(i);
    uint8_t* data = (uint8_t*)malloc(MEMCARD_SIZE);
    if (!data) return -1;
    memcard_format(data);
    const int ok = recomp_atomic_file_store(path, data, MEMCARD_SIZE);
    free(data);
    return ok ? 0 : -1;
}

int memcard_summary_path(const char* path, MemcardSummary* out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->total_blocks = 15;
    if (!path || !path[0]) return 0;
    for (int i = 0; i < MAX_CARDS; ++i) wait_stored(i);

    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    out->exists = 1;

    uint8_t* data = (uint8_t*)malloc(MEMCARD_SIZE);
    if (!data) { fclose(f); return 0; }
    size_t n = fread(data, 1, MEMCARD_SIZE, f);
    fclose(f);
    out->size_bytes = (long long)n;

    if (n == MEMCARD_SIZE && data[0] == 'M' && data[1] == 'C') {
        out->valid = 1;
        /* Directory frames 1..15: byte 0 is the block-allocation status.
         * 0xA0 = free; 0x51/0x52/0x53 = occupied (first/middle/last). */
        for (int s = 1; s <= 15; s++) {
            const uint8_t status = data[s * 128];
            const int used = ((status & 0xF0) == 0x50);
            out->block_used[s - 1] = (uint8_t)(used ? 1 : 0);
            if (used) out->used_blocks++;
        }
    }
    free(data);

#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path, &st) == 0) {
        out->mtime = (long long)st.st_mtime;
        out->size_bytes = (long long)st.st_size;
    }
#else
    struct stat st;
    if (stat(path, &st) == 0) {
        out->mtime = (long long)st.st_mtime;
        out->size_bytes = (long long)st.st_size;
    }
#endif
    return 0;
}

int memcard_read_sector(int card, int sector, uint8_t* buf) {
    if (card < 0 || card >= MAX_CARDS) return -1;
    if (!cards[card].present) return -1;
    if (sector < 0 || sector >= MEMCARD_SECTORS) return -1;

    memcpy(buf, cards[card].data + sector * MEMCARD_SECTOR_SIZE, MEMCARD_SECTOR_SIZE);
    return 0;
}

int memcard_write_sector(int card, int sector, const uint8_t* buf) {
    if (card < 0 || card >= MAX_CARDS) return -1;
    if (!cards[card].present) return -1;
    if (sector < 0 || sector >= MEMCARD_SECTORS) return -1;

    memcpy(cards[card].data + sector * MEMCARD_SECTOR_SIZE, buf, MEMCARD_SECTOR_SIZE);
    cards[card].dirty = 1;
    return 0;
}

/* The tail that belongs to the card as it is now. *updated is the codec's own
 * buffer, the caller's to keep or free. 0, or a flush result. */
static int current_tail(int card, const uint8_t** tail, uint32_t* size, uint8_t** updated) {
    MemCard* c = &cards[card];
    *updated = NULL;
    *tail = c->extension;
    *size = c->extension_size;
    if (c->extension_read_failed || c->extension_codec_failed) return -2;
    if (!extension_save) return 0;
    uint8_t* made = (uint8_t*)malloc(MEMCARD_EXTENSION_MAX);
    if (!made) return -1;
    int count = extension_save(card, c->data, made, MEMCARD_EXTENSION_MAX);
    if (count < 0 || (uint32_t)count > MEMCARD_EXTENSION_MAX) {
        free(made);
        return -2;
    }
    *tail = *updated = made;
    *size = (uint32_t)count;
    return 0;
}

void memcard_flush(int card) {
    if (card < 0 || card >= MAX_CARDS) return;
    settle(card);
    if (!cards[card].dirty) return;
    if (cards[card].filepath[0] == '\0') return;

    MemCard* c = &cards[card];
    uint8_t* updated;
    const uint8_t* tail;
    uint32_t size;
    c->flush_result = current_tail(card, &tail, &size, &updated);
    if (c->flush_result != 0) return;
    c->flush_result = publish_card(c, tail, size);
    c->store_failed = c->flush_result != 0;
    if (c->flush_result == 0) {
        if (strcmp(failed_path[card], c->filepath) == 0) failed_path[card][0] = '\0';
        c->dirty = 0;
        if (updated) {
            free(c->extension);
            c->extension = updated;
            c->extension_size = size;
            updated = NULL;
        }
    }
    free(updated);
}

void memcard_flush_deferred(int card) {
    if (card < 0 || card >= MAX_CARDS) return;
    MemCard* c = &cards[card];
    if (!c->dirty || c->filepath[0] == '\0') return;
    collect(card);
    /* The file did not take the last store: store now, so that the game gets
     * the true answer for this sector, until a store works again. */
    if (c->store_failed) { memcard_flush(card); return; }

    uint8_t* updated;
    const uint8_t* tail;
    uint32_t size;
    c->flush_result = current_tail(card, &tail, &size, &updated);
    if (c->flush_result != 0) return;
    uint8_t* image = card_image(c, tail, size);
    const int coded = updated != NULL;
    free(updated);
    if (!image) { c->flush_result = -1; return; }

    store_lock();
    if (store_thread == STORE_THREAD_NONE)
        store_thread = start_store_thread() ? STORE_THREAD_RUNS : STORE_THREAD_REFUSED;
    CardCopy* w = &stores[card].waiting;
    const uint64_t now = store_now_ms();
    const int first = w->image == NULL;
    if (first) w->first_ms = now;
    else ++store_stats.skipped;
    free(w->image);
    w->image = image;
    w->size = MEMCARD_SIZE + (size_t)size;
    w->coded = coded;
    w->last_ms = now;
    ++w->sectors;
    ++store_stats.sectors;
    memcpy(w->path, c->filepath, sizeof w->path);
    store_stats.waiting_sectors = w->sectors;
    if (first) store_wake();   /* the thread then looks again by itself */
    store_unlock();
    c->dirty = 0;
}

int memcard_store_poll(const char** path) {
    static char told[MEMCARD_PATH_MAX];
    for (int i = 0; i < MAX_CARDS; ++i) {
        store_lock();
        /* No thread in this process: the run of sectors ends here instead. */
        if (store_thread == STORE_THREAD_REFUSED && copy_due(&stores[i], store_now_ms()))
            store_waiting(&stores[i]);
        const int finished = stores[i].finished.image != NULL;
        store_unlock();
        if (finished) collect(i);
    }
    for (int i = 0; i < MAX_CARDS; ++i) {
        if (!failed_path[i][0]) continue;
        memcpy(told, failed_path[i], sizeof told);
        failed_path[i][0] = '\0';
        if (path) *path = told;
        return i;
    }
    return -1;
}

void memcard_store_stats(MemcardStoreStats* out) {
    if (!out) return;
    store_lock();
    *out = store_stats;
    store_unlock();
}

int memcard_block_files_supported(int card) {
    if (card < 0 || card >= MAX_CARDS || !cards[card].present) return 0;
    const uint8_t *base = cards[card].data;
    if (base[0] != 'M' || base[1] != 'C' || frame_checksum(base) != base[127]) return 0;
    for (int i = 1; i <= 15; ++i) {
        const uint8_t *p = base + i * MEMCARD_SECTOR_SIZE;
        if (frame_checksum(p) != p[127] || p[1] || p[2] || p[3]) return 0;
        if (p[0] >= 0xa0 && p[0] <= 0xa3) continue;
        /* Leave chained files and unusual layouts to the BIOS. */
        if (p[0] != 0x51 || p[4] || p[5] != 0x20 || p[6] || p[7] ||
            p[8] != 0xff || p[9] != 0xff || !p[10]) return 0;
        for (int j = 1; j < i; ++j) {
            const uint8_t *other = base + j * MEMCARD_SECTOR_SIZE;
            if (other[0] == 0x51 && !memcmp(other + 10, p + 10, 20)) return 0;
        }
    }
    for (int i = 16; i < 36; ++i) {
        const uint8_t *p = base + i * MEMCARD_SECTOR_SIZE;
        if (p[0] != 255 || p[1] != 255 || p[2] != 255 || p[3] != 255) return 0;
    }
    return 1;
}

static int find_block_file(const uint8_t *base, const uint8_t name[20], int create) {
    int available = 0;
    for (int i = 1; i <= 15; ++i) {
        const uint8_t *p = base + i * MEMCARD_SECTOR_SIZE;
        if (p[0] == 0x51) {
            if (!memcmp(p + 10, name, 20)) return i;
        } else if (!available) available = i;
    }
    return create ? available : 0;
}

int memcard_read_block_file(int card, const uint8_t name[20], uint8_t *dst, uint32_t count) {
    if (!name || !name[0] || count > MEMCARD_BLOCK_BYTES || (count && !dst) ||
        !memcard_block_files_supported(card)) return -1;
    const uint8_t *base = cards[card].data;
    int block = find_block_file(base, name, 0);
    if (!block) return 0;
    if (count) memcpy(dst, base + block * MEMCARD_BLOCK_BYTES, count);
    return 1;
}

int memcard_store_block_file(int card, const uint8_t name[20], const uint8_t *data) {
    if (!data || !name || !name[0] || !memcard_block_files_supported(card)) return -1;
    MemCard *c = &cards[card];
    settle(card);
    if (!replay_active && (!c->filepath[0] || c->dirty || c->extension_read_failed ||
                           c->extension_codec_failed)) return -1;
    int block = find_block_file(c->data, name, 1);
    if (!block) return -1;
    uint8_t *dir = c->data + block * MEMCARD_SECTOR_SIZE;
    uint8_t *file = c->data + block * MEMCARD_BLOCK_BYTES;
    uint8_t prior_dir[MEMCARD_SECTOR_SIZE], prior_file[MEMCARD_BLOCK_BYTES];
    memcpy(prior_dir, dir, sizeof prior_dir);
    memcpy(prior_file, file, sizeof prior_file);
    if (dir[0] != 0x51) {
        memset(dir, 0, MEMCARD_SECTOR_SIZE);
        dir[0] = 0x51;
        dir[5] = 0x20;
        dir[8] = dir[9] = 0xff;
        memcpy(dir + 10, name, 20);
        dir[127] = frame_checksum(dir);
    }
    memcpy(file, data, MEMCARD_BLOCK_BYTES);
    if (replay_active) return 0;
    c->dirty = 1;
    memcard_flush(card);
    if (!c->flush_result) return 0;
    /* Rebuild codec bindings too, in case encoding succeeded before the
     * file replacement failed. Do not retry a rejected save on shutdown. */
    memcpy(dir, prior_dir, sizeof prior_dir);
    memcpy(file, prior_file, sizeof prior_file);
    c->dirty = 0;
    notify_extension_load(card);
    return c->flush_result;
}

int memcard_flush_at_exit(void) {
    /* A signal can end the process (crash_trace.c) while this very thread
     * holds the lock: then leave instead of hanging. */
    int tries = 200;
    while (!store_try_lock()) {
        if (--tries == 0) return 0;
        store_sleep_ms(10);
    }
    store_unlock();
    memcard_flush_all();
    return 1;
}

void memcard_flush_all(void) {
    for (int i = 0; i < MAX_CARDS; i++) {
        memcard_flush(i);
    }
}

int memcard_is_present(int card) {
    if (card < 0 || card >= MAX_CARDS) return 0;
    return cards[card].present;
}

int memcard_debug_info(int card, const char **path_out,
                       uint8_t magic_out[2], int *present_out,
                       int *dirty_out) {
    if (card < 0 || card >= MAX_CARDS) return -1;
    if (path_out)    *path_out    = cards[card].filepath;
    if (magic_out)   { magic_out[0] = cards[card].data[0];
                       magic_out[1] = cards[card].data[1]; }
    if (present_out) *present_out = cards[card].present;
    if (dirty_out) {
        const CardStore* s = &stores[card];
        store_lock();
        *dirty_out = cards[card].dirty || s->waiting.image || s->storing ||
                     (s->finished.image && s->finished_result != 0);
        store_unlock();
    }
    return 0;
}

int memcard_debug_read_buffer(int card, uint32_t offset, uint32_t len,
                              uint8_t *dst) {
    if (card < 0 || card >= MAX_CARDS) return 0;
    if (!cards[card].present) return 0;
    if (!dst || len == 0) return 0;
    if (offset >= MEMCARD_SIZE) return 0;
    uint32_t avail = (uint32_t)MEMCARD_SIZE - offset;
    if (len > avail) len = avail;
    memcpy(dst, cards[card].data + offset, len);
    return (int)len;
}

int memcard_export_raw(int card, uint8_t *dst) {
    if (card < 0 || card >= MAX_CARDS || !dst) return -1;
    if (!cards[card].present) return -1;
    memcpy(dst, cards[card].data, MEMCARD_SIZE);
    return 0;
}

int memcard_import_raw(int card, const uint8_t *src) {
    if (card < 0 || card >= MAX_CARDS || !src) return -1;
    if (cards[card].filepath[0] == '\0') return -1;
    /* The slot is empty because its file could not be used: leave the file. */
    if (cards[card].problem != MEMCARD_PROBLEM_NONE) return -1;
    settle(card);
    memcpy(cards[card].data, src, MEMCARD_SIZE);
    discard_extension(&cards[card]);
    notify_extension_load(card);
    cards[card].present = 1;
    cards[card].dirty = 1;
    memcard_flush(card);
    return cards[card].flush_result;
}

int memcard_rebind_dir(const char *dir) {
    int i;
    int result = 0;
    if (!dir || !dir[0] || replay_active) return -1;
    memcard_ensure_dir(dir);
    for (i = 0; i < MAX_CARDS; i++) {
        settle(i);
        if (!cards[i].present && cards[i].filepath[0] == '\0')
            continue;
        if (bind_file(&cards[i], NULL, dir) != 0) result = -1;
        /* Force a flush of current RAM into the sandbox path when dirty or
         * when establishing the guest mirror for the first time. */
        cards[i].dirty = 1;
        memcard_flush(i);
    }
    return result;
}

int memcard_rebind_paths(const char *path0, const char *path1) {
    int result = 0;
    if (replay_active) return -1;
    for (int i = 0; i < MAX_CARDS; ++i) settle(i);
    if (path0 && path0[0] && bind_file(&cards[0], path0, NULL) != 0) result = -1;
    if (path1 && path1[0] && bind_file(&cards[1], path1, NULL) != 0) result = -1;
    return result;
}

int memcard_rebind_path(int card, const char *path) {
    if (card < 0 || card >= MAX_CARDS || replay_active) return -1;
    settle(card);
    const int named = path && path[0];
    if (named && bind_file(&cards[card], path, NULL) == 0) {
        /* The first flush must not fail on a missing directory (the host's
         * netplay/ dir does not exist until a guest card is bound there). */
        {
            char dir[sizeof(cards[card].filepath)];
            size_t n;
            snprintf(dir, sizeof(dir), "%s", path);
            n = strlen(dir);
            while (n > 0 && dir[n - 1] != '/' && dir[n - 1] != '\\') --n;
            if (n > 1) {
                dir[n - 1] = '\0';
                memcard_ensure_dir(dir);
            }
        }
        return 0;
    }
    cards[card].filepath[0] = '\0';
    cards[card].present = 0;
    cards[card].dirty = 0;
    return named ? -1 : 0;
}

int memcard_reload_bound(void) {
    int i;
    if (replay_active) return 0;
    for (i = 0; i < MAX_CARDS; i++) {
        FILE *f;
        int missing;
        settle(i);
        if (cards[i].filepath[0] == '\0') {
            discard_extension(&cards[i]);
            cards[i].present = 0;
            cards[i].dirty = 0;
            continue;
        }
        f = open_card(cards[i].filepath, &missing);
        cards[i].problem = f || missing ? MEMCARD_PROBLEM_NONE : MEMCARD_PROBLEM_UNREADABLE;
        if (!f) {
            discard_extension(&cards[i]);
            cards[i].present = 0;
            cards[i].dirty = 0;
            continue;
        }
        if (load_card_image(i, f) == 0) {
            cards[i].present = 1;
            cards[i].dirty = 0;
        } else {
            cards[i].problem = ferror(f) ? MEMCARD_PROBLEM_UNREADABLE : MEMCARD_PROBLEM_SIZE;
            cards[i].present = 0;
            cards[i].dirty = 0;
        }
        fclose(f);
    }
    return 0;
}

int memcard_replay_supported(void) {
    const MemCard* c = replay_active ? player_cards : cards;
    if (memcard_extension_codec_active()) return 0;
    for (int i = 0; i < MAX_CARDS; ++i)
        if (c[i].extension || c[i].extension_read_failed) return 0;
    return 1;
}

int memcard_replay_begin(const uint8_t *images, uint32_t mask) {
    if (!images || mask > 3u || !memcard_replay_supported()) return -1;
    if (!replay_active) {
        /* The player's pending saves reach their files before the swap. */
        memcard_flush_all();
        memcpy(player_cards, cards, sizeof cards);
        replay_active = 1;
    }
    memset(cards, 0, sizeof cards);
    for (int i = 0; i < MAX_CARDS; ++i) {
        if (!(mask >> i & 1u)) continue;
        /* No file path: guest saves stay in memory. */
        memcpy(cards[i].data, images + (size_t)i * MEMCARD_SIZE, MEMCARD_SIZE);
        cards[i].present = 1;
    }
    return 0;
}

void memcard_replay_end(void) {
    if (!replay_active) return;
    memcpy(cards, player_cards, sizeof cards);
    replay_active = 0;
}
