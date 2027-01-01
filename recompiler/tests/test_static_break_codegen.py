#!/usr/bin/env python3
"""A BREAK in translated code reports itself and the code after it still runs (#1256). No ROM.

Usage: python test_static_break_codegen.py --recompiler <psxrecomp-game> --compiler <gcc or clang>"""
import argparse, struct, subprocess, sys, tempfile
from pathlib import Path

LOAD = 0x80010000
WORDS = [0x0007000D, 0x03E00008, 0x24020001, 0]       # break 0x1C00; jr ra; li v0, 1
MAIN = r'''
#include "psx_runtime.h"
#include <stdio.h>
uint32_t g_debug_last_store_pc; volatile uint32_t g_psx_last_fn_entry; uint64_t psx_hr_bus_callbacks[2][3];
void psx_check_interrupts_at(CPUState *cpu, uint32_t pc) { (void)cpu; (void)pc; }
int psx_game_text_native_ok(uint32_t a) { (void)a; return 1; }
static unsigned calls; static uint32_t code, at;
void psx_break_static(CPUState *cpu, uint32_t c, uint32_t pc) { (void)cpu; ++calls; code = c; at = pc; }
void func_80010000(CPUState *);
int main(void) {
    static CPUState cpu; cpu.gpr[31] = 0xBFC00000u;
    func_80010000(&cpu);
    printf("calls %u code %05X pc %08X v0 %u\n", calls, code, at, cpu.gpr[2]);
    return !(calls == 1 && code == 0x1C00u && at == 0x80010000u && cpu.gpr[2] == 1);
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
        (tmp / 'seeds.txt').write_text(f'0x{LOAD:08X}\n')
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
