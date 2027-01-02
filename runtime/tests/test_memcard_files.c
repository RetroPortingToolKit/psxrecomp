/* What a start does with a card file it cannot use: never write over it, leave
 * the slot empty and say why. Includes memcard.c, so that opening a file can
 * be made to fail as it does while another program holds it. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int refused_opens;
static FILE *test_fopen(const char *path, const char *mode) {
    if (mode[0] == 'r' && refused_opens > 0) { --refused_opens; errno = EACCES; return NULL; }
    return fopen(path, mode);
}

/* The background store's clock, moved by the tests only. */
static _Atomic uint64_t test_ms = 1000;
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
static ULONGLONG test_ticks(void) { return test_ms; }
#define GetTickCount64 test_ticks
#define remove_folder(path) CHECK(_rmdir(path) == 0)
#else
#include <time.h>
#include <unistd.h>
static int test_clock(clockid_t id, struct timespec *now) {
    if (id != CLOCK_MONOTONIC) return clock_gettime(id, now);
    const uint64_t ms = test_ms;
    now->tv_sec = (time_t)(ms / 1000u);
    now->tv_nsec = (long)(ms % 1000u) * 1000000L;
    return 0;
}
#define clock_gettime test_clock
#define remove_folder(path) CHECK(rmdir(path) == 0)
#endif
#define fopen test_fopen
#include "../src/memcard.c"
#undef fopen

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define CARD1 "cards/card1.mcd"

static uint8_t image[MEMCARD_SIZE + 1], before[MEMCARD_SIZE + 1];

static size_t read_file(const char *path, uint8_t *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return (size_t)-1;
    const size_t n = fread(out, 1, MEMCARD_SIZE + 1, f);
    fclose(f);
    return n;
}

static void write_file(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "wb");
    CHECK(f && fwrite(data, 1, size, f) == size && fclose(f) == 0);
}

static void test_a_card_with_a_save_survives(void) {
    const uint8_t name[20] = "BASCUS-TEST";
    uint8_t save[MEMCARD_BLOCK_BYTES];
    memset(save, 7, sizeof save);

    /* No file yet: a new card is made. */
    memcard_init("cards");
    CHECK(memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_NONE);
    CHECK(read_file(CARD1, before) == MEMCARD_SIZE && before[0] == 'M' && before[1] == 'C');
    CHECK(memcard_store_block_file(0, name, save) == 0);
    CHECK(read_file(CARD1, before) == MEMCARD_SIZE && before[MEMCARD_SECTOR_SIZE] == 0x51);

    /* Held for a moment: opened a little later. */
    refused_opens = 1;
    memcard_init("cards");
    CHECK(memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_NONE);
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && !memcmp(image, before, MEMCARD_SIZE));

    /* Held all the time: the slot is empty, the file is as it was. */
    refused_opens = 1000000;
    memcard_init("cards");
    refused_opens = 0;
    CHECK(!memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_UNREADABLE);
    memcard_flush_all();
    static uint8_t other[MEMCARD_SIZE];
    CHECK(memcard_import_raw(0, other) == -1);
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && !memcmp(image, before, MEMCARD_SIZE));

    /* A match binds a file of its own to the slot; afterwards the player's is
     * still not to be written while it does not open. */
    CHECK(memcard_rebind_path(0, "cards/match.mcd") == 0 && memcard_import_raw(0, other) == 0);
    CHECK(memcard_rebind_path(0, CARD1) == 0);
    refused_opens = 1000000;
    memcard_reload_bound();
    refused_opens = 0;
    CHECK(!memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_UNREADABLE);
    CHECK(memcard_import_raw(0, other) == -1);
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && !memcmp(image, before, MEMCARD_SIZE));
    memcard_reload_bound();
    CHECK(memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_NONE);
}

static void test_a_short_file_is_named_and_kept(void) {
    static const size_t sizes[] = {1, 4096, MEMCARD_SIZE - 1};
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        write_file(CARD1, before, sizes[i]);
        memcard_init("cards");
        CHECK(!memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_SIZE);
        CHECK(memcard_is_present(1) && memcard_slot_problem(1) == MEMCARD_PROBLEM_NONE);
        CHECK(read_file(CARD1, image) == sizes[i] && !memcmp(image, before, sizes[i]));
    }
}

/* An empty file, left by a first write that was cut off, holds no saves. */
static void test_an_empty_file_becomes_a_card(void) {
    write_file(CARD1, before, 0);
    memcard_init("cards");
    CHECK(memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_NONE);
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && image[0] == 'M' && image[1] == 'C');
}

static void test_a_card_that_cannot_be_made(void) {
    const MemcardSlotConfig first_only[2] = {{NULL, 1}, {NULL, 0}};
    write_file("a-file", "x", 1);
    memcard_init_slots("a-file/saves", first_only);
    CHECK(!memcard_is_present(0) && memcard_slot_problem(0) == MEMCARD_PROBLEM_NOT_CREATED);
    CHECK(memcard_slot_problem(1) == MEMCARD_PROBLEM_NONE);   /* switched off is no fault */
}

/* Two slots never share a file because the folder's name was cut. The folders
 * need not be creatable here: only the names are looked at. */
static void test_long_folder_names(void) {
    static char dir[MEMCARD_PATH_MAX + 1];
    static const size_t lengths[] = {400, 501, 505, 506, 511, 1000, MEMCARD_PATH_MAX - 1};
    for (size_t i = 0; i < sizeof lengths / sizeof *lengths; ++i) {
        const char *one = NULL, *two = NULL;
        memset(dir, 'x', lengths[i]);
        dir[lengths[i]] = '\0';
        memcard_init(dir);
        memcard_debug_info(0, &one, NULL, NULL, NULL);
        memcard_debug_info(1, &two, NULL, NULL, NULL);
        if (lengths[i] + sizeof "/card1.mcd" > MEMCARD_PATH_MAX) {
            CHECK(!one[0] && !two[0] && !memcard_is_present(0) && !memcard_is_present(1));
            CHECK(memcard_slot_problem(0) == MEMCARD_PROBLEM_PATH_TOO_LONG);
            CHECK(memcard_slot_problem(1) == MEMCARD_PROBLEM_PATH_TOO_LONG);
            continue;
        }
        CHECK(strlen(one) == lengths[i] + strlen("/card1.mcd"));
        CHECK(!strcmp(one + lengths[i], "/card1.mcd") && !strcmp(two + lengths[i], "/card2.mcd"));
    }

    /* A card in use whose new name does not fit has no file any more. */
    memset(dir, 'x', MEMCARD_PATH_MAX);
    dir[MEMCARD_PATH_MAX] = '\0';
    write_file(CARD1, before, MEMCARD_SIZE);
    memcard_init("cards");
    CHECK(memcard_rebind_path(0, dir) == -1 && !memcard_is_present(0));
    memcard_init("cards");
    CHECK(memcard_rebind_dir(dir) == -1);
    memcard_flush_all();
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && !memcmp(image, before, MEMCARD_SIZE));
}

static void guest_write(int sector, uint8_t value) {
    uint8_t bytes[MEMCARD_SECTOR_SIZE];
    memset(bytes, value, sizeof bytes);
    CHECK(memcard_write_sector(0, sector, bytes) == 0);
    memcard_flush_deferred(0);
}

static int unsaved(void) {
    int dirty = 0;
    memcard_debug_info(0, NULL, NULL, NULL, &dirty);
    return dirty;
}

static uint32_t store_count(void) {
    MemcardStoreStats s;
    memcard_store_stats(&s);
    return s.stores;
}

/* The thread looks at the clock every 50 ms of real time. */
static void let_the_thread_look(void) { store_sleep_ms(200); }
static void wait_for_store(uint32_t count) {
    for (int i = 0; i < 1000 && store_count() < count; ++i) store_sleep_ms(10);
    CHECK(store_count() == count);
}

static int file_has(const char *path, int sector, uint8_t value) {
    static uint8_t file[MEMCARD_SIZE + 1];
    return read_file(path, file) == MEMCARD_SIZE && file[sector * MEMCARD_SECTOR_SIZE] == value;
}

/* One store for a run of sectors: none per sector, none before the writes have
 * paused for STORE_IDLE_MS, and one at STORE_LIMIT_MS when they do not pause. */
static void test_one_store_for_a_run_of_sectors(void) {
    remove(CARD1);
    memcard_init("cards");
    CHECK(read_file(CARD1, before) == MEMCARD_SIZE);
    const uint32_t was = store_count();
    for (int i = 0; i < 64; ++i) {
        guest_write(64 + i, (uint8_t)(i + 1));
        CHECK(memcard_last_flush_result(0) == 0);
        test_ms += 2;
    }
    test_ms += STORE_IDLE_MS - 3;   /* 249 ms after the last one */
    let_the_thread_look();
    CHECK(store_count() == was && unsaved());
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && !memcmp(image, before, MEMCARD_SIZE));
    test_ms += 1;
    wait_for_store(was + 1);
    CHECK(memcard_store_poll(NULL) == -1 && !unsaved());
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE);
    for (int i = 0; i < 64; ++i) CHECK(image[(64 + i) * MEMCARD_SECTOR_SIZE] == i + 1);
    MemcardStoreStats st;
    memcard_store_stats(&st);
    CHECK(st.last_sectors == 64);

    /* A sector every 200 ms never pauses long enough. */
    const uint64_t first = test_ms;
    for (int i = 0; i < 15; ++i) {
        test_ms = first + (uint64_t)i * 200u;
        guest_write(64, (uint8_t)(0x40 + i));
    }
    test_ms = first + STORE_LIMIT_MS - 1;
    let_the_thread_look();
    CHECK(store_count() == was + 1);
    test_ms = first + STORE_LIMIT_MS;
    wait_for_store(was + 2);
    CHECK(file_has(CARD1, 64, 0x40 + 14));
    CHECK(memcard_store_poll(NULL) == -1 && !unsaved());
}

/* The clock stands still here, so only the call itself can bring a store. */
static uint8_t barrier_image[2 * MEMCARD_SIZE];
static MemcardSummary barrier_summary;
static uint8_t barrier_block[MEMCARD_BLOCK_BYTES];
static void by_flush(void) { memcard_flush(0); }
static void by_flush_all(void) { memcard_flush_all(); }
static void by_exit(void) { CHECK(memcard_flush_at_exit() == 1); }
static void by_reload(void) { CHECK(memcard_reload_bound() == 0); }
static void by_rebind_path(void) { CHECK(memcard_rebind_path(0, "cards/other.mcd") == 0); }
static void by_unplug(void) { CHECK(memcard_rebind_path(0, NULL) == 0); }
static void by_rebind_paths(void) { CHECK(memcard_rebind_paths("cards/other.mcd", NULL) == 0); }
static void by_rebind_dir(void) { CHECK(memcard_rebind_dir("cards/elsewhere") == 0); }
static void by_init(void) { memcard_init("cards/elsewhere"); }
static void by_summary(void) { CHECK(memcard_summary_path(CARD1, &barrier_summary) == 0); }
static void by_codec(void) { memcard_set_extension_codec(NULL, NULL); }
static void by_replay(void) {
    CHECK(memcard_replay_begin(barrier_image, 1u) == 0);
    memcard_replay_end();
}
static void test_everything_else_waits_for_the_store(void) {
    static void (*const calls[])(void) = {
        by_flush, by_flush_all, by_exit, by_reload, by_rebind_path, by_unplug, by_rebind_paths,
        by_rebind_dir, by_init, by_summary, by_codec, by_replay,
    };
    for (size_t i = 0; i < sizeof calls / sizeof *calls; ++i) {
        memcard_init("cards");
        const uint32_t was = store_count();
        guest_write(64, (uint8_t)(0x80 + i));
        CHECK(unsaved() && store_count() == was && !file_has(CARD1, 64, (uint8_t)(0x80 + i)));
        calls[i]();
        CHECK(store_count() == was + 1 && file_has(CARD1, 64, (uint8_t)(0x80 + i)));
    }

    /* These replace the card or the file: the waiting copy lands before, and
     * never over, what they write. */
    memcard_init("cards");
    uint32_t was = store_count();
    guest_write(64, 0xC1);
    memset(barrier_image, 0x5A, MEMCARD_SIZE);
    CHECK(memcard_import_raw(0, barrier_image) == 0);
    CHECK(store_count() == was + 1);
    guest_write(64, 0xC2);
    CHECK(memcard_format_file(CARD1) == 0);
    CHECK(store_count() == was + 2);
    test_ms += STORE_LIMIT_MS;
    let_the_thread_look();
    CHECK(store_count() == was + 2 && file_has(CARD1, 0, 'M') && file_has(CARD1, 64, 0xFF));

    memcard_init("cards");
    const uint8_t name[20] = "BASCUS-TEST";
    memset(barrier_block, 0x77, sizeof barrier_block);
    was = store_count();
    guest_write(1000, 0xC3);
    CHECK(memcard_store_block_file(0, name, barrier_block) == 0);
    CHECK(store_count() == was + 1 && file_has(CARD1, 1000, 0xC3) && file_has(CARD1, 64, 0x77));
}

/* The tail belongs to the sector it was made with, whatever the game's memory
 * says by the time the file is written. */
static uint8_t guest_memory;
static int tail_refused;
static int tail_load(int card, const uint8_t *raw, const uint8_t *tail, uint32_t size) {
    (void)card; (void)raw; (void)tail; (void)size;
    return 0;
}
static int tail_save(int card, const uint8_t *raw, uint8_t *tail, uint32_t capacity) {
    if (card != 0) return 0;
    if (tail_refused || capacity < 2) return -1;
    tail[0] = raw[64 * MEMCARD_SECTOR_SIZE];
    tail[1] = guest_memory;
    return 2;
}
static void check_tail(uint8_t sector, uint8_t memory) {
    uint8_t end[2];
    FILE *f = fopen(CARD1, "rb");
    CHECK(f && !fseek(f, 64 * MEMCARD_SECTOR_SIZE, SEEK_SET) && fgetc(f) == sector);
    CHECK(!fseek(f, MEMCARD_SIZE, SEEK_SET) && fread(end, 1, 2, f) == 2 && fgetc(f) == EOF);
    fclose(f);
    CHECK(end[0] == sector && end[1] == memory);
}
static void test_the_tail_is_of_the_same_moment(void) {
    remove(CARD1);
    memcard_init("cards");
    memcard_set_extension_codec(tail_load, tail_save);
    CHECK(memcard_reload_bound() == 0);
    guest_memory = 1;
    guest_write(64, 0xD1);
    guest_memory = 2;
    memcard_flush_all();
    check_tail(0xD1, 1);
    guest_memory = 3;
    guest_write(64, 0xD2);
    guest_memory = 4;
    guest_write(64, 0xD3);
    guest_memory = 5;
    memcard_flush_all();
    check_tail(0xD3, 4);

    /* A tail that is refused is refused at once, as before. */
    const uint32_t was = store_count();
    tail_refused = 1;
    guest_write(64, 0xD4);
    CHECK(memcard_last_flush_result(0) == -2 && unsaved());
    memcard_flush_all();
    CHECK(store_count() == was);
    check_tail(0xD3, 4);
    tail_refused = 0;
    memcard_flush_all();
    check_tail(0xD4, 5);
    memcard_set_extension_codec(NULL, NULL);
    remove(CARD1);
}

/* A failed store is told once, kept for the next flush, and the writes after
 * it get their real answer until the file can be written again. */
static void test_a_failed_store(void) {
    const char *path = NULL;
    memcard_init("cards");
    memcard_ensure_dir("cards/a-folder");
    CHECK(memcard_rebind_path(0, "cards/a-folder") == 0);
    const uint32_t was = store_count();
    guest_write(64, 0xA4);
    CHECK(memcard_last_flush_result(0) == 0);
    test_ms += STORE_IDLE_MS;
    wait_for_store(was + 1);
    CHECK(unsaved());
    CHECK(memcard_store_poll(&path) == 0 && !strcmp(path, "cards/a-folder"));
    CHECK(memcard_store_poll(NULL) == -1 && unsaved());
    guest_write(64, 0xA5);
    CHECK(memcard_last_flush_result(0) == -1 && unsaved());

    remove_folder("cards/a-folder");
    memcard_flush_all();   /* the next flush tries again */
    CHECK(!unsaved() && memcard_store_poll(NULL) == -1);
    CHECK(file_has("cards/a-folder", 64, 0xA5));
    guest_write(64, 0xA6);   /* and the background takes over again */
    CHECK(memcard_last_flush_result(0) == 0 && !file_has("cards/a-folder", 64, 0xA6));
    memcard_flush_all();
    CHECK(file_has("cards/a-folder", 64, 0xA6));

    /* A failure made good before anybody asked is not told. */
    CHECK(!remove("cards/a-folder"));
    memcard_ensure_dir("cards/a-folder");
    guest_write(64, 0xA7);
    const uint32_t failing = store_count();
    test_ms += STORE_IDLE_MS;
    wait_for_store(failing + 1);
    remove_folder("cards/a-folder");
    memcard_flush_all();
    CHECK(!unsaved() && memcard_store_poll(NULL) == -1);
    CHECK(file_has("cards/a-folder", 64, 0xA7));
    remove("cards/a-folder");
}

int main(void) {
    remove(CARD1);
    remove("cards/card2.mcd");
    test_a_card_with_a_save_survives();
    test_a_short_file_is_named_and_kept();
    test_an_empty_file_becomes_a_card();
    test_a_card_that_cannot_be_made();
    test_long_folder_names();
    test_one_store_for_a_run_of_sectors();
    test_everything_else_waits_for_the_store();
    test_the_tail_is_of_the_same_moment();
    test_a_failed_store();
    printf("memory card files: PASS\n");
    return 0;
}
