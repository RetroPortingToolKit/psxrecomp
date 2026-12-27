/* The real writer and loader accept a state from another build only when
 * everything the two builds must share matches. */
#define main boot_state_handoff_tests
#include "test_boot_state_handoff.c"
#undef main

#define TEST_BIOS  123u
#define TEST_ENTRY 0x801b0000u

static uint8_t *image, *work;
static size_t image_len;

static uint8_t *part_of(uint8_t *p, uint32_t tag)
{
    size_t offset, framed;
    uint8_t *payload = test_find_section(p, image_len, tag, &offset, &framed);
    assert(payload && test_u32(p + offset + 4) == 0); /* stored uncompressed */
    return payload;
}

/* A fresh copy of the saved state, as a different build would have written it:
 * other compiler hash, ABI and codegen versions, and execution identity. */
static void from_another_build(void)
{
    uint8_t *record;
    memcpy(work, image, image_len);
    record = part_of(work, BS_SEC_BUILD);
    u32(work + 16, 0x11111111u);
    u32(work + 20, test_u32(work + 20) + 1u);
    u32(record + 20, test_u32(work + 20));
    u32(record + 16, 3u);
    u32(work + 24, 3u ^ (uint32_t)PSX_SAVESTATE_IMPL_TAG);
    u32(work + 32, test_u32(work + 32) ^ test_u32(record + 24) ^ 0x22222222u);
    u32(record + 24, 0x22222222u);
}

static int accepted(uint32_t bios, uint32_t entry)
{
    char reason[256];
    assert(!boot_state_check_buffer(work, image_len, bios, entry, reason, sizeof reason));
    return boot_state_check_buffer_any_build(work, image_len, bios, entry, reason, sizeof reason);
}

/* Refused for exactly this reason, with nothing in the machine changed. */
static void refused(uint32_t bios, uint32_t entry, const char *want)
{
    CPUState cpu = {0};
    char reason[256];
    const int restores = device_restores;
    assert(!boot_state_check_buffer_any_build(work, image_len, bios, entry, reason, sizeof reason));
    if (!strstr(reason, want)) printf("refused because '%s', expected '%s'\n", reason, want);
    assert(strstr(reason, want));
    cpu.pc = 0xdeadbeefu;
    ram[0x100] = 0x55;
    assert(!boot_state_load_buffer_impl(work, image_len, bios, entry, &cpu, NULL, 1, 1));
    assert(cpu.pc == 0xdeadbeefu && ram[0x100] == 0x55 && device_restores == restores);
    assert(!boot_state_load_unfinished());
}

static void save(CPUState *cpu)
{
    free(image);
    free(work);
    image = NULL;
    assert(boot_state_save_buffer(cpu, TEST_BIOS, TEST_ENTRY, &image, &image_len));
    work = malloc(image_len);
    assert(work);
}

int main(void)
{
    CPUState cpu = {0};
    uint8_t *raw = NULL;
    size_t raw_len, offset, framed;
    char reason[256];

    /* Sets the test machine up; its exact-build rules stay in place. */
    assert(!boot_state_handoff_tests());

    cpu.pc = 0x80050044u;
    ram[0x100] = 0xab;
    boot_state_set_game_id(0x12345678u);
    save(&cpu);

    /* Rewind and rollback snapshots carry no record. */
    assert(boot_state_save_buffer_raw(&cpu, TEST_BIOS, TEST_ENTRY, &raw, &raw_len));
    assert(!test_find_section(raw, raw_len, BS_SEC_BUILD, &offset, &framed));
    free(raw);

    /* This build's own state passes both checks. */
    assert(boot_state_check_buffer(image, image_len, TEST_BIOS, TEST_ENTRY, reason, sizeof reason));
    assert(boot_state_check_buffer_any_build(image, image_len, TEST_BIOS, TEST_ENTRY,
                                             reason, sizeof reason) && !reason[0]);

    from_another_build();
    if (!BOOT_STATE_ANY_BUILD) {
        refused(TEST_BIOS, TEST_ENTRY, "execution_profile");
        puts("portable save states: an arcade board's states need the exact build");
        return 0;
    }
    /* Another build's: refused by netplay, rewind and replays, loaded for a player. */
    assert(accepted(TEST_BIOS, TEST_ENTRY));
    assert(!boot_state_load_buffer(work, image_len, TEST_BIOS, TEST_ENTRY, &cpu));
    assert(!boot_state_load_buffer_checked(work, image_len, TEST_BIOS, TEST_ENTRY, &cpu, NULL));
    cpu.pc = 0;
    ram[0x100] = 0;
    assert(boot_state_load_buffer_impl(work, image_len, TEST_BIOS, TEST_ENTRY, &cpu, NULL, 1, 1));
    assert(cpu.pc == 0x80050044u && ram[0x100] == 0xab);

    /* What the two builds must share. */
    refused(TEST_BIOS + 1u, TEST_ENTRY, "bios=");
    refused(TEST_BIOS, TEST_ENTRY + 4u, "entry=");
    {
        static const struct { unsigned word; const char *reason; } fields[] = {
            {0, "build_record="}, {1, "format_revision="}, {2, "enhanced_profile="},
            {3, "implementation_tag="}, {4, "record_codegen_ver="},
            {5, "record_abi_tag="}, {6, "mods_or_memory="}, {7, "game="},
        };
        for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++) {
            from_another_build();
            uint8_t *word = part_of(work, BS_SEC_BUILD) + 4u * fields[i].word;
            u32(word, test_u32(word) ^ 1u);
            refused(TEST_BIOS, TEST_ENTRY, fields[i].reason);
        }
    }
    from_another_build();
    u32(work + 20, test_u32(work + 20) ^ 0x20000u); /* the PGXP flavor bit */
    u32(part_of(work, BS_SEC_BUILD) + 20, test_u32(work + 20));
    refused(TEST_BIOS, TEST_ENTRY, "codegen_flavor=");
    from_another_build();
    u32(work + 4, BOOT_STATE_VERSION_MIN_READ - 1u);
    refused(TEST_BIOS, TEST_ENTRY, "version");
    from_another_build();
    ram_bytes = sizeof ram;
    refused(TEST_BIOS, TEST_ENTRY, "main_ram=");
    ram_bytes = 2 * 1024 * 1024;

    /* A state from before the record existed is not guessed at. */
    from_another_build();
    assert(test_find_section(work, image_len, BS_SEC_BUILD, &offset, &framed));
    u32(work + offset, 0x7f000001u);
    refused(TEST_BIOS, TEST_ENTRY, "no_build_record");
    from_another_build();
    image_len -= 1;
    refused(TEST_BIOS, TEST_ENTRY, "no_build_record"); /* cut short */
    image_len += 1;

    /* Only game memory is a safe place for another build to resume. */
    static const uint32_t bios_pcs[] = {0xbfc02b8cu, 0x80000500u, 0x8000fffcu, 0x1f800000u, 0u};
    for (unsigned i = 0; i < sizeof bios_pcs / sizeof *bios_pcs; i++) {
        cpu.pc = bios_pcs[i];
        save(&cpu);
        assert(boot_state_check_buffer(image, image_len, TEST_BIOS, TEST_ENTRY, reason, sizeof reason));
        from_another_build();
        refused(TEST_BIOS, TEST_ENTRY, "resume_pc=");
    }

    /* Nor may another thread be waiting inside the BIOS: the kernel's table
     * holds one running thread, one waiting and one closed. */
    {
        enum { PCB = 0xe1ecu, TCB = 0xe200u };
        static const struct { uint32_t state, pc; int fits; } waiting[] = {
            {0x4000u, 0x80050000u, 1}, {0x4000u, 0xbfc02b8cu, 0}, {0x4000u, 0x00000c80u, 0},
            {0x4000u, 0u, 0}, {0x1000u, 0xbfc02b8cu, 1},
        };
        cpu.pc = 0x80050044u;
        u32(ram + 0x108, 0xa0000000u + PCB);
        u32(ram + 0x110, 0xa0000000u + TCB);
        u32(ram + 0x114, 3u * 0xc0u);
        u32(ram + PCB, 0xa0000000u + TCB);
        u32(ram + TCB, 0x4000u);
        u32(ram + TCB + 0x88, 0xbfc02b8cu); /* running: resumes at cpu.pc */
        u32(ram + TCB + 2u * 0xc0u, 0x1000u);
        for (unsigned i = 0; i < sizeof waiting / sizeof *waiting; i++) {
            u32(ram + TCB + 0xc0, waiting[i].state);
            u32(ram + TCB + 0xc0 + 0x88, waiting[i].pc);
            save(&cpu);
            from_another_build();
            if (waiting[i].fits) assert(accepted(TEST_BIOS, TEST_ENTRY));
            else refused(TEST_BIOS, TEST_ENTRY, "thread_pc=");
        }
        u32(ram + 0x114, 0xffffffffu);  /* a damaged table is not followed */
        save(&cpu);
        from_another_build();
        assert(accepted(TEST_BIOS, TEST_ENTRY));
        memset(ram + 0x100, 0, 0x20);
        memset(ram + PCB, 0, 0x300);
    }
    assert(boot_state_resume_pc_portable(0x80010000u) && boot_state_resume_pc_portable(0x001ffffcu));
    assert(!boot_state_resume_pc_portable(0x80200000u) && !boot_state_resume_pc_portable(0x80010002u));

    free(image);
    free(work);
    puts("portable save states: other builds load, mismatches and BIOS addresses refuse untouched");
    return 0;
}
