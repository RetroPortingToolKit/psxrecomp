/* A call from interpreted code into game text that dispatch refuses continues
 * at the target; it does not nest a host dispatch that waits for the return
 * address (issue #1155).
 *
 * 0x40000-0x41FFF is boot-EXE text a mod patched: clean pages whose bytes
 * differ, so dispatch refuses them and they are interpreted. A caller loops
 * over a routine that returns to $ra+4, not $ra: the nested dispatch never saw
 * its return address, and one host frame per call stayed behind until the
 * stack guard stopped the game. psx_dispatch_call is a working trampoline
 * here, so its depth is that leak.
 *
 * Controls: a call into code nothing refuses still nests one dispatch, and the
 * guest ends in compiled text at 0x42000 with every call made.
 *
 * Production dirty_ram_interp.c (test_interp_refused_text_call.py links it);
 * memory and dispatch answers are seams, everything else aborts. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cpu_state.h"

/* Hooks of the interpreter that this fixture does not look at. */
void psx_interpreted_instruction_check(uint32_t pc) { (void)pc; }
void psx_pgxp_load_delay_discard(void) {}
/* No widescreen site is declared. */
int psx_ws_is_signed_x_bound_site(uint32_t pc, uint32_t instr) { (void)pc; (void)instr; return 0; }
int psx_ws_is_cull_plane_nx_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_is_cull_xclip_load_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_is_cull_bias_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_is_cull_depth_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_angle_site(uint32_t pc, uint32_t instr, uint32_t *out) { (void)pc; (void)instr; (void)out; return 0; }
int psx_ws_backdrop_preload(void) { return 0; }
int psx_ws_auto_cull_on(void) { return 0; }
int psx_ws_is_cull_bias_lower_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_is_cull_clip_edge_x_load_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_is_local_viewport_width_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_is_cull_branch_keep_site(uint32_t pc) { (void)pc; return 0; }
int psx_ws_nclip_branch(uint32_t pc, uint32_t instr, int32_t mac0, int vanilla) {
    (void)pc; (void)instr; (void)mac0; return vanilla;
}
int psx_ws_is_cull_screen_x_site(uint32_t pc) { (void)pc; return 0; }

/* No mod hooks are active in this interpreter fixture. */
uint32_t g_psx_mod_instruction_hooks = 0;
uint32_t g_psx_mod_function_entry_hooks = 0;
int g_psx_mod_immediate_live = 0;
int (*g_psx_func_override_hook)(CPUState *cpu, uint32_t phys) = 0;
int g_psx_call_bail = 0;

int dirty_ram_dispatch(CPUState *cpu, uint32_t addr, uint32_t stop_addr);
extern uint64_t g_dirty_ram_refused_text_calls;

uint32_t g_psx_ram_size = 0x00200000u;
uint32_t g_psx_ram_mask = 0x001FFFFFu;
static uint8_t ram[0x00200000u];                      /* zero = NOP */
uint8_t *memory_get_ram_ptr(void) { return ram; }
uint32_t psx_read_word(uint32_t a) { (void)a; return 0; }

/* The only overwritten page is outside game text. */
int dirty_ram_is_dirty(uint32_t phys) { return ((phys & 0x1FFFFFFFu) >> 12) == 0x60u; }
int psx_game_address_in_text(uint32_t addr) {
    const uint32_t p = addr & 0x1FFFFFFFu;
    return p >= 0x40000u && p < 0x50000u;
}
int psx_game_text_native_ok(uint32_t addr) {
    return psx_game_address_in_text(addr) && ((addr & 0x1FFFFFFFu) >> 12) >= 0x42u;
}
int psx_game_text_native_ok_full(uint32_t addr) { return psx_game_text_native_ok(addr); }
int psx_is_dispatchable(uint32_t pc) { (void)pc; return 1; }

static int s_compiled_end;
int psx_dispatch_game_compiled(CPUState *cpu, uint32_t addr) {
    s_compiled_end = addr == 0x80042000u;
    cpu->pc = 0;
    return 1;
}

/* The generated call trampoline: run until the return address comes up. */
static int s_depth, s_max_depth, s_nested_calls;
void psx_dispatch_call(CPUState *cpu, uint32_t addr, uint32_t return_addr) {
    ++s_nested_calls;
    if (++s_depth > s_max_depth) s_max_depth = s_depth;
    if (addr == 0x80061000u) { cpu->pc = 0; --s_depth; return; }  /* the control */
    cpu->pc = addr;
    while (cpu->pc && !s_compiled_end && cpu->pc != return_addr)
        dirty_ram_dispatch(cpu, cpu->pc, return_addr);
    if (cpu->pc == return_addr) cpu->pc = 0;
    --s_depth;
}

/* No interrupt is pending; no kernel slot, overlay, mod hook or thread switch
 * applies on this path. */
int psx_get_in_exception(void) { return 0; }
int psx_deferred_switch_is_pending(void) { return 0; }
void psx_check_interrupts(CPUState *cpu) { (void)cpu; }
void psx_check_interrupts_at(CPUState *cpu, uint32_t resume_pc) { (void)cpu; (void)resume_pc; }
int psx_interrupts_checked_at_current_cycle(uint32_t pc) { (void)pc; return 1; }
void psx_rfe_escape_check(CPUState *cpu) { (void)cpu; }
int psx_kernel_bless_dispatchable(uint32_t phys) { (void)phys; return 0; }
int psx_kernel_patch_range_ends_at(uint32_t phys) { (void)phys; return 0; }
void dirty_ram_mark_executable_range(uint32_t phys, uint32_t len) { (void)phys; (void)len; }
void fntrace_maybe_mark_game_started(CPUState *cpu, uint32_t addr) { (void)cpu; (void)addr; }
int overlay_fp_enabled(void) { return 0; }
int overlay_loader_dispatch(CPUState *cpu, uint32_t addr) { (void)cpu; (void)addr; return 0; }
int overlay_loader_call_native(CPUState *cpu, uint32_t addr) { (void)cpu; (void)addr; return 0; }
int overlay_loader_is_candidate(uint32_t phys) { (void)phys; return 0; }
int psx_overlay_dispatch(CPUState *cpu, uint32_t addr) { (void)cpu; (void)addr; return 0; }
int psx_overlay_static_can_dispatch(uint32_t addr) { (void)addr; return 0; }
uint32_t psx_overlay_resident_crc_at(uint32_t phys, int *valid) {
    (void)phys; *valid = 0; return 0;
}
int psx_mod_function_entry(CPUState *cpu, uint32_t addr) { (void)cpu; (void)addr; return 0; }
int psx_mod_try_function_replacement(CPUState *cpu, uint32_t addr) { (void)cpu; (void)addr; return 0; }
/* [[draw_distance.clamp]] is off: fixture_link would stub this data symbol as a
 * function, whose code bytes read as non-zero and run the clamp lookup. */
int g_psx_draw_distance_clamp_live = 0;
/* The segment-miss recorder sees every clean game-text miss; nothing to record. */
int psx_game_is_function_entry(uint32_t addr) { (void)addr; return 0; }
uint32_t psx_segment_miss_note(uint32_t addr, int (*is_entry)(uint32_t),
                               uint32_t ra, uint32_t sp, uint32_t frame) {
    (void)addr; (void)is_entry; (void)ra; (void)sp; (void)frame; return 0;
}
uint64_t s_frame_count;
void psx_ra_tripwire(CPUState *cpu, uint32_t a, uint32_t b, uint32_t c) {
    (void)cpu; (void)a; (void)b; (void)c;
}
void psx_pgxp_alu(CPUState *cpu, uint32_t insn, uint32_t r, uint32_t a, uint32_t b) {
    (void)cpu; (void)insn; (void)r; (void)a; (void)b;
}

static int failures;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: " __VA_ARGS__); ++failures; } } while (0)

static void put(uint32_t a, uint32_t w) { memcpy(ram + (a & 0x1FFFFFu), &w, 4); }
#define ADDIU(rt, rs, imm) (0x24000000u | ((uint32_t)(rs) << 21) | ((uint32_t)(rt) << 16) | ((uint32_t)(imm) & 0xFFFFu))
#define JAL(t)  (0x0C000000u | (((t) >> 2) & 0x03FFFFFFu))
#define J(t)    (0x08000000u | (((t) >> 2) & 0x03FFFFFFu))
#define JALR_T9 0x0320F809u
#define JR_RA   0x03E00008u
#define BGTZ(rs, words) (0x1C000000u | ((uint32_t)(rs) << 21) | ((uint32_t)(words) & 0xFFFFu))
enum { S0 = 16, S1 = 17, T9 = 25, RA = 31, CALLS = 600 };

static void start(CPUState *cpu, uint32_t pc) {
    memset(cpu, 0, sizeof *cpu);
    cpu->read_word = psx_read_word;
    cpu->pc = pc;
    cpu->gpr[29] = 0x801FFF00u;
    cpu->gpr[S0] = CALLS;
    s_depth = s_max_depth = s_nested_calls = s_compiled_end = 0;
    g_psx_call_bail = 0;
}

static void call_loop(uint32_t call, const char *what) {
    CPUState cpu;
    put(0x40100, call);                    /* call 0x80041000 */
    put(0x40104, ADDIU(S0, S0, -1));       /* delay slot */
    put(0x40108, 0);                       /* $ra: never reached */
    put(0x4010C, BGTZ(S0, -4));            /* $ra+4: loop */
    put(0x40110, 0);
    put(0x40114, J(0x80042000u));          /* compiled text */
    put(0x40118, 0);
    put(0x41000, ADDIU(RA, RA, 4));
    put(0x41004, JR_RA);
    put(0x41008, ADDIU(S1, S1, 1));
    start(&cpu, 0x80040100u);
    cpu.gpr[T9] = 0x80041000u;
    const uint64_t flat = g_dirty_ram_refused_text_calls;
    for (int i = 0; i < 100000 && !s_compiled_end && cpu.pc; ++i)
        dirty_ram_dispatch(&cpu, cpu.pc, 0);
    printf("%s: calls=%u host depth=%d flat=%u\n", what, (unsigned)cpu.gpr[S1],
           s_max_depth, (unsigned)(g_dirty_ram_refused_text_calls - flat));
    CHECK(s_compiled_end, "%s: the guest did not reach compiled text\n", what);
    CHECK(cpu.gpr[S1] == CALLS, "%s: %u calls ran\n", what, (unsigned)cpu.gpr[S1]);
    CHECK(s_max_depth == 0, "%s: %d host frames stayed behind\n", what, s_max_depth);
    CHECK(g_dirty_ram_refused_text_calls - flat == CALLS, "%s: flat calls not counted\n", what);
}

int main(void) {
    call_loop(JAL(0x80041000u), "jal");
    call_loop(JALR_T9, "jalr");

    /* Control: clean code outside game text is still called through dispatch. */
    CPUState cpu;
    put(0x60000, JAL(0x80061000u));
    put(0x60004, 0);
    put(0x60008, J(0x80042000u));
    put(0x6000C, 0);
    start(&cpu, 0x80060000u);
    for (int i = 0; i < 16 && !s_compiled_end && cpu.pc; ++i)
        dirty_ram_dispatch(&cpu, cpu.pc, 0);
    CHECK(s_nested_calls == 1 && s_compiled_end, "control: %d nested calls\n", s_nested_calls);
    if (failures) return 1;
    puts("PASS: calls into refused game text leave no host frame behind");
    return 0;
}
