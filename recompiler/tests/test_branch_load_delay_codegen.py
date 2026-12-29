#!/usr/bin/env python3
"""A branch right after the load of the register it tests, in translated code. No ROM.

R3000A: the instruction after a load (LW, MFC2...) still sees the old register. The translator models it, except when that instruction is a branch or a jump:
it logs « [load-delay] UNMODELED: ... a branch ... » for a load in a delay slot, and says nothing for a load just before. The interpreter gives the old value.

Three authored functions, t0 = 1 before each, and the word loaded is 0x80000000 (negative):
    slot:   beq  zero, zero, L          block:  lw   t0, 0x40(zero)         pair:   lw   t0, 0x40(zero)
            lw   t0, 0x40(zero)                 bgtz t0, taken                      lwr  t0, 0x40(zero)
    L:      bgtz t0, taken                      nop                                 bgtz t0, taken
            nop                                                                     nop
On the console the branch is taken (t0 is still 1), and t0 is 0x80000000 after it.

Usage: python test_branch_load_delay_codegen.py --recompiler <psxrecomp-game> --compiler <clang or gcc>     (from the root of the checkout)
`pair` also checks that the C compiles where one load follows another and a branch reads the second.
Exit 0 = the three branches see the old value."""
import argparse, struct, subprocess, sys, tempfile
from pathlib import Path

LOAD, SLOT, BLOCK, PAIR = 0x80010000, 0x80010000, 0x80010028, 0x8001004C
WORDS = [0x10000001, 0x8C080040, 0x1D000004, 0, 0x03E00008, 0x24020000, 0, 0x03E00008, 0x24020001, 0,      # slot: v0 = 0 not taken, 1 taken
         0x8C080040, 0x1D000004, 0, 0x03E00008, 0x24020000, 0, 0x03E00008, 0x24020001, 0,
         0x8C080040, 0x98080040, 0x1D000004, 0, 0x03E00008, 0x24020000, 0, 0x03E00008, 0x24020001, 0]
MAIN = r'''
#include "psx_runtime.h"
#include <stdio.h>
uint32_t g_debug_last_store_pc; volatile uint32_t g_psx_last_fn_entry; uint64_t psx_hr_bus_callbacks[2][3];
uint32_t psx_read_word(uint32_t a) { return a == 0x40u ? 0x80000000u : 0u; }
void psx_write_word(uint32_t a, uint32_t v) { (void)a; (void)v; }
void psx_check_interrupts_at(CPUState *cpu, uint32_t pc) { (void)cpu; (void)pc; }
int psx_game_text_native_ok(uint32_t a) { (void)a; return 1; }
/* A load in a delay slot whose reader is the next block: the runtime's own three functions, for one register. */
static uint32_t reg, old, fresh; static int staged;
void dirty_ram_ld_delay_stage(CPUState *cpu, uint32_t rt, uint32_t value, uint32_t pc) { (void)pc; reg = rt; old = cpu->gpr[rt]; fresh = value; cpu->gpr[rt] = value; staged = 1; }
uint64_t dirty_ram_ld_delay_begin(CPUState *cpu, uint32_t pc, uint32_t insn) { (void)pc; (void)insn; if (!staged) return 0; cpu->gpr[reg] = old; return 1; }
void dirty_ram_ld_delay_end(CPUState *cpu, uint64_t cookie, uint32_t insn) { (void)insn; if (cookie) cpu->gpr[reg] = fresh; staged = 0; }
void func_80010000(CPUState *); void func_80010028(CPUState *); void func_8001004C(CPUState *); void PLACES(CPUState *, uint32_t);
static int run(const char *name, void (*code)(CPUState *)) {
    static CPUState cpu; CPUState zero = {0}; cpu = zero; cpu.gpr[8] = 1; cpu.gpr[31] = 0xBFC00000u;
    code(&cpu);
    for (int n = 0; n < 8 && cpu.pc != 0xBFC00000u; ++n) PLACES(&cpu, cpu.pc);
    printf("%s: the branch saw the %s value; t0 is %08X after it\n", name, cpu.gpr[2] ? "old" : "NEW", cpu.gpr[8]);
    return cpu.gpr[2] != 1 || cpu.gpr[8] != 0x80000000u;
}
int main(void) { const int a = run("load in the slot of the branch before", func_80010000), b = run("load just before the branch", func_80010028), c = run("two loads, then the branch", func_8001004C); return a | b | c; }
'''


def main():
    root = Path(__file__).resolve().parents[2] if (Path(__file__).resolve().parents[2] / 'runtime').is_dir() else Path.cwd()
    ap = argparse.ArgumentParser(); ap.add_argument('--recompiler', required=True); ap.add_argument('--compiler', default='clang'); given = ap.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder); out = tmp / 'out'; out.mkdir()
        body = b''.join(struct.pack('<I', w) for w in WORDS).ljust(2048, b'\0')
        head = bytearray(2048); head[:8] = b'PS-X EXE'
        for at, value in ((0x10, LOAD), (0x18, LOAD), (0x1C, len(body)), (0x30, 0x801FFFF0)): struct.pack_into('<I', head, at, value)
        (tmp / 't.psx').write_bytes(bytes(head) + body); (tmp / 'seeds.txt').write_text(f'0x{SLOT:08X}\n0x{BLOCK:08X}\n0x{PAIR:08X}\n')
        done = subprocess.run([given.recompiler, str(tmp / 't.psx'), '--seeds', str(tmp / 'seeds.txt'), '--out-dir', str(out), '--project-root', str(root)], capture_output=True, text=True, errors='replace')
        if done.returncode: sys.exit('the recompiler failed:\n' + done.stderr[-800:])
        print('\n'.join(line.strip() for line in (done.stdout + done.stderr).splitlines() if 'UNMODELED' in line))
        shards = sorted(out.glob('*_full_*.c')); text = ''.join(p.read_text(encoding='utf-8', errors='replace') for p in shards)
        names = sorted({int(line.split('func_')[1][:8], 16) for line in text.splitlines() if line.startswith('void func_') and line.rstrip().endswith('cpu)')})
        places = 'void PLACES(CPUState *cpu, uint32_t pc) { switch (pc) {\n' + ''.join(f'case 0x{n:08X}u: cpu->pc = 0; func_{n:08X}(cpu); return;\n' for n in names) + '} }\n'
        (tmp / 'main.c').write_text(MAIN + ''.join(f'void func_{n:08X}(CPUState *);\n' for n in names) + places)
        exe = tmp / 'test.exe'
        include = [root / 'runtime/include', root / 'external/shared-cores/mips-recomp-core/include', out]
        subprocess.run([given.compiler, '-w', '-O1', '-ffunction-sections', '-Wl,--gc-sections', '-DPSX_NO_DEBUG_TOOLS=1', *(f'-I{p}' for p in include), str(tmp / 'main.c'), *map(str, shards), '-o', str(exe)], check=True)
        sys.exit(subprocess.run([str(exe)]).returncode)


if __name__ == '__main__':
    main()
