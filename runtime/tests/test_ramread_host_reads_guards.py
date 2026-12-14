#!/usr/bin/env python3
"""Guard what the main-RAM read watch (debug_server.c ramread_*) sees.

memory.c reports every psx_read_* to the watch and hands it the PC the guest
load published (cpu_state.h PSX_DEBUG_LOAD_PC). Host code that reads guest
memory for itself must use psx_peek_*_untraced or psx_host_read_* instead, or
ramread lists it as a reader and it can take the PC of the guest load it runs
inside. The read half of SWL/SWR must be marked as not a load. The behavior is
covered by test_memory_unaligned_access.c and test_interp_load_delay.c; this
keeps the call sites from drifting back.
"""

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "runtime" / "src"
GUEST_READ = re.compile(r"\bpsx_read_(?:word|half|byte)\s*\(")
CPU_READ = re.compile(r"\bcpu\s*(?:->|\.)\s*read_(?:word|half|byte)\s*\(")


def text(path):
    return path.read_text(encoding="utf-8")


# The debug server only inspects.
DEBUG_SERVER = text(SRC / "debug_server.c")
assert not GUEST_READ.search(DEBUG_SERVER), "debug_server.c: use psx_peek_*_untraced"
assert not CPU_READ.search(DEBUG_SERVER), "debug_server.c: use psx_peek_*_untraced"

# Host logic, bookkeeping and diagnostic rings: psx_host_read_*.
for name in ("fntrace.c", "sio.c", "gpu.c", "game_options.c", "mod_runtime.cpp",
             "interrupts.c", "load_accel.c", "gte.cpp", "pgxp.cpp"):
    source = text(SRC / name)
    for pattern in (GUEST_READ, CPU_READ):
        match = pattern.search(source)
        assert not match, f"{name}: host read {match.group(0)!r}; use psx_host_read_*"

# The SWL/SWR merge read: generated code, the BIOS emitter and the interpreter.
SKIP = "PSX_DEBUG_LOAD_PC(PSX_LOAD_PC_SKIP)"
CODEGEN = text(ROOT / "recompiler" / "src" / "code_generator.cpp")
for helper in ("psx_swl", "psx_swr"):
    body = CODEGEN[CODEGEN.index(f'"void {helper}(CPUState* cpu'):]
    body = body[:body.index('ss << "}\\n";')]
    assert body.index(SKIP) < body.index("cpu->read_word(aligned_addr)"), helper
STRICT = text(ROOT / "recompiler" / "src" / "strict_translator.cpp")
assert STRICT.count(SKIP + "; uint32_t psx_mem = cpu->read_word(psx_aligned);") == 2
INTERP = text(SRC / "dirty_ram_interp.c")
for helper in ("interp_swl", "interp_swr"):
    body = INTERP[INTERP.index(f"static inline void {helper}("):]
    body = body[:body.index("\n}\n")]
    assert body.index(SKIP) < body.index("cpu->read_word(aligned)"), helper

# The interpreter publishes a load's PC after the address-error check, right
# before the read, never at the top of the instruction.
assert INTERP.count("PSX_DEBUG_LOAD_PC(pc | PSX_LOAD_PC_INTERP);") == 8
for check in ("if (addr & 1) return interp_exception(cpu, 4, addr, pc);  /* LoadAddressError */\n"
              "        PSX_DEBUG_LOAD_PC(pc | PSX_LOAD_PC_INTERP);",
              "if (addr & 3) return interp_exception(cpu, 4, addr, pc);  /* LoadAddressError */\n"
              "        PSX_DEBUG_LOAD_PC(pc | PSX_LOAD_PC_INTERP);"):
    assert check in INTERP, check

print("PASS ramread host-read guards")
