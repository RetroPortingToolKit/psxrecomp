/* What a start does with a card file it cannot use: never write over it, leave
 * the slot empty and say why. Includes memcard.c, so that opening a file can
 * be made to fail as it does while another program holds it. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int refused_opens;
static FILE *test_fopen(const char *path, const char *mode) {
    if (mode[0] == 'r' && refused_opens > 0) { --refused_opens; errno = EACCES; return NULL; }
    return fopen(path, mode);
}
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

static int poll_until_settled(void) {
    int failed = -1;
    for (int i = 0; i < 1000 && (failed = memcard_store_poll(NULL)) < 0 && unsaved(); ++i)
        store_sleep_ms(10);
    return failed;
}

/* The game's own writes reach the file as one store, newest last, and before
 * anything else uses the card or its file. */
static void test_background_store(void) {
    MemcardStoreStats was, now;
    remove(CARD1);
    memcard_init("cards");
    memcard_store_stats(&was);
    for (int i = 0; i < 64; ++i) {
        guest_write(64 + i, (uint8_t)(i + 1));
        CHECK(memcard_last_flush_result(0) == 0);
    }
    CHECK(unsaved());
    memcard_flush_all();
    CHECK(!unsaved() && memcard_store_poll(NULL) == -1);
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE);
    for (int i = 0; i < 64; ++i) CHECK(image[(64 + i) * MEMCARD_SECTOR_SIZE] == i + 1);
    memcard_store_stats(&now);
    CHECK(now.sectors - was.sectors == 64 && now.failures == was.failures);
    CHECK((now.stores - was.stores) + (now.skipped - was.skipped) == 64);
    CHECK(now.stores - was.stores < 64);

    /* By itself, once the writes pause. */
    guest_write(64, 0xA1);
    CHECK(poll_until_settled() == -1 && !unsaved());
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && image[64 * MEMCARD_SECTOR_SIZE] == 0xA1);

    /* A reload and a rebind see, and leave behind, the newest card. */
    guest_write(64, 0xA2);
    memcard_reload_bound();
    CHECK(cards[0].data[64 * MEMCARD_SECTOR_SIZE] == 0xA2);
    guest_write(64, 0xA3);
    CHECK(memcard_rebind_path(0, "cards/other.mcd") == 0);
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && image[64 * MEMCARD_SECTOR_SIZE] == 0xA3);

    /* A failed store is reported, kept for the next flush, and the writes
     * after it get their real answer until the file can be written again. */
    memcard_ensure_dir("cards/a-folder");
    CHECK(memcard_rebind_path(0, "cards/a-folder") == 0);
    guest_write(64, 0xA4);
    CHECK(memcard_last_flush_result(0) == 0);
    CHECK(poll_until_settled() == 0 && unsaved());
    CHECK(memcard_store_poll(NULL) == -1);   /* said once */
    guest_write(64, 0xA5);
    CHECK(memcard_last_flush_result(0) == -1 && unsaved());
    CHECK(memcard_rebind_path(0, CARD1) == 0);
    guest_write(64, 0xA6);
    CHECK(memcard_last_flush_result(0) == 0 && !unsaved());
    CHECK(read_file(CARD1, image) == MEMCARD_SIZE && image[64 * MEMCARD_SECTOR_SIZE] == 0xA6);
}

int main(void) {
    remove(CARD1);
    remove("cards/card2.mcd");
    test_a_card_with_a_save_survives();
    test_a_short_file_is_named_and_kept();
    test_an_empty_file_becomes_a_card();
    test_a_card_that_cannot_be_made();
    test_long_folder_names();
    test_background_store();
    printf("memory card files: PASS\n");
    return 0;
}
