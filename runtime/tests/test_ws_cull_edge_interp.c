/* Explicit [widescreen.cull] sites in the dirty-RAM interpreter.
 *
 * Native code compiles bltz_sites, bgez_sites, branch_keep_sites,
 * clip_edge_x_load_sites and sxy_read_sites in (ws_cull_edge_codegen_test
 * covers the emit). A
 * listed site that runs from dirty RAM goes through dirty_ram_interp.c
 * instead, which looks the PC up in gpu.c's sorted explicit-site store. This
 * test runs the production code of both files:
 *
 *   - the store: masking to physical addresses, sort, de-duplication, lookups
 *     at both ends and between entries, the 256-entry cap and its log line,
 *     empty and negative-count lists, and explicit screen-X sites;
 *   - psx_ws_cull_bgez / psx_ws_clip_edge_x through a forced margin;
 *   - real interpreted instructions (exec_one_fetched) at margin 0 and at a
 *     forced margin: BGEZ and BLTZ sites, BNE and BLEZ branch-keep sites, and
 *     LH / LHU / LW clip-edge loads, and MFC2 SXY reads, each next to an
 *     unlisted twin that must keep the vanilla result.
 *
 * Both sources are #included so the test can call the interpreter's static
 * entry point and read the store's static arrays. Symbols that only
 * unreached code needs are in interp_unreached_stubs.c. */
#include "../src/gpu.c"
#include "../src/mod_immediate.c"
#include "../src/dirty_ram_interp.c"

#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#define dup _dup
#define dup2 _dup2
#define fileno _fileno
#else
#include <unistd.h>
#endif

/* ---- link stubs for code reachable from exec_one_fetched ------------------ */
void debug_server_call_hist_note(uint32_t target, uint32_t pc, int indirect) {
    (void)target; (void)pc; (void)indirect;
}
int psx_pgxp_load_delay_prepare(uint32_t reg) { (void)reg; return 0; }
void psx_pgxp_load_delay_arm(uint32_t reg) { (void)reg; }
void psx_pgxp_load_delay_begin(uint32_t reg) { (void)reg; }
void psx_pgxp_load_delay_end(uint32_t reg, int keep) { (void)reg; (void)keep; }

uint64_t s_frame_count;
uint32_t g_debug_current_func_addr;
uint32_t g_debug_last_store_pc;
/* ramread (cpu_state.h PSX_DEBUG_LOAD_PC): never armed here. */
int g_ram_read_watch_active;
uint32_t g_debug_last_load_pc;
void psx_interpreted_instruction_check(uint32_t pc) { (void)pc; }
uint32_t g_dirty_ram_code_gen;
uint64_t g_dispatch_static_hits;
uint32_t g_psx_mod_instruction_hooks;
/* The interpreter consults the optional override tier even in this isolated
 * culling fixture. No overrides are registered here. */
int (*g_psx_func_override_hook)(CPUState *, uint32_t);
uint32_t psx_mod_memory_address(const CPUState *cpu, uint32_t pc, uint32_t word, uint32_t address) {
    (void)cpu; (void)pc; (void)word; return address;
}
void psx_mod_instruction(CPUState *cpu, uint32_t pc, uint32_t instruction) {
    (void)cpu; (void)pc; (void)instruction; abort();
}
int      g_rfe_escape_pending;
int      g_exc_escape_reason;
int      g_psx_call_bail;
uint64_t g_psx_bail_first;
uint64_t g_psx_bail_resolved;
uint32_t i_stat;
uint32_t i_mask;
uint64_t psx_cycle_count;
/* Live RAM geometry (memory.c): retail 2 MiB, as the stub RAM below. */
uint32_t g_psx_ram_size = PSX_MAIN_RAM_RETAIL_BYTES;
uint32_t g_psx_ram_mask = PSX_MAIN_RAM_RETAIL_BYTES - 1u;

static uint8_t test_ram[0x00200000u];

uint8_t *memory_get_ram_ptr(void) { return test_ram; }
uint8_t psx_read_byte(uint32_t a) { return test_ram[a & 0x1FFFFFu]; }
uint16_t psx_read_half(uint32_t a) {
    uint16_t v; memcpy(&v, test_ram + (a & 0x1FFFFEu), sizeof v); return v;
}
uint32_t psx_read_word(uint32_t a) {
    uint32_t v; memcpy(&v, test_ram + (a & 0x1FFFFCu), sizeof v); return v;
}
uint8_t psx_cyc_load_byte(CPUState *cpu, uint32_t a, uint32_t rt, uint32_t m) {
    (void)cpu; (void)rt; (void)m; return psx_read_byte(a);
}
uint32_t psx_cyc_lwc2_read(CPUState *cpu, uint32_t a) { (void)cpu; return psx_read_word(a); }
int dirty_ram_is_dirty(uint32_t phys) { (void)phys; return 1; }
int mdec_recently_active(uint32_t f) { (void)f; return 0; }
void gte_execute(CPUState *cpu, uint32_t cmd) { (void)cpu; (void)cmd; }
static int precise_sign_valid, precise_sign;
static int previous_sign_valid, previous_sign;
int gte_nclip_zero_positive(int32_t mac0, uint32_t pc) {
    (void)mac0; (void)pc; return 0;
}
static int enforce_raw_mac0;
static int32_t expected_raw_mac0;
int gte_nclip_native_wide_sign(int32_t mac0, int* sign) {
    *sign = precise_sign;
    return precise_sign_valid && (!enforce_raw_mac0 || mac0 == expected_raw_mac0);
}
int gte_nclip_native_wide_previous_sign(int32_t mac0, int* sign) {
    *sign = previous_sign;
    return previous_sign_valid && (!enforce_raw_mac0 || mac0 == expected_raw_mac0);
}
void gte_precision_store_word(uint32_t a, uint8_t r) { (void)a; (void)r; }
uint32_t gte_read_ctrl(CPUState *cpu, uint8_t r) { (void)cpu; (void)r; return 0; }
/* GTE data registers as MFC2 reads them (sxy_read_sites). */
static uint32_t gte_data_regs[32];
uint32_t gte_read_data(CPUState *cpu, uint8_t r) { (void)cpu; return gte_data_regs[r & 31u]; }
void gte_write_ctrl(CPUState *cpu, uint8_t r, uint32_t v) { (void)cpu; (void)r; (void)v; }
void gte_write_data(CPUState *cpu, uint8_t r, uint32_t v) { (void)cpu; (void)r; (void)v; }
int overlay_loader_call_native(CPUState *cpu, uint32_t a) { (void)cpu; (void)a; return 0; }
void psx_bail_record(uint32_t ra, uint32_t sp, uint32_t pc, uint32_t gsp) {
    (void)ra; (void)sp; (void)pc; (void)gsp;
}
void psx_break(CPUState *cpu, uint32_t code, uint32_t pc) { (void)cpu; (void)code; (void)pc; }
int psx_break_enter_guest_vector(CPUState *cpu, uint32_t pc) { (void)cpu; (void)pc; return 0; }
void psx_check_interrupts(struct CPUState *cpu) { (void)cpu; }
void psx_dispatch_call(CPUState *cpu, uint32_t t, uint32_t r) { (void)cpu; (void)t; (void)r; }
void psx_fatal_halt(const char *reason) { fprintf(stderr, "fatal: %s\n", reason); exit(2); }
/* Referenced by the interpreter, not reached here. */
uint32_t g_psx_mod_function_entry_hooks;
int psx_mod_function_entry(struct CPUState *cpu, uint32_t a) {
    (void)cpu; (void)a; psx_fatal_halt("psx_mod_function_entry"); return 0;
}
void psx_pgxp_load_delay_discard(void) { psx_fatal_halt("psx_pgxp_load_delay_discard"); }
void psx_get_freeze_diag(uint64_t *a, uint32_t *b, int *c, int *d, uint64_t *e,
                         uint64_t *f) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f;
}
int psx_get_in_exception(void) { return 0; }
int psx_interrupts_checked_at_current_cycle(uint32_t pc) { (void)pc; return 1; }
void psx_pgxp_alu(struct CPUState *c, uint32_t i, uint32_t r, uint32_t a, uint32_t b) {
    (void)c; (void)i; (void)r; (void)a; (void)b;
}
void psx_pgxp_cop2(struct CPUState *c, uint32_t i, uint32_t v, uint32_t a) {
    (void)c; (void)i; (void)v; (void)a;
}
void psx_pgxp_load(struct CPUState *c, uint32_t i, uint32_t a, uint32_t v) {
    (void)c; (void)i; (void)a; (void)v;
}
void psx_pgxp_muldiv(struct CPUState *c, uint32_t i, uint32_t h, uint32_t l,
                     uint32_t a, uint32_t b) {
    (void)c; (void)i; (void)h; (void)l; (void)a; (void)b;
}
void psx_pgxp_store(struct CPUState *c, uint32_t i, uint32_t a, uint32_t v) {
    (void)c; (void)i; (void)a; (void)v;
}
void psx_rfe_mark_escape(void) {}
int psx_syscall(CPUState *cpu, uint32_t code) { (void)cpu; (void)code; return 0; }

/* ---- harness --------------------------------------------------------------- */
static int failures;
#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);              \
            fprintf(stderr, __VA_ARGS__);                                     \
            fputc('\n', stderr);                                              \
            ++failures;                                                       \
        }                                                                     \
    } while (0)

enum { V0 = 2, V1 = 3, A0 = 4 };
#define CODE 0x80020000u /* phys 0x20000: outside the BIOS load-delay window */

static uint32_t i_type(uint32_t op, uint32_t rs, uint32_t rt, uint16_t imm) {
    return (op << 26) | (rs << 21) | (rt << 16) | imm;
}

/* Executes one instruction at `pc` (its delay slot, a nop, comes from RAM)
 * and returns the next PC. */
static uint32_t step(CPUState *cpu, uint32_t pc, uint32_t insn) {
    uint32_t next = 0;
    cpu->pc = pc;
    int transfer = exec_one_fetched(cpu, pc, insn, &next);
    return transfer ? cpu->pc : next;
}

/* Branch at `pc` with offset +3 words: taken -> pc+16, fall-through -> pc+8. */
static int branch_taken(CPUState *cpu, uint32_t pc, uint32_t insn) {
    uint32_t next = step(cpu, pc, insn);
    CHECK(next == pc + 16 || next == pc + 8,
          "branch 0x%08X at 0x%08X went to 0x%08X", insn, pc, next);
    return next == pc + 16;
}

static uint32_t load(CPUState *cpu, uint32_t pc, uint32_t insn) {
    cpu->gpr[V0] = 0xDEADBEEFu;
    (void)step(cpu, pc, insn);
    dirty_ram_ld_delay_flush(cpu); /* no pending write outside the BIOS window */
    return cpu->gpr[V0];
}

static void put_half(uint32_t addr, uint16_t v) { memcpy(test_ram + (addr & 0x1FFFFFu), &v, 2); }
static void put_word(uint32_t addr, uint32_t v) { memcpy(test_ram + (addr & 0x1FFFFFu), &v, 4); }

/* stderr is captured through a named file (argv[1]; ctest passes one in its
 * binary directory) rather than tmpfile(): on MSYS2 MinGW64 (msvcrt)
 * tmpfile() creates its file in the root of the current drive, which fails
 * for a normal account. */
static const char *s_capture_path = "ws_cull_edge_interp_stderr.txt";

/* Runs `fn` with stderr captured into `buf`. */
static void capture_stderr(void (*fn)(void), char *buf, size_t cap) {
    FILE *tmp = fopen(s_capture_path, "w+b");
    buf[0] = '\0';
    if (!tmp) {
        CHECK(0, "cannot open the stderr capture file %s", s_capture_path);
        fn();
        return;
    }
    fflush(stderr);
    int saved = dup(fileno(stderr));
    dup2(fileno(tmp), fileno(stderr));
    fn();
    fflush(stderr);
    dup2(saved, fileno(stderr));
    close(saved);
    rewind(tmp);
    size_t n = fread(buf, 1, cap - 1, tmp);
    buf[n] = '\0';
    fclose(tmp);
    remove(s_capture_path);
}

/* ---- store ----------------------------------------------------------------- */
static uint32_t big_list[300];
static void set_bltz_300(void) {
    gpu_ws_set_branch_cull_sites(big_list, 300, NULL, 0, NULL, 0);
}
static void set_bltz_256(void) {
    gpu_ws_set_branch_cull_sites(big_list, 256, NULL, 0, NULL, 0);
}

static void test_store(void) {
    /* Unsorted, duplicated, mixed KUSEG/KSEG0/KSEG1 spellings. */
    const uint32_t bgez[] = { 0x80013F50u, 0x00013F40u, 0xA0013F48u,
                              0x80013F40u, 0x8001FFFCu, 0x80013F50u };
    gpu_ws_set_branch_cull_sites(NULL, 0, bgez, 6, NULL, 0);
    CHECK(ws_explicit_bgez_n == 4, "de-duplicated count %d, want 4",
          ws_explicit_bgez_n);
    for (int i = 1; i < ws_explicit_bgez_n; i++)
        CHECK(ws_explicit_bgez_sites[i - 1] < ws_explicit_bgez_sites[i],
              "store not strictly ascending at %d", i);
    CHECK(ws_explicit_bgez_sites[0] == 0x00013F40u, "stored as physical");
    for (int i = 0; i < 6; i++)
        CHECK(psx_ws_is_cull_bgez_site(bgez[i]), "listed 0x%08X missed", bgez[i]);
    CHECK(psx_ws_is_cull_bgez_site(0xA001FFFCu), "last entry via KSEG1");
    CHECK(psx_ws_is_cull_bgez_site(0x00013F48u), "middle entry via KUSEG");
    CHECK(!psx_ws_is_cull_bgez_site(0x80013F3Cu), "below the first entry hit");
    CHECK(!psx_ws_is_cull_bgez_site(0x80013F44u), "between entries hit");
    CHECK(!psx_ws_is_cull_bgez_site(0x80013F4Cu), "between entries hit");
    CHECK(!psx_ws_is_cull_bgez_site(0x80020000u), "above the last entry hit");
    CHECK(!psx_ws_is_cull_bgez_site(0x00000000u), "address 0 hit");
    CHECK(!psx_ws_is_cull_bltz_site(0x80013F40u), "kinds leak into each other");
    CHECK(!psx_ws_is_cull_branch_keep_site(0x80013F40u), "kinds leak into each other");

    /* One entry, empty, negative count, NULL pointer. */
    const uint32_t one = 0x80010040u;
    gpu_ws_set_branch_cull_sites(NULL, 0, NULL, 0, &one, 1);
    CHECK(psx_ws_is_cull_branch_keep_site(one), "single entry missed");
    CHECK(!psx_ws_is_cull_branch_keep_site(one + 4), "single entry neighbour hit");
    CHECK(ws_explicit_bgez_n == 0, "re-set did not clear bgez");
    gpu_ws_set_branch_cull_sites(&one, -3, &one, 0, NULL, 5);
    CHECK(ws_explicit_bltz_n == 0 && ws_explicit_branch_keep_n == 0,
          "negative count or NULL list stored entries");
    CHECK(!psx_ws_is_cull_bltz_site(one), "empty list hit");

    /* The pre-existing setters share the store. */
    const uint32_t slti[] = { 0x80030010u, 0x80030000u };
    gpu_ws_set_explicit_cull_sites(NULL, 0, slti, 2, NULL, 0);
    CHECK(psx_ws_is_cull_slti_site(0x80030000u) &&
          psx_ws_is_cull_slti_site(0x80030010u) &&
          !psx_ws_is_cull_slti_site(0x80030008u), "slti_sites store");
    gpu_ws_set_explicit_cull_sites(NULL, 0, NULL, 0, NULL, 0);

    const uint32_t screen_x[] = { 0x80030020u, 0x00030010u, 0x80030020u };
    gpu_ws_set_cull_screen_x_sites(screen_x, 3);
    CHECK(ws_explicit_screen_x_n == 2, "screen_x_sites de-duplicated");
    CHECK(psx_ws_is_cull_screen_x_site(0xA0030020u) &&
          psx_ws_is_cull_screen_x_site(0x80030010u) &&
          !psx_ws_is_cull_screen_x_site(0x80030018u),
          "screen_x_sites uses physical addresses and exact lookup");
    gpu_ws_set_cull_screen_x_sites(NULL, 0);
    CHECK(!psx_ws_is_cull_screen_x_site(0x80030020u),
          "empty screen_x_sites clears prior entries");

    /* Cap: exactly 256 is silent and complete. */
    for (int i = 0; i < 300; i++)
        big_list[i] = 0x80040000u + 4u * (uint32_t)(299 - i); /* descending */
    char log[512];
    capture_stderr(set_bltz_256, log, sizeof log);
    CHECK(ws_explicit_bltz_n == 256, "256 sites stored %d", ws_explicit_bltz_n);
    CHECK(strstr(log, "exceed") == NULL, "a list at the cap was logged: %s", log);
    int hits = 0;
    for (int i = 0; i < 256; i++) hits += psx_ws_is_cull_bltz_site(big_list[i]);
    CHECK(hits == 256, "only %d of 256 sites found at the cap", hits);

    /* 300: logged, the first 256 in list order kept, the rest vanilla. */
    capture_stderr(set_bltz_300, log, sizeof log);
    CHECK(ws_explicit_bltz_n == 256, "over-long list stored %d", ws_explicit_bltz_n);
    CHECK(strstr(log, "[widescreen] bltz_sites: 300 sites exceed the "
                      "interpreter cap of 256") != NULL,
          "overflow not logged (got \"%s\")", log);
    hits = 0;
    for (int i = 0; i < 256; i++) hits += psx_ws_is_cull_bltz_site(big_list[i]);
    CHECK(hits == 256, "only %d of the first 256 sites found", hits);
    hits = 0;
    for (int i = 256; i < 300; i++) hits += psx_ws_is_cull_bltz_site(big_list[i]);
    CHECK(hits == 0, "%d sites past the cap were kept", hits);
    gpu_ws_set_branch_cull_sites(NULL, 0, NULL, 0, NULL, 0);

    /* Clip-edge width: 0 means the 320 default. */
    gpu_ws_set_clip_edge_x_load_sites(&one, 1, 0);
    CHECK(psx_ws_clip_edge_width() == 320u, "default width %u",
          psx_ws_clip_edge_width());
    gpu_ws_set_clip_edge_x_load_sites(&one, 1, 368);
    CHECK(psx_ws_clip_edge_width() == 368u, "explicit width");
    CHECK(psx_ws_is_cull_clip_edge_x_load_site(one), "clip-edge entry missed");
    gpu_ws_set_clip_edge_x_load_sites(NULL, 0, 0);

    /* sxy_read_sites keep their own width; 0 means the 320 default. */
    gpu_ws_set_sxy_read_sites(&one, 1, 0);
    CHECK(psx_ws_sxy_read_width() == 320u, "sxy_read default width %u",
          psx_ws_sxy_read_width());
    gpu_ws_set_sxy_read_sites(&one, 1, 512);
    CHECK(psx_ws_sxy_read_width() == 512u, "sxy_read explicit width");
    CHECK(psx_ws_is_cull_sxy_read_site(0xA0010040u), "sxy_read entry via KSEG1");
    CHECK(!psx_ws_is_cull_clip_edge_x_load_site(one), "kinds leak into each other");
    gpu_ws_set_sxy_read_sites(NULL, 0, 0);
    CHECK(!psx_ws_is_cull_sxy_read_site(one), "empty sxy_read_sites clears prior entries");
}

/* ---- helpers through a forced margin -------------------------------------- */
static void test_helpers(void) {
    gpu_ws_set_margin_override(0);
    CHECK(psx_ws_cull_bgez((uint32_t)-1) == 0 && psx_ws_cull_bgez(0) == 1,
          "bgez not vanilla at margin 0");
    CHECK(psx_ws_cull_bltz((uint32_t)-1) == 1, "bltz not vanilla at margin 0");
    CHECK(psx_ws_clip_edge_x(0, 320) == 0 && psx_ws_clip_edge_x(320, 320) == 320,
          "clip edge not identity at margin 0");

    gpu_ws_set_margin_override(53);
    CHECK(psx_ws_x_margin() == 53, "margin override");
    CHECK(psx_ws_cull_bgez((uint32_t)-53) == 1 && psx_ws_cull_bgez((uint32_t)-54) == 0,
          "bgez edge at margin 53");
    CHECK(psx_ws_cull_bltz((uint32_t)-53) == 0 && psx_ws_cull_bltz((uint32_t)-54) == 1,
          "bltz edge at margin 53");
    CHECK(psx_ws_clip_edge_x(0, 320) == (uint32_t)-53, "left bound -> -m");
    CHECK(psx_ws_clip_edge_x(320, 320) == 373u, "right bound -> W+m");
    CHECK(psx_ws_clip_edge_x(98, 320) == 98u && psx_ws_clip_edge_x(222, 320) == 222u,
          "interior (mirror) bounds must not move");
    CHECK(psx_ws_clip_edge_x(368, 368) == 421u && psx_ws_clip_edge_x(320, 368) == 320u,
          "width parameter");
    gpu_ws_set_margin_override(0);
}

/* ---- interpreted instructions ---------------------------------------------- */
static void test_interpreter(void) {
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram); /* every delay slot is a nop */

    const uint32_t bgez_site = CODE + 0x000, bgez_plain = CODE + 0x100;
    const uint32_t bltz_site = CODE + 0x010, bltz_plain = CODE + 0x110;
    const uint32_t bne_site  = CODE + 0x020, bne_plain  = CODE + 0x120;
    const uint32_t blez_site = CODE + 0x030, blez_plain = CODE + 0x130;
    const uint32_t lh_site   = CODE + 0x040, lh_plain   = CODE + 0x140;
    const uint32_t lhu_site  = CODE + 0x050, lw_site    = CODE + 0x060;
    const uint32_t sltiu_x_site = CODE + 0x070;
    const uint32_t lui_x_site = CODE + 0x080;
    const uint32_t bltz_x_site = CODE + 0x090;
    const uint32_t sltiu_x_plain = CODE + 0x170;
    const uint32_t sltu_x_site = CODE + 0x0A0, sltu_x_plain = CODE + 0x1A0;

    const uint32_t bgez = i_type(0x01, V0, 0x01, 3);  /* bgez v0,+3 */
    const uint32_t bltz = i_type(0x01, V0, 0x00, 3);  /* bltz v0,+3 */
    const uint32_t bne  = i_type(0x05, A0, 0, 3);     /* bne  a0,zero,+3 */
    const uint32_t blez = i_type(0x06, A0, 0, 3);     /* blez a0,+3 */
    const uint32_t lh   = i_type(0x21, A0, V0, 0x70); /* lh   v0,0x70(a0) */
    const uint32_t lhu  = i_type(0x25, A0, V0, 0x70); /* lhu  v0,0x70(a0) */
    const uint32_t lw   = i_type(0x23, A0, V0, 0x70); /* lw   v0,0x70(a0) */
    const uint32_t sltiu_x = i_type(0x0B, V1, V0, 0x200);
    const uint32_t lui_x = i_type(0x0F, 0, V1, 0x200);
    const uint32_t sltu_x = (V1 << 21) | (A0 << 16) | (V0 << 11) | 0x2Bu; /* sltu v0,v1,a0 */

    const uint32_t bltz_l[] = { bltz_site }, bgez_l[] = { bgez_site };
    const uint32_t keep_l[] = { bne_site, blez_site };
    const uint32_t clip_l[] = { lh_site, lhu_site, lw_site };
    const uint32_t screen_x_l[] = { sltiu_x_site, lui_x_site, bltz_x_site, sltu_x_site };
    gpu_ws_set_branch_cull_sites(bltz_l, 1, bgez_l, 1, keep_l, 2);
    gpu_ws_set_clip_edge_x_load_sites(clip_l, 3, 320);
    gpu_ws_set_cull_screen_x_sites(screen_x_l, 4);

    for (int pass = 0; pass < 2; pass++) {
        const int m = pass ? 53 : 0;
        gpu_ws_set_margin_override(m);

        cpu.gpr[V1] = (uint32_t)-53;
        CHECK(load(&cpu, sltiu_x_site, sltiu_x) == (m > 0 ? 1u : 0u),
              "explicit screen-X sltiu left margin, m=%d", m);
        cpu.gpr[V1] = 564;
        CHECK(load(&cpu, sltiu_x_site, sltiu_x) == (m > 0 ? 1u : 0u),
              "explicit screen-X sltiu right edge, m=%d", m);
        cpu.gpr[V1] = 565;
        CHECK(load(&cpu, sltiu_x_site, sltiu_x) == 0u,
              "explicit screen-X sltiu right margin, m=%d", m);
        cpu.gpr[V1] = (uint32_t)-53;
        CHECK(load(&cpu, sltiu_x_plain, sltiu_x) == 0u,
              "unlisted screen-X sltiu remains vanilla, m=%d", m);

        cpu.gpr[A0] = 320;
        cpu.gpr[V1] = (uint32_t)-100;
        (void)step(&cpu, sltu_x_site, sltu_x);
        CHECK(cpu.gpr[V0] == (m > 0 ? 1u : 0u),
              "explicit screen-X sltu left band, m=%d", m);
        cpu.gpr[V1] = (uint32_t)-300;
        (void)step(&cpu, sltu_x_site, sltu_x);
        CHECK(cpu.gpr[V0] == 0u, "explicit screen-X sltu past left reach, m=%d", m);
        cpu.gpr[V1] = (uint32_t)-100;
        (void)step(&cpu, sltu_x_plain, sltu_x);
        CHECK(cpu.gpr[V0] == 0u, "unlisted sltu remains vanilla, m=%d", m);

        cpu.gpr[V1] = 0;
        (void)step(&cpu, lui_x_site, lui_x);
        CHECK(cpu.gpr[V1] == (uint32_t)(0x200 + m) << 16,
              "explicit screen-X lui bound, m=%d", m);

        cpu.gpr[V0] = (uint32_t)-10 << 16;
        CHECK(branch_taken(&cpu, bltz_x_site, bltz) == (m == 0),
              "explicit screen-X high-half bltz at -10, m=%d", m);
        cpu.gpr[V0] = (uint32_t)-54 << 16;
        CHECK(branch_taken(&cpu, bltz_x_site, bltz) == 1,
              "explicit screen-X high-half bltz at -54, m=%d", m);

        /* bgez: x0 = -10 sits in the revealed band when m = 53. */
        cpu.gpr[V0] = (uint32_t)-10;
        CHECK(branch_taken(&cpu, bgez_site, bgez) == (m > 0),
              "bgez site, x=-10, m=%d", m);
        CHECK(!branch_taken(&cpu, bgez_plain, bgez), "unlisted bgez, m=%d", m);
        cpu.gpr[V0] = (uint32_t)-60;
        CHECK(!branch_taken(&cpu, bgez_site, bgez), "bgez site, x=-60, m=%d", m);
        cpu.gpr[V0] = 5;
        CHECK(branch_taken(&cpu, bgez_site, bgez), "bgez site, x=5, m=%d", m);

        /* bltz: rejects only past -m. */
        cpu.gpr[V0] = (uint32_t)-10;
        CHECK(branch_taken(&cpu, bltz_site, bltz) == (m == 0),
              "bltz site, x=-10, m=%d", m);
        CHECK(branch_taken(&cpu, bltz_plain, bltz), "unlisted bltz, m=%d", m);
        cpu.gpr[V0] = (uint32_t)-60;
        CHECK(branch_taken(&cpu, bltz_site, bltz), "bltz site, x=-60, m=%d", m);

        /* branch_keep: the reject is forced not-taken only while wide. */
        cpu.gpr[A0] = 7;
        CHECK(branch_taken(&cpu, bne_site, bne) == (m == 0),
              "bne keep site, m=%d", m);
        CHECK(branch_taken(&cpu, bne_plain, bne), "unlisted bne, m=%d", m);
        cpu.gpr[A0] = 0;
        CHECK(!branch_taken(&cpu, bne_site, bne), "bne keep site not taken, m=%d", m);
        CHECK(branch_taken(&cpu, blez_site, blez) == (m == 0),
              "blez keep site, m=%d", m);
        CHECK(branch_taken(&cpu, blez_plain, blez), "unlisted blez, m=%d", m);

        /* clip_edge_x_load: edges move out, interior bounds stay. */
        const uint32_t bound = 0x80100000u;
        cpu.gpr[A0] = bound - 0x70u;
        put_half(bound, 0);
        CHECK(load(&cpu, lh_site, lh) == (m ? (uint32_t)-m : 0u), "lh 0, m=%d", m);
        CHECK(load(&cpu, lh_plain, lh) == 0u, "unlisted lh 0, m=%d", m);
        put_half(bound, 320);
        CHECK(load(&cpu, lh_site, lh) == 320u + (uint32_t)m, "lh 320, m=%d", m);
        CHECK(load(&cpu, lhu_site, lhu) == 320u + (uint32_t)m, "lhu 320, m=%d", m);
        CHECK(load(&cpu, lh_plain, lh) == 320u, "unlisted lh 320, m=%d", m);
        put_half(bound, 98);
        CHECK(load(&cpu, lh_site, lh) == 98u, "lh mirror bound 98, m=%d", m);
        put_half(bound, 222);
        CHECK(load(&cpu, lhu_site, lhu) == 222u, "lhu mirror bound 222, m=%d", m);
        put_half(bound, 0xFFFF); /* -1 sign-extends for lh, 65535 for lhu */
        CHECK(load(&cpu, lh_site, lh) == 0xFFFFFFFFu, "lh -1, m=%d", m);
        CHECK(load(&cpu, lhu_site, lhu) == 0xFFFFu, "lhu 65535, m=%d", m);
        put_word(bound, 0);
        CHECK(load(&cpu, lw_site, lw) == (m ? (uint32_t)-m : 0u), "lw 0, m=%d", m);
        put_word(bound, 320);
        CHECK(load(&cpu, lw_site, lw) == 320u + (uint32_t)m, "lw 320, m=%d", m);
    }

    /* A configured width replaces 320 as the right edge. */
    gpu_ws_set_clip_edge_x_load_sites(clip_l, 3, 368);
    gpu_ws_set_margin_override(53);
    const uint32_t bound = 0x80100000u;
    cpu.gpr[A0] = bound - 0x70u;
    put_half(bound, 368);
    CHECK(load(&cpu, lh_site, lh) == 421u, "lh 368 with width 368");
    put_half(bound, 320);
    CHECK(load(&cpu, lh_site, lh) == 320u, "lh 320 is interior with width 368");

    gpu_ws_set_margin_override(-1);
    gpu_ws_set_branch_cull_sites(NULL, 0, NULL, 0, NULL, 0);
    gpu_ws_set_clip_edge_x_load_sites(NULL, 0, 0);
    gpu_ws_set_cull_screen_x_sites(NULL, 0);
}

/* A site listed in screen_x_sites and in another explicit list: the code
 * generator returns for the other list first, so the interpreter must too. */
static void test_screen_x_precedence(void) {
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram);

    const uint32_t sltu_keep = CODE + 0x200, sltu_scale = CODE + 0x210;
    const uint32_t sltu_only = CODE + 0x220, lui_signed = CODE + 0x230;
    const uint32_t lui_only = CODE + 0x240;
    const uint32_t sltu = (V1 << 21) | (A0 << 16) | (V0 << 11) | 0x2Bu; /* sltu v0,v1,a0 */
    const uint32_t lui = i_type(0x0F, 0, V1, 0x200);

    const uint32_t screen_x[] = { sltu_keep, sltu_scale, sltu_only,
                                  lui_signed, lui_only };
    const uint32_t keep_a[] = { sltu_keep }, keep_e[] = { sltu },
                   keep_r[] = { 0 };
    const uint32_t scale_a[] = { sltu_scale }, scale_e[] = { sltu },
                   scale_o[] = { 1 }, scale_h[] = { 160 };
    const uint32_t sb_a[] = { lui_signed }, sb_e[] = { lui };
    gpu_ws_set_cull_screen_x_sites(screen_x, 5);
    gpu_ws_set_cull_keep_sites(keep_a, keep_e, keep_r, 1);
    gpu_ws_set_cull_scale_sites(scale_a, scale_e, scale_o, scale_h, 1);
    gpu_ws_set_signed_x_bound_sites(sb_a, sb_e, 1);

    for (int pass = 0; pass < 2; pass++) {
        const int m = pass ? 53 : 0;
        gpu_ws_set_margin_override(m);

        /* -100 < 320 as unsigned is false; the band would accept it at m=53. */
        cpu.gpr[V1] = (uint32_t)-100;
        cpu.gpr[A0] = 320;
        (void)step(&cpu, sltu_only, sltu);
        CHECK(cpu.gpr[V0] == (m > 0 ? 1u : 0u),
              "screen_x sltu alone uses the band, m=%d", m);

        /* keep site (forced 0 while widened) beats the band */
        cpu.gpr[V0] = 7;
        (void)step(&cpu, sltu_keep, sltu);
        CHECK(cpu.gpr[V0] == 0u, "keep site beats screen_x sltu, m=%d", m);

        /* scale site beats the band: 0xFFFFFF9C < scaled(320) is false */
        cpu.gpr[V0] = 7;
        (void)step(&cpu, sltu_scale, sltu);
        CHECK(cpu.gpr[V0] == 0u, "scale site beats screen_x sltu, m=%d", m);

        /* signed_x_bound beats the screen_x lui edge */
        cpu.gpr[V1] = 0;
        (void)step(&cpu, lui_signed, lui);
        CHECK(cpu.gpr[V1] == (uint32_t)psx_ws_player_x_bound((int32_t)(0x200u << 16)),
              "signed_x_bound beats screen_x lui, m=%d", m);
        CHECK(m == 0 || cpu.gpr[V1] != (uint32_t)(0x200 + m) << 16,
              "signed_x_bound and screen_x lui differ while widened, m=%d", m);
        cpu.gpr[V1] = 0;
        (void)step(&cpu, lui_only, lui);
        CHECK(cpu.gpr[V1] == (uint32_t)(0x200 + m) << 16,
              "screen_x lui alone, m=%d", m);
    }


    gpu_ws_set_margin_override(-1);
    gpu_ws_set_cull_screen_x_sites(NULL, 0);
    gpu_ws_set_cull_keep_sites(NULL, NULL, NULL, 0);
    gpu_ws_set_cull_scale_sites(NULL, NULL, NULL, NULL, 0);
    gpu_ws_set_signed_x_bound_sites(NULL, NULL, 0);
}

/* screen_x_sites on a bgez whose register holds `SX << 16`: the left-edge
 * keep is taken while SX >= -m, an unlisted twin keeps the vanilla sign test,
 * and an address also in bgez_sites keeps the low-half form, as in codegen. */
static void test_screen_x_bgez_hi(void) {
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram);

    const uint32_t bgez_x_site = CODE + 0x300, bgez_x_plain = CODE + 0x310;
    const uint32_t bgez_both = CODE + 0x320;
    const uint32_t bgez = i_type(0x01, V0, 0x01, 3); /* bgez v0,+3 */
    const uint32_t screen_x[] = { bgez_x_site, bgez_both }, bgez_l[] = { bgez_both };
    gpu_ws_set_cull_screen_x_sites(screen_x, 2);
    gpu_ws_set_branch_cull_sites(NULL, 0, bgez_l, 1, NULL, 0);

    for (int pass = 0; pass < 2; pass++) {
        const int m = pass ? 53 : 0;
        gpu_ws_set_margin_override(m);

        cpu.gpr[V0] = (uint32_t)-10 << 16;
        CHECK(branch_taken(&cpu, bgez_x_site, bgez) == (m > 0),
              "explicit screen-X high-half bgez at -10, m=%d", m);
        CHECK(!branch_taken(&cpu, bgez_x_plain, bgez),
              "unlisted high-half bgez stays vanilla, m=%d", m);
        CHECK(!branch_taken(&cpu, bgez_both, bgez),
              "bgez_sites beats screen_x bgez, m=%d", m);
        cpu.gpr[V0] = ((uint32_t)-53 << 16) | 0xFFFFu;
        CHECK(branch_taken(&cpu, bgez_x_site, bgez) == (m > 0),
              "explicit screen-X high-half bgez at -53 with a fraction, m=%d", m);
        cpu.gpr[V0] = (uint32_t)-54 << 16;
        CHECK(!branch_taken(&cpu, bgez_x_site, bgez),
              "explicit screen-X high-half bgez at -54, m=%d", m);
        cpu.gpr[V0] = 5u << 16;
        CHECK(branch_taken(&cpu, bgez_x_site, bgez),
              "explicit screen-X high-half bgez at 5, m=%d", m);
    }

    gpu_ws_set_margin_override(-1);
    gpu_ws_set_cull_screen_x_sites(NULL, 0);
    gpu_ws_set_branch_cull_sites(NULL, 0, NULL, 0, NULL, 0);
}

/* [[widescreen.cull.sxy]] and the screen_x `slti rt, x, 0` form through
 * real interpreted instructions. The fold is Wild 9's triangle reject (with
 * its interleaved mfc2/sw/sub left in RAM); the interpreter must produce the
 * same word as the helper chain the recompiler emits, and treat a variant
 * with any other fold or consumer word as vanilla code. */
static uint32_t sxy(int x, int y) {
    return ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint16_t)(int16_t)x;
}
static void test_sxy_fold(void) {
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram);
    enum { AT = 1, T0 = 8, T3 = 11, S1 = 17, S4 = 20, S6 = 22 };
    const uint32_t base = CODE + 0x300;
    const uint32_t words[] = { 0x01110824u, 0x480B7000u, 0x02810824u, 0xAC880008u,
                               0x01610824u, 0x02084022u, 0x14200001u };
    for (uint32_t i = 0; i < 7; i++) put_word(base + 4u * i, words[i]);
    const uint32_t vertices[] = { 3 };
    const uint32_t fold_a[] = { base, base + 8u, base + 0x10u, 0 };
    const uint32_t fold_e[] = { words[0], words[2], words[4], 0 };
    const uint32_t regs[] = { T0, S4, T3, 0 };
    const uint32_t cons_a[] = { base + 0x18u }, cons_e[] = { words[6] };
    gpu_ws_set_sxy_cull_sites(vertices, fold_a, fold_e, regs, cons_a, cons_e, 1);
    const uint32_t screen_x[] = { base + 0x40u };
    gpu_ws_set_cull_screen_x_sites(screen_x, 1);
    const uint32_t slti_at_s6 = i_type(0x0A, S6, AT, 0);

    for (int pass = 0; pass < 2; pass++) {
        const int m = pass ? 53 : 0;
        gpu_ws_set_margin_override(m);
        const uint32_t cases[][3] = {
            { sxy(-60, 10), sxy(-53, 20), sxy(-100, 30) },  /* one in the band */
            { sxy(-60, 10), sxy(-54, 20), sxy(-100, 30) },  /* all left of -m */
            { sxy(-10, -1), sxy(100, -5), sxy(5, -9) },     /* all above */
            { sxy(10, 10), sxy(400, 20), sxy(-5, 30) },     /* on screen */
        };
        for (int c = 0; c < 4; c++) {
            cpu.gpr[S1] = 0x80008000u;
            cpu.gpr[T0] = cases[c][0];
            cpu.gpr[S4] = cases[c][1];
            cpu.gpr[T3] = cases[c][2];
            (void)step(&cpu, base, words[0]);
            (void)step(&cpu, base + 8u, words[2]);
            (void)step(&cpu, base + 0x10u, words[4]);
            const uint32_t native = psx_ws_cull_sxy_and(psx_ws_cull_sxy_and(
                psx_ws_cull_sxy_and(0x80008000u, cases[c][0]), cases[c][1]),
                cases[c][2]);
            const uint32_t vanilla = 0x80008000u & cases[c][0] & cases[c][1] & cases[c][2];
            CHECK(cpu.gpr[AT] == native, "interp sxy fold == emitted helper chain, case %d m=%d", c, m);
            if (m == 0)
                CHECK(cpu.gpr[AT] == vanilla, "sxy fold vanilla at 4:3, case %d", c);
        }
        CHECK(m == 0 || psx_ws_cull_sxy_and(psx_ws_cull_sxy_and(psx_ws_cull_sxy_and(
                  0x80008000u, sxy(-60, 10)), sxy(-53, 20)), sxy(-100, 30)) == 0u,
              "the band vertex keeps the triangle while widened");

        /* A variant whose consumer differs is vanilla code. */
        put_word(base + 0x18u, 0x10200001u);
        cpu.gpr[S1] = 0x80008000u;
        cpu.gpr[T0] = sxy(-60, 10);
        cpu.gpr[S4] = sxy(-53, 20);
        cpu.gpr[T3] = sxy(-100, 30);
        (void)step(&cpu, base, words[0]);
        (void)step(&cpu, base + 8u, words[2]);
        (void)step(&cpu, base + 0x10u, words[4]);
        CHECK(cpu.gpr[AT] == 0x8000u, "sxy variant with another consumer stays vanilla, m=%d", m);
        put_word(base + 0x18u, words[6]);

        /* An unlisted AND is vanilla. */
        cpu.gpr[S1] = 0x80008000u;
        (void)step(&cpu, base + 0x100u, words[0]);
        CHECK(cpu.gpr[AT] == (0x80008000u & cpu.gpr[T0]), "unlisted AND vanilla, m=%d", m);

        /* screen_x slti rt,x,0 with x = SX << 16. */
        cpu.gpr[S6] = (uint32_t)-5 << 16;
        (void)step(&cpu, base + 0x40u, slti_at_s6);
        CHECK(cpu.gpr[AT] == (m ? 0u : 1u), "screen_x slti keeps the band, m=%d", m);
        cpu.gpr[S6] = (uint32_t)-54 << 16;
        (void)step(&cpu, base + 0x40u, slti_at_s6);
        CHECK(cpu.gpr[AT] == 1u, "screen_x slti rejects x < -m, m=%d", m);
        cpu.gpr[S6] = (uint32_t)-5 << 16;
        (void)step(&cpu, base + 0x140u, slti_at_s6);
        CHECK(cpu.gpr[AT] == 1u, "unlisted slti vanilla, m=%d", m);
    }
    gpu_ws_set_margin_override(-1);
    gpu_ws_set_sxy_cull_sites(NULL, NULL, NULL, NULL, NULL, NULL, 0);
    gpu_ws_set_cull_screen_x_sites(NULL, 0);
    CHECK(g_psx_ws_sxy_cull_n == 0, "sxy sites cleared");
}

/* sxy_read_sites: an interpreted `mfc2 rt, SXYn` at a listed PC reads an X in
 * the revealed band as the screen edge (0 or width - 1), the Y half unchanged;
 * the same read elsewhere, or of a non-SXY register, is vanilla. Micro Maniacs
 * (512-wide) folds three such reads with AND and masks 0xF3008600. */
static void test_sxy_read(void) {
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram);
    memset(gte_data_regs, 0, sizeof gte_data_regs);
    const uint32_t site = CODE + 0x400, plain = CODE + 0x500;
    const uint32_t sz1_site = CODE + 0x404;
    const uint32_t mfc2_sxy0 = (0x12u << 26) | (V0 << 16) | (12u << 11); /* mfc2 v0,SXY0 */
    const uint32_t mfc2_sxyp = (0x12u << 26) | (V0 << 16) | (15u << 11); /* mfc2 v0,SXYP */
    const uint32_t mfc2_sz1  = (0x12u << 26) | (V0 << 16) | (17u << 11); /* mfc2 v0,SZ1 */
    const uint32_t sites[] = { site, sz1_site };
    gpu_ws_set_sxy_read_sites(sites, 2, 512);

    for (int pass = 0; pass < 2; pass++) {
        const int m = pass ? 85 : 0;
        gpu_ws_set_margin_override(m);
        const struct { int x, want_x; } cases[] = {
            { -1, 0 }, { -85, 0 }, { -86, -86 }, { 0, 0 }, { 511, 511 },
            { 512, 511 }, { 596, 511 }, { 597, 597 },
        };
        for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
            const uint32_t word = sxy(cases[c].x, -7);
            const uint32_t want = m ? sxy(cases[c].want_x, -7) : word;
            gte_data_regs[12] = word;
            (void)step(&cpu, site, mfc2_sxy0);
            CHECK(cpu.gpr[V0] == want, "sxy_read SXY0 x=%d, m=%d: 0x%08X",
                  cases[c].x, m, cpu.gpr[V0]);
            gte_data_regs[15] = word;
            (void)step(&cpu, site, mfc2_sxyp);
            CHECK(cpu.gpr[V0] == want, "sxy_read SXYP x=%d, m=%d", cases[c].x, m);
            (void)step(&cpu, plain, mfc2_sxy0);
            CHECK(cpu.gpr[V0] == word, "unlisted mfc2 vanilla, x=%d, m=%d", cases[c].x, m);
        }
        gte_data_regs[17] = 0xFFFFu; /* SZ1 = 65535: X -1 if it were an SXY */
        (void)step(&cpu, sz1_site, mfc2_sz1);
        CHECK(cpu.gpr[V0] == 0xFFFFu, "listed mfc2 of SZ1 vanilla, m=%d", m);

        /* The fold: one vertex in the right band keeps the triangle. */
        const uint32_t mask = 0xF3008600u;
        const uint32_t v[3] = { sxy(530, 40), sxy(700, 50), sxy(600, 60) };
        uint32_t acc = 0xFFFFFFFFu;
        for (int i = 0; i < 3; i++) {
            gte_data_regs[12] = v[i];
            (void)step(&cpu, site, mfc2_sxy0);
            acc &= cpu.gpr[V0];
        }
        CHECK(((acc & mask) != 0) == (m == 0),
              "right-band vertex keeps the primitive only while widened, m=%d", m);
    }
    gpu_ws_set_margin_override(-1);
    gpu_ws_set_sxy_read_sites(NULL, 0, 0);
    memset(gte_data_regs, 0, sizeof gte_data_regs);
}

static void test_masked_reject(void) {
    CPUState cpu = {0};
    memset(test_ram, 0, sizeof test_ram);
    const uint32_t site = CODE + 0x200;
    const uint32_t word = i_type(5, A0, 0, 3);
    const uint32_t mask = 0xFFFF0000u;
    gpu_ws_set_masked_reject_sites(&site, &word, &mask, 1);
    for (int margin = 0; margin <= 53; margin += 53) {
        gpu_ws_set_margin_override(margin);
        cpu.gpr[A0] = 0xFE00u;
        CHECK(branch_taken(&cpu, site, word) == (margin == 0), "packed X reject at margin %d", margin);
        CHECK(cpu.gpr[A0] == 0xFE00u, "packed cull preserves guest flags");
        CHECK(branch_taken(&cpu, site + 0x40, word), "unlisted packed branch stays vanilla");
        cpu.gpr[V0] = 0;
        CHECK(branch_taken(&cpu, site, i_type(5, A0, V0, 3)), "mismatched word stays vanilla");
        cpu.gpr[A0] = 0xFF00FE00u;
        CHECK(branch_taken(&cpu, site, word), "packed Y reject retained at margin %d", margin);
        cpu.gpr[A0] = 0;
        CHECK(!branch_taken(&cpu, site, word), "zero flags stay visible");
    }
    gpu_ws_set_masked_reject_sites(NULL, NULL, NULL, 0);
    gpu_ws_set_margin_override(-1);
}

static void test_gte_summary_reject(void) {
    CPUState cpu = {0};
    const uint32_t site = CODE + 0x240;
    const uint32_t word = i_type(1, A0, 0, 3);
    const uint32_t mask = 0x7F87A000u;
    gpu_ws_set_masked_reject_sites(&site, &word, &mask, 1);
    for (int margin = 0; margin <= 53; margin += 53) {
        gpu_ws_set_margin_override(margin);
        cpu.gpr[A0] = 0x80004000u;
        CHECK(branch_taken(&cpu, site, word) == (margin == 0), "GTE X-only summary at margin %d", margin);
        CHECK(cpu.gpr[A0] == 0x80004000u, "GTE mask preserves architectural FLAG copy");
        CHECK(branch_taken(&cpu, site + 0x40, word), "unlisted GTE branch stays vanilla");
        CHECK(!branch_taken(&cpu, site, i_type(1, A0, 1, 3)), "wrong GTE full word keeps BGEZ predicate");
        const uint32_t flags[] = {0x80002000u, 0x80020000u, 0x80040000u, 0xC0000000u};
        for (unsigned i = 0; i < sizeof flags / sizeof flags[0]; ++i) {
            cpu.gpr[A0] = flags[i];
            CHECK(branch_taken(&cpu, site, word), "GTE Y/depth flags retain rejection");
        }
        cpu.gpr[A0] = 0x00401000u;
        CHECK(!branch_taken(&cpu, site, word), "positive non-summary flags do not reject");
    }
    gpu_ws_set_masked_reject_sites(NULL, NULL, NULL, 0);
    gpu_ws_set_margin_override(-1);
}

static void test_wide_nclip_branches(void) {
    CPUState cpu = {0};
    ws_xnum = 3; ws_xden = 4; ws_mode = 0;
    ws_precise_nclip_cfg = 1;
    precise_sign_valid = 1; precise_sign = 1;
    const uint32_t sites[] = {CODE+0x300,CODE+0x340,CODE+0x380};
    const uint32_t words[] = {i_type(6,A0,0,3),i_type(7,A0,0,3),i_type(1,A0,1,3)};
    psx_mod_set_native_wide_nclip_sites(sites,words,3);
    for (int margin=0;margin<=53;margin+=53) {
        gpu_ws_set_margin_override(margin);
        cpu.gpr[A0]=0;
        CHECK(branch_taken(&cpu,sites[0],words[0]) == (margin==0), "BLEZ native zero vs precise positive");
        CHECK(branch_taken(&cpu,sites[1],words[1]) == (margin!=0), "BGTZ native zero vs precise positive");
        CHECK(cpu.gpr[A0]==0, "winding helper leaves guest MAC0 register alone");
        cpu.gpr[A0]=(uint32_t)-1;
        CHECK(branch_taken(&cpu,sites[2],words[2]) == (margin!=0), "BGEZ exact keep predicate");
        CHECK(branch_taken(&cpu,sites[0]+4,words[0]), "unlisted twin stays native");
        cpu.gpr[V0]=(uint32_t)-1;
        CHECK(branch_taken(&cpu,sites[0],i_type(6,V0,0,3)), "wrong full word stays native");
    }
    precise_sign_valid=0; gpu_ws_set_margin_override(53); cpu.gpr[A0]=0;
    CHECK(branch_taken(&cpu,sites[0],words[0]), "missing precision stays native");
    precise_sign_valid=1; precise_sign=-1;
    previous_sign_valid=1; previous_sign=1;
    psx_mod_set_native_wide_nclip_previous_site(sites[1],words[1]);
    CHECK(branch_taken(&cpu,sites[1],words[1]), "first quad branch selects preceding positive winding");
    CHECK(!branch_taken(&cpu,sites[2],words[2]), "second quad branch selects latest negative winding");
    previous_sign_valid=0;
    CHECK(!branch_taken(&cpu,sites[1],words[1]), "missing preceding winding cannot use latest result");
    previous_sign_valid=1; gpu_ws_set_margin_override(0);
    CHECK(!branch_taken(&cpu,sites[1],words[1]), "preceding winding is disabled in native 4:3");
    gpu_ws_set_margin_override(53);
    psx_mod_set_native_wide_nclip_sites(sites,words,3);
    CHECK(!branch_taken(&cpu,sites[1],words[1]), "registration resets preceding-result bindings");
    /* Gex-style handedness reversal must undo the operand negation for raw
     * provenance, then reverse the precise sign for the original predicate. */
    enforce_raw_mac0=1; expected_raw_mac0=19; precise_sign=-1;
    cpu.gpr[A0]=(uint32_t)-19;
    CHECK(!branch_taken(&cpu,sites[2],words[2]), "unproven negation stays native");
    psx_mod_set_native_wide_nclip_negated_site(sites[2],words[2],1);
    CHECK(branch_taken(&cpu,sites[2],words[2]), "negated operand retains raw provenance and reversed sign");
    CHECK(cpu.gpr[A0]==(uint32_t)-19, "negation recovery leaves guest operand untouched");
    cpu.gpr[A0]=(uint32_t)-20;
    CHECK(!branch_taken(&cpu,sites[2],words[2]), "stale raw operand cannot recover");
    cpu.gpr[A0]=0; expected_raw_mac0=0; precise_sign=1;
    CHECK(!branch_taken(&cpu,sites[2],words[2]), "zero raw MAC0 still uses proven negative winding");
    psx_mod_set_native_wide_nclip_negated_site(sites[2],words[2],0);
    CHECK(branch_taken(&cpu,sites[2],words[2]), "zero raw MAC0 with original polarity");
    psx_mod_set_native_wide_nclip_negated_site(sites[2],words[2],1);
    gpu_ws_set_margin_override(0);
    CHECK(branch_taken(&cpu,sites[2],words[2]), "negation recovery inactive at native aspect");
    gpu_ws_set_margin_override(53);
    psx_mod_set_native_wide_nclip_sites(sites,words,3);
    CHECK(branch_taken(&cpu,sites[2],words[2]), "base registration resets negation");
    psx_mod_set_native_wide_nclip_previous_site(sites[2],words[2]);
    psx_mod_set_native_wide_nclip_negated_site(sites[2],words[2],1);
    previous_sign=-1;
    CHECK(branch_taken(&cpu,sites[2],words[2]), "negation and preceding-result provenance compose");
    enforce_raw_mac0=0;
    psx_mod_set_native_wide_nclip_sites(NULL,NULL,0);
    ws_precise_nclip_cfg=0; ws_xnum=ws_xden=1;
    gpu_ws_set_margin_override(-1);
}

/* [[widescreen.cull.window]] through real interpreted instructions: Final
 * Fantasy VII FIELD.BIN's two layers at their load addresses (layer 1 has a
 * nop delay slot before the upper test; in layer 2 the upper test IS the lower
 * branch's delay slot, run by exec_delay_slot). The lower site and upper test
 * widen only while all five words in RAM match; the lower test and branches
 * stay vanilla. */
static const uint32_t win_l1_a[5] = { 0x800A3764u, 0x800A3768u, 0x800A376Cu,
                                      0x800A3774u, 0x800A3778u };
static const uint32_t win_l1_w[5] = { 0x2482FEB0u, 0x0043102Au, 0x10400011u,
                                      0x0064102Au, 0x1040000Fu };
static const uint32_t win_l2_a[5] = { 0x800A3858u, 0x800A385Cu, 0x800A3860u,
                                      0x800A3864u, 0x800A3868u };
static const uint32_t win_l2_w[5] = { 0x2482FEB0u, 0x0043102Au, 0x1040003Bu,
                                      0x0064102Au, 0x10400039u };

static void put_window(const uint32_t *a, const uint32_t *w) {
    for (int k = 0; k < 5; k++) put_word(a[k], w[k]);
}

/* Runs the lower site and lower test of a window, then the lower branch (its
 * delay slot comes from RAM) and, unless the upper test was that delay slot,
 * the upper test. Reports the bound, both test results and the branch. */
typedef struct { uint32_t lo, lower_keep, upper_keep; int lower_taken; } WinRun;
static WinRun run_window(CPUState *cpu, const uint32_t *a, uint32_t cam, uint32_t x) {
    enum { V0r = 2, V1r = 3, A0r = 4 };
    WinRun r;
    cpu->gpr[A0r] = cam;
    cpu->gpr[V1r] = x;
    (void)step(cpu, a[0], fetch_word(a[0] & 0x1FFFFFFFu));
    r.lo = cpu->gpr[V0r];
    (void)step(cpu, a[1], fetch_word(a[1] & 0x1FFFFFFFu));
    r.lower_keep = cpu->gpr[V0r];
    const uint32_t br = fetch_word(a[2] & 0x1FFFFFFFu);
    const uint32_t target = a[2] + 4u + ((uint32_t)(int32_t)(int16_t)(br & 0xFFFFu) << 2);
    const uint32_t next = step(cpu, a[2], br);
    r.lower_taken = next == target;
    if (a[3] != a[2] + 4u) {
        cpu->gpr[A0r] = cam;
        cpu->gpr[V1r] = x;
        (void)step(cpu, a[3], fetch_word(a[3] & 0x1FFFFFFFu));
    }
    r.upper_keep = cpu->gpr[V0r];
    return r;
}

static void test_cull_window(void) {
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram);
    put_window(win_l1_a, win_l1_w);
    put_window(win_l2_a, win_l2_w);
    uint32_t addrs[10], words[10];
    for (int k = 0; k < 5; k++) {
        addrs[k] = win_l1_a[k]; words[k] = win_l1_w[k];
        addrs[5 + k] = win_l2_a[k]; words[5 + k] = win_l2_w[k];
    }
    gpu_ws_set_cull_window_sites(addrs, words, 2);
    CHECK(g_psx_ws_cull_window_n == 2, "two window sites stored");

    const uint32_t cam = 400u, W = 0x150u;
    for (int layer = 0; layer < 2; layer++) {
        const uint32_t *a = layer ? win_l2_a : win_l1_a;
        for (int pass = 0; pass < 2; pass++) {
            const int m = pass ? 53 : 0;
            gpu_ws_set_margin_override(m);
            /* x on both sides of the (widened) lower and upper edges. */
            const struct { uint32_t x; } xs[] = {
                { cam - W - 54u }, { cam - W - 53u }, { cam - W - 52u },
                { cam - W }, { cam - W + 1u }, { cam - 1u }, { cam },
                { cam + 52u }, { cam + 53u }, { cam + 54u },
            };
            for (unsigned i = 0; i < sizeof xs / sizeof xs[0]; i++) {
                const uint32_t x = xs[i].x;
                const WinRun r = run_window(&cpu, a, cam, x);
                const uint32_t want_lo = cam - W - (uint32_t)m;
                CHECK(r.lo == want_lo, "layer %d m=%d: lower bound 0x%08X want 0x%08X",
                      layer + 1, m, r.lo, want_lo);
                const uint32_t want_lower = (int32_t)want_lo < (int32_t)x ? 1u : 0u;
                CHECK(r.lower_keep == want_lower, "layer %d m=%d x=%d: lower test",
                      layer + 1, m, (int)x);
                CHECK(r.lower_taken == (want_lower == 0u),
                      "layer %d m=%d x=%d: lower branch follows the lower test",
                      layer + 1, m, (int)x);
                const uint32_t want_upper = (int32_t)x < (int32_t)cam + m ? 1u : 0u;
                CHECK(r.upper_keep == want_upper, "layer %d m=%d x=%d: upper test %u want %u",
                      layer + 1, m, (int)x, r.upper_keep, want_upper);
                if (m == 0) {
                    CHECK(r.lo == cam - W && r.lower_keep == ((int32_t)(cam - W) < (int32_t)x) &&
                              r.upper_keep == ((int32_t)x < (int32_t)cam),
                          "layer %d x=%d: vanilla at margin 0", layer + 1, (int)x);
                }
            }
            /* The upper branch is the guest's own beq on the upper result. */
            cpu.gpr[2] = 0;
            uint32_t next = step(&cpu, a[4], fetch_word(a[4] & 0x1FFFFFFFu));
            CHECK(next != a[4] + 8u, "upper branch taken on 0, layer %d", layer + 1);
            cpu.gpr[2] = 1;
            next = step(&cpu, a[4], fetch_word(a[4] & 0x1FFFFFFFu));
            CHECK(next == a[4] + 8u, "upper branch falls through on 1, layer %d", layer + 1);
        }
    }

    /* Boundaries at m = 53, layer 1. */
    gpu_ws_set_margin_override(53);
    WinRun r = run_window(&cpu, win_l1_a, cam, cam - W - 53u);
    CHECK(r.lower_keep == 0u && r.lower_taken, "x = CAM - W - m is rejected");
    r = run_window(&cpu, win_l1_a, cam, cam - W - 52u);
    CHECK(r.lower_keep == 1u && !r.lower_taken, "x = CAM - W - m + 1 is kept");
    r = run_window(&cpu, win_l1_a, cam, cam + 52u);
    CHECK(r.upper_keep == 1u, "x = CAM + m - 1 is kept");
    r = run_window(&cpu, win_l1_a, cam, cam + 53u);
    CHECK(r.upper_keep == 0u, "x = CAM + m is rejected");

    /* A different word in any one slot leaves every instruction vanilla. */
    const uint32_t wrong[5] = { 0x2482FEB1u, 0x0043182Au, 0x14400000u,
                                0x0065102Au, 0x14400000u };
    for (int layer = 0; layer < 2; layer++) {
        const uint32_t *a = layer ? win_l2_a : win_l1_a;
        const uint32_t *w = layer ? win_l2_w : win_l1_w;
        for (int slot = 0; slot < 5; slot++) {
            const uint32_t bad = slot == 2 || slot == 4 ? (w[slot] | 0x04000000u) : wrong[slot];
            put_word(a[slot], bad);
            const uint32_t x = cam - W - 10u;   /* in the revealed left band */
            cpu.gpr[4] = cam; cpu.gpr[3] = x;
            (void)step(&cpu, a[0], fetch_word(a[0] & 0x1FFFFFFFu));
            const uint32_t imm0 = (uint32_t)(int32_t)(int16_t)(fetch_word(a[0] & 0x1FFFFFFFu) & 0xFFFFu);
            CHECK(cpu.gpr[2] == cam + imm0, "layer %d slot %d wrong: lower site vanilla",
                  layer + 1, slot);
            cpu.gpr[4] = cam; cpu.gpr[3] = cam + 10u;   /* in the revealed right band */
            cpu.gpr[5] = cam;
            (void)step(&cpu, a[3], fetch_word(a[3] & 0x1FFFFFFFu));
            const uint32_t w3 = fetch_word(a[3] & 0x1FFFFFFFu);
            const uint32_t vanilla_upper =
                (int32_t)cpu.gpr[(w3 >> 21) & 31u] < (int32_t)cpu.gpr[(w3 >> 16) & 31u];
            CHECK(cpu.gpr[(w3 >> 11) & 31u] == vanilla_upper && vanilla_upper == 0u,
                  "layer %d slot %d wrong: upper test vanilla", layer + 1, slot);
            put_word(a[slot], w[slot]);
        }
    }

    /* The same words at an unlisted address are vanilla. */
    const uint32_t twin = 0x800B0000u;
    for (int k = 0; k < 5; k++) put_word(twin + 4u * (uint32_t)k, win_l1_w[k]);
    cpu.gpr[4] = cam;
    (void)step(&cpu, twin, win_l1_w[0]);
    CHECK(cpu.gpr[2] == cam - W, "unlisted addiu vanilla");
    cpu.gpr[3] = cam + 10u;
    (void)step(&cpu, twin + 12u, win_l1_w[3]);
    CHECK(cpu.gpr[2] == 0u, "unlisted slt vanilla");

    gpu_ws_set_margin_override(-1);
    gpu_ws_set_cull_window_sites(NULL, NULL, 0);
    CHECK(g_psx_ws_cull_window_n == 0, "window sites cleared");
}

/* auto_screen_x: a loaded X is rejected at the widened edge, the bound of a
 * counted loop is not moved (ws_cull_edge_codegen_test covers the same pair in
 * native code). */
static void test_auto_screen_x_loop_bound(void) {
    static const uint32_t tiles[] = {
        0x26420010u,            /* top: addiu v0,s2,16 */
        0xA4720000u,            /* sh    s2,0(v1) */
        0x00409021u,            /* move  s2,v0 */
        0x2A420140u,            /* slti  v0,s2,0x140 */
        0x1440FFFBu, 0u,        /* bnez  v0,top */
        0x288200F0u };          /* slti  v0,a0,0xF0: the height compare */
    static const uint32_t verts[] = {
        0x84920000u,            /* top: lh s2,0(a0) */
        0x24840004u, 0u,
        0x2A420140u, 0x1440FFFBu, 0u, 0x288200F0u };
    const uint32_t w = 0x140u, h = 0xF0u, loop = CODE + 0x400, real = CODE + 0xC00;
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    memset(test_ram, 0, sizeof test_ram);
    for (int i = 0; i < 7; i++) {
        put_word(loop + 4u * (uint32_t)i, tiles[i]);
        put_word(real + 4u * (uint32_t)i, verts[i]);
    }
    gpu_ws_set_cull_imms(&w, 1, &h, 1);
    gpu_ws_set_auto_hooks(1, 0);
    for (int m = 0; m <= 53; m += 53) {
        gpu_ws_set_margin_override(m);
        cpu.gpr[18] = 336;
        CHECK(load(&cpu, real + 12, verts[3]) == (m ? 1u : 0u), "loaded X, m=%d", m);
        CHECK(load(&cpu, loop + 12, tiles[3]) == 0u, "loop bound moved, m=%d", m);
        cpu.gpr[18] = 304;
        CHECK(load(&cpu, loop + 12, tiles[3]) == 1u, "last tile dropped, m=%d", m);
    }
    gpu_ws_set_margin_override(0);
    gpu_ws_set_auto_hooks(0, 0);
}

int main(int argc, char **argv) {
    if (argc > 1) s_capture_path = argv[1];
    test_store();
    test_helpers();
    test_auto_screen_x_loop_bound();
    test_interpreter();
    test_screen_x_precedence();
    test_screen_x_bgez_hi();
    test_masked_reject();
    test_sxy_fold();
    test_sxy_read();
    test_gte_summary_reject();
    test_wide_nclip_branches();
    test_cull_window();
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    puts("PASS explicit cull-site store (sort, de-dup, cap, log) and interpreted "
         "bgez/bltz/branch-keep/clip-edge/sxy-read sites at margin 0 and 53");
    return 0;
}
