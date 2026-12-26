/* The retail kernel refuses a NULL guarded pointer (or a negative length) in its
 * A0 copy and fill routines; OpenBIOS writes from address 0 and wipes the
 * exception vector and the kernel. bios_hle.c stands in for the refusal on
 * OpenBIOS only. Drives the real g_psx_bios_hle_hook pointer. */
#include "bios_hle.h"
#include "cpu_state.h"
#include "psx_bios_image.h"

#include <stdio.h>
#include <string.h>

/* What bios_hle.c links against; only the vector path below is exercised. */
PsxBiosImageInfo psx_bios_image;
uint32_t g_psx_ram_size = 0x200000u;
int fntrace_is_game_started(void) { return 1; }
int psx_get_in_exception(void) { return 0; }
int g_exec_phase;
void psx_cpu_charge(uint32_t cycles) { (void)cycles; }
uint64_t psx_get_cycle_count(void) { return 0; }
void psx_dispatch_call(CPUState* cpu, uint32_t addr, uint32_t stop) {
    (void)cpu; (void)addr; (void)stop;
}

static uint32_t s_table_entry = 0xBFC086C4u;  /* the kernel's ROM routine */
static uint32_t read_word(uint32_t addr)
{
    return (addr >= 0xA0000200u && addr < 0xA0000500u) ? s_table_entry : 0u;
}

static int failures;
static void expect(int cond, const char* what)
{
    if (!cond) { printf("FAIL: %s\n", what); failures++; }
}

/* One A0 call through the hook: 1 = stood in for, v0 in *v0. */
static int call(uint32_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t* v0)
{
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.read_word = read_word;
    cpu.gpr[2] = 0xDEADBEEFu;
    cpu.gpr[4] = a0; cpu.gpr[5] = a1; cpu.gpr[6] = a2; cpu.gpr[9] = fn;
    int handled = g_psx_bios_hle_hook ? g_psx_bios_hle_hook(&cpu, 0xA0u) : 0;
    if (v0) *v0 = cpu.gpr[2];
    return handled;
}

int main(void)
{
    uint32_t v0 = 0;
    psx_bios_image.image_id = "OPENBIOS";
    psx_bios_hle_configure(0, 0);  /* no HLE asked for: the guard still holds */

    /* The measured call: memset(NULL, 0, 0x85E00). */
    expect(call(0x2Bu, 0u, 0u, 0x85E00u, &v0) && v0 == 0u, "memset(NULL) is refused");
    expect(call(0x2Au, 0u, 0x80010000u, 64u, &v0) && v0 == 0u, "memcpy to NULL is refused");
    expect(call(0x2Cu, 0u, 0x80010000u, 64u, &v0) && v0 == 0u, "memmove to NULL is refused");
    expect(call(0x28u, 0u, 64u, 0u, &v0) && v0 == 0u, "bzero(NULL) is refused");
    expect(call(0x27u, 0u, 0x80010000u, 64u, &v0) && v0 == 0u, "bcopy from NULL is refused");
    expect(call(0x2Bu, 0x80100000u, 0u, 0xFFFFFFFFu, &v0) && v0 == 0u,
           "memset with a negative length is refused and returns 0");
    expect(call(0x2Au, 0x80100000u, 0x80010000u, 0x80000000u, &v0) && v0 == 0x80100000u,
           "memcpy with a negative length is refused and returns dst");

    /* Everything retail performs stays with the recompiled kernel. */
    expect(!call(0x2Bu, 0x80100000u, 0u, 64u, NULL), "a valid memset stays LLE");
    expect(!call(0x2Au, 0x80100000u, 0u, 64u, NULL), "memcpy from NULL stays LLE, as on retail");
    expect(!call(0x27u, 0x80010000u, 0u, 64u, NULL), "bcopy to NULL stays LLE, as on retail");
    expect(!call(0x2Du, 0u, 0u, 64u, NULL), "memcmp is not a writer");

    /* A routine the guest installed in the table is the guest's. */
    s_table_entry = 0x80012345u;
    expect(!call(0x2Bu, 0u, 0u, 64u, NULL), "a replaced routine is left alone");
    s_table_entry = 0xBFC086C4u;

    /* Retail does this itself. */
    psx_bios_image.image_id = "SCPH-1001";
    psx_bios_hle_configure(0, 0);
    expect(!call(0x2Bu, 0u, 0u, 64u, NULL), "no stand-in on a retail image");

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("bios libc NULL guard: all checks passed\n");
    return 0;
}
