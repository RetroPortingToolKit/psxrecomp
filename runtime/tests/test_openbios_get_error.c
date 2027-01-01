/* OpenBIOS leaves B0:55 _get_error(fd) unimplemented and hangs in its default
 * handler. bios_hle.c answers it from OpenBIOS's own file table, on OpenBIOS
 * only. Drives the real g_psx_bios_hle_hook pointer. */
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

/* The words the pinned image has in RAM, and a file table of 16 slots. */
#define FCB 0x8000623Cu
static uint32_t s_vector = 0x24082AA0u;      /* addiu $t0, $0, 0x2AA0 */
static uint32_t s_slot   = 0x00002AFCu;      /* the unimplemented handler */
static uint32_t s_files  = 16u * 0x2Cu;
static uint32_t read_word(uint32_t addr)
{
    switch (addr) {
    case 0x800000B0u: return s_vector;
    case 0x80002AA0u: return 0x3C080000u;    /* lui   $t0, 0 */
    case 0x80002AA4u: return 0x250849CCu;    /* addiu $t0, $t0, 0x49CC */
    case 0x800049CCu + 0x55u * 4u: return s_slot;
    case 0x80000140u: return FCB;
    case 0x80000144u: return s_files;
    case FCB + 2u * 0x2Cu:         return 1u;    /* fd 2: open, errno 0 */
    case FCB + 3u * 0x2Cu:         return 1u;    /* fd 3: open, errno 16 */
    case FCB + 3u * 0x2Cu + 0x18u: return 16u;
    case FCB + 4u * 0x2Cu + 0x18u: return 16u;   /* fd 4: closed, stale errno */
    default: return 0u;
    }
}

static int failures;
static void expect(int cond, const char* what)
{
    if (!cond) { printf("FAIL: %s\n", what); failures++; }
}

static int call(uint32_t fn, uint32_t fd, uint32_t* v0)
{
    CPUState cpu;
    memset(&cpu, 0, sizeof cpu);
    cpu.read_word = read_word;
    cpu.gpr[2] = 0xDEADBEEFu;
    cpu.gpr[4] = fd; cpu.gpr[9] = fn;
    int handled = g_psx_bios_hle_hook ? g_psx_bios_hle_hook(&cpu, 0xB0u) : 0;
    *v0 = cpu.gpr[2];
    return handled;
}

int main(void)
{
    uint32_t v0;
    psx_bios_image.image_id = "OPENBIOS";
    psx_bios_hle_configure(0, 0);  /* no HLE asked for: still answered */

    expect(call(0x55u, 2u, &v0) && v0 == 0u, "an open file without an error is 0");
    expect(call(0x55u, 3u, &v0) && v0 == 16u, "an open file returns its errno");
    expect(call(0x55u, 4u, &v0) && v0 == 9u, "a closed file is EBADF");
    expect(call(0x55u, 16u, &v0) && v0 == 9u, "fd past the table is EBADF");
    expect(call(0x55u, 0xFFFFFFFFu, &v0) && v0 == 9u, "fd -1 is EBADF");

    /* Everything else stays with the recompiled kernel. */
    expect(!call(0x54u, 2u, &v0) && v0 == 0xDEADBEEFu, "B0:54 stays LLE");
    expect(!call(0x32u, 2u, &v0), "FileOpen stays LLE");
    s_slot = 0x80012345u;
    expect(!call(0x55u, 2u, &v0), "a routine the guest installed is left alone");
    s_slot = 0xBFC05C8Cu;
    expect(!call(0x55u, 2u, &v0), "a ROM routine is left alone");
    s_slot = 0x00002AFCu;
    s_vector = 0x3C1A8001u;
    expect(!call(0x55u, 2u, &v0), "a replaced vector is left alone");
    s_vector = 0x24082AA0u;
    s_files = 0u;
    expect(!call(0x55u, 2u, &v0), "no file table yet stays LLE");
    s_files = 16u * 0x2Cu;

    psx_bios_image.image_id = "SCPH-1001";
    psx_bios_hle_configure(0, 0);
    expect(!call(0x55u, 2u, &v0), "no stand-in on a retail image");

    if (failures) { printf("%d failure(s)\n", failures); return 1; }
    printf("OpenBIOS _get_error: all checks passed\n");
    return 0;
}
