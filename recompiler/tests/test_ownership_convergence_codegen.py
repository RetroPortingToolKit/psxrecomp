#!/usr/bin/env python3
"""A module whose ownership refinement repeats still emits all of its code.

Same program as ownership_convergence_test.cpp (#1130), through the overlay
command line: every piece must come out as a dispatchable native entry, and the
data behind a call that never returns must not come out at all.

Usage: python test_ownership_convergence_codegen.py [--recompiler <psxrecomp-game>]
"""
import argparse
import pathlib
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
LOAD = 0x80010000
JR_RA = 0x03E00008
ADDIU = 0x24420001

A, BACK, T, FAR = LOAD + 0x100, LOAD + 0x110, LOAD + 0x120, LOAD + 0x128
A2, S, HOLE, TAIL = LOAD + 0x200, LOAD + 0x300, LOAD + 0x310, LOAD + 0x31C
LAST, DATA, QUIT = LOAD + 0x400, LOAD + 0x428, LOAD + 0x480


def beqz(pc, target):  # beq a0,zero,target
    return 0x10800000 | (((target - pc - 4) >> 2) & 0xFFFF)


def region(op, target):
    return op | ((target >> 2) & 0x03FFFFFF)


def module():
    size = 0x800
    data = bytearray(2048 + size)
    data[0:8] = b"PS-X EXE"
    for offset, value in ((0x10, A), (0x18, LOAD), (0x1C, size)):
        struct.pack_into("<I", data, offset, value)
    for pc, word in {
            A: beqz(A, FAR), A + 8: JR_RA,
            BACK: region(0x0C000000, T), BACK + 8: JR_RA,
            T: JR_RA, FAR: region(0x08000000, BACK),
            A2: beqz(A2, HOLE), A2 + 8: JR_RA,
            S: beqz(S, TAIL), S + 8: JR_RA,
            HOLE: ADDIU, HOLE + 4: JR_RA,
            TAIL: ADDIU, TAIL + 4: JR_RA,
            **{LAST + i: ADDIU for i in range(0, 0x20, 4)},
            # Not T: one more caller would settle it, and the old result stands.
            LAST + 0x20: region(0x0C000000, QUIT), QUIT: region(0x08000000, QUIT),
            # A jump-shaped word, and one that is no instruction.
            DATA: ADDIU, DATA + 4: beqz(DATA + 4, LOAD + 0x500),
            DATA + 0xC: 0xFFFFFFFF, LOAD + 0x500: 0xFC000000}.items():
        struct.pack_into("<I", data, 2048 + pc - LOAD, word)
    return bytes(data)


def emit(recompiler, work, name, seeds):
    out = work / name
    out.mkdir()
    image, seed_file = work / "module.psx", work / f"{name}.txt"
    image.write_bytes(module())
    seed_file.write_text("".join(f"call_root 0x{s:08X}\n" for s in seeds), encoding="utf-8")
    result = subprocess.run(
        [recompiler, str(image), "--seeds", str(seed_file), "--out-dir", str(out), "--overlay"],
        capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode:
        raise SystemExit(f"FAIL: recompile failed\n{result.stdout}{result.stderr}")
    return {p.name: p.read_text(encoding="utf-8") for p in sorted(out.iterdir())}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--recompiler", default=str(
        ROOT / "recompiler" / "build" / "psxrecomp-game.exe"))
    args = parser.parse_args()
    if not pathlib.Path(args.recompiler).is_file():
        raise SystemExit(f"recompiler not found: {args.recompiler}")
    failures = []
    with tempfile.TemporaryDirectory() as tmp:
        work = pathlib.Path(tmp)
        first = emit(args.recompiler, work, "first", [A, A2, S, LAST])
        source = "\n".join(text for name, text in first.items() if name.endswith(".c"))
        for entry in (A, BACK, T, FAR, A2, S, HOLE, LAST, QUIT):
            if f"void func_{entry:08X}(CPUState* cpu)" not in source:
                failures.append(f"0x{entry:08X} was not emitted")
        if f"psx_alias_body_{S:08X}" not in source:
            failures.append("the destination inside S did not share S's body")
        if "TODO: opcode" in source or f"block_{DATA:08X}" in source:
            failures.append("data behind the last call was translated")
        if emit(args.recompiler, work, "second", [LAST, S, A2, A]) != first:
            failures.append("output depends on the order of the seeds")
    for failure in failures:
        print("FAIL:", failure)
    if not failures:
        print("PASS: unsettled ownership still emits every piece")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
