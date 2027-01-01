#!/usr/bin/env python3
"""A BREAK in translated code reports itself, leaves for the guest's handler when there
is one and is entered again where that returns (#1256). No ROM.

Usage: python test_static_break_codegen.py --recompiler <psxrecomp-game> --compiler <gcc or clang>"""
import argparse, struct, subprocess, sys, tempfile
from pathlib import Path

LOAD = 0x80010000
WORDS = [
    0x34096F39, 0x003ED08D, 0x01001021, 0x03E00008, 0,  # li t1,0x6F39; break 0xFB42; move v0,t0; jr ra
    0x03E00008, 0x0000004D,                             # jr ra; break 1 in the delay slot
]
MAIN = r'''
#include "psx_runtime.h"
#include <stdio.h>
uint32_t g_debug_last_store_pc; volatile uint32_t g_psx_last_fn_entry; uint64_t psx_hr_bus_callbacks[2][3];
void psx_check_interrupts_at(CPUState *cpu, uint32_t pc) { (void)cpu; (void)pc; }
int psx_game_text_native_ok(uint32_t a) { (void)a; return 1; }
static unsigned calls, slots, taken, guest; static uint32_t code, at;
void psx_break_static(CPUState *cpu, uint32_t c, uint32_t pc) { (void)cpu; ++slots; code = c; at = pc; }
int psx_break_compiled(CPUState *cpu, uint32_t c, uint32_t pc) {
    ++calls; code = c; at = pc;
    if (guest) cpu->pc = 0x80000080u;
    return (int)guest;
}
void func_80010000(CPUState *);
void func_80010014(CPUState *);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void) {
    static CPUState cpu;
    /* No guest handler: reported, and the code after it runs. */
    cpu.gpr[31] = 0xBFC00000u; cpu.gpr[8] = 3u;
    func_80010000(&cpu);
    CHECK(calls == 1 && code == 0xFB42u && at == 0x80010004u);
    CHECK(cpu.gpr[2] == 3u && cpu.gpr[9] == 0x6F39u && cpu.pc == 0xBFC00000u);
    /* A guest handler: the body leaves at once, for the vector. */
    guest = 1; cpu.pc = 0; cpu.gpr[2] = 0; cpu.gpr[9] = 0;
    func_80010000(&cpu);
    CHECK(calls == 2 && cpu.pc == 0x80000080u && cpu.gpr[2] == 0u && cpu.gpr[9] == 0x6F39u);
    /* It answered in t0 and returned to EPC+4, which is an entry. */
    cpu.pc = 0x80010008u; cpu.gpr[8] = 5u; cpu.gpr[9] = 1u;
    func_80010000(&cpu);
    CHECK(calls == 2 && cpu.gpr[2] == 5u && cpu.gpr[9] == 1u && cpu.pc == 0xBFC00000u);
    /* In a delay slot EPC would be the branch: reported, never left. */
    cpu.pc = 0;
    func_80010014(&cpu);
    CHECK(calls == 2 && slots == 1 && code == 1u && at == 0x80010018u && cpu.pc == 0xBFC00000u);
    return 0;
}
'''


def main():
    root = Path(__file__).resolve().parents[2]
    ap = argparse.ArgumentParser()
    ap.add_argument('--recompiler', required=True)
    ap.add_argument('--compiler', default='gcc')
    args = ap.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        out = tmp / 'out'
        out.mkdir()
        body = b''.join(struct.pack('<I', w) for w in WORDS).ljust(2048, b'\0')
        head = bytearray(2048)
        head[:8] = b'PS-X EXE'
        for at, value in ((0x10, LOAD), (0x18, LOAD), (0x1C, len(body)), (0x30, 0x801FFFF0)):
            struct.pack_into('<I', head, at, value)
        (tmp / 't.psx').write_bytes(bytes(head) + body)
        (tmp / 'seeds.txt').write_text(f'0x{LOAD:08X}\n0x{LOAD + 0x14:08X}\n')
        done = subprocess.run([args.recompiler, str(tmp / 't.psx'), '--seeds', str(tmp / 'seeds.txt'),
                               '--out-dir', str(out), '--project-root', str(root)],
                              capture_output=True, text=True, errors='replace')
        if done.returncode:
            sys.exit('the recompiler failed:\n' + done.stderr[-800:])
        (tmp / 'main.c').write_text(MAIN)
        exe = tmp / 'test.exe'
        include = [root / 'runtime/include', root / 'external/shared-cores/mips-recomp-core/include', out]
        subprocess.run([args.compiler, '-w', '-O1', '-ffunction-sections', '-Wl,--gc-sections',
                        '-DPSX_NO_DEBUG_TOOLS=1', *(f'-I{p}' for p in include), str(tmp / 'main.c'),
                        *map(str, sorted(out.glob('*_full_*.c'))), '-o', str(exe)], check=True)
        sys.exit(subprocess.run([str(exe)]).returncode)


if __name__ == '__main__':
    main()
