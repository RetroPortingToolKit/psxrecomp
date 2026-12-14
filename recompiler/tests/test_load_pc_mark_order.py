#!/usr/bin/env python3
"""Recompiler codegen test: the ramread load-PC mark sits right before the read.

ramread (debug_server.c) names the instruction behind a main-RAM read from the
PC each guest load publishes with PSX_DEBUG_LOAD_PC (cpu_state.h). The next
read to reach the hook takes that PC. A cycle charge between the mark and the
load's read helper can run a device event that reads RAM first and takes the
PC: LWC2's GTE stall (psx_gte_stall) is such a charge.

This test compiles one function with every load kind and checks the emitted C:

- each load publishes its own PC, once;
- the first call after each mark is the load's read helper
  (psx_cyc_load_word/half/byte, psx_lwl, psx_lwr, psx_cyc_lwc2_read), so
  for LWC2 the mark comes after psx_gte_stall;
- stores publish nothing.

Usage:  python test_load_pc_mark_order.py --recompiler <psxrecomp-game>
Exit 0 = PASS.
"""
import argparse
import glob
import os
import re
import struct
import subprocess
import sys
import tempfile

LOAD = 0x80010000

WORDS = [
    0x8C880000,  # 0x00 lw    t0, 0(a0)
    0x80890001,  # 0x04 lb    t1, 1(a0)
    0x848A0002,  # 0x08 lh    t2, 2(a0)
    0x908B0003,  # 0x0C lbu   t3, 3(a0)
    0x948C0004,  # 0x10 lhu   t4, 4(a0)
    0x888D0005,  # 0x14 lwl   t5, 5(a0)
    0x988D0002,  # 0x18 lwr   t5, 2(a0)
    0xC8800008,  # 0x1C lwc2  $0, 8(a0)     (plain GTE data register)
    0xC88F000C,  # 0x20 lwc2  $15, 12(a0)   (SXYP: write helper)
    0xAC880010,  # 0x24 sw    t0, 16(a0)
    0x03E00008,  # 0x28 jr    ra
    0x00000000,  # 0x2C nop
]
LOADS = {LOAD + 4 * i for i in range(9)}
READ_HELPERS = {"psx_cyc_load_word", "psx_cyc_load_half", "psx_cyc_load_byte",
                "psx_lwl", "psx_lwr", "psx_cyc_lwc2_read"}


def make_psxexe(entry, load, data):
    h = bytearray(2048)
    h[0:8] = b"PS-X EXE"
    struct.pack_into("<I", h, 0x10, entry)
    struct.pack_into("<I", h, 0x18, load)
    struct.pack_into("<I", h, 0x1C, len(data))
    struct.pack_into("<I", h, 0x30, 0x801FFFF0)
    return bytes(h) + data


def generate(recompiler, tmp):
    psx = os.path.join(tmp, "t.psx")
    seeds = os.path.join(tmp, "seeds.txt")
    out = os.path.join(tmp, "out")
    os.makedirs(out, exist_ok=True)
    with open(psx, "wb") as f:
        f.write(make_psxexe(LOAD, LOAD, b"".join(struct.pack("<I", w) for w in WORDS)))
    with open(seeds, "w") as f:
        f.write("0x%08X\n" % LOAD)
    r = subprocess.run([recompiler, psx, "--seeds", seeds, "--out-dir", out],
                       capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("recompiler failed:\n" + (r.stderr or r.stdout))
    srcs = sorted(glob.glob(os.path.join(out, "*_full*.c")))
    if not srcs:
        raise SystemExit("no *_full*.c emitted in " + out)
    return "".join(open(p, encoding="utf-8", errors="replace").read() for p in srcs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--recompiler", required=True)
    args = ap.parse_args()
    if not os.path.isfile(args.recompiler):
        raise SystemExit("recompiler not found: %s (build it first)" % args.recompiler)
    with tempfile.TemporaryDirectory() as tmp:
        src = generate(args.recompiler, tmp)

    # The image holds only the function under test.
    failures = []
    seen = []
    for m in re.finditer(r"PSX_DEBUG_LOAD_PC\(0x([0-9A-F]{8})u\);", src):
        pc = int(m.group(1), 16)
        seen.append(pc)
        call = re.compile(r"\b([A-Za-z_]\w*)\s*\(").search(src, m.end())
        name = call.group(1) if call else "<none>"
        if name not in READ_HELPERS:
            failures.append("0x%08X: first call after the mark is %s, not a read helper"
                            % (pc, name))
    missing = sorted(LOADS - set(seen))
    extra = sorted(set(seen) - LOADS)
    dup = sorted({pc for pc in seen if seen.count(pc) > 1})
    if missing:
        failures.append("loads without a mark: " + ", ".join("0x%08X" % a for a in missing))
    if extra:
        failures.append("marks on non-loads: " + ", ".join("0x%08X" % a for a in extra))
    if dup:
        failures.append("loads marked twice: " + ", ".join("0x%08X" % a for a in dup))
    # The LWC2 check above means something only if the stalls are emitted.
    if src.count("psx_gte_stall(cpu);") < 2:
        failures.append("the two lwc2 GTE stalls were not emitted")

    if failures:
        for f in failures:
            print("FAIL:", f)
        return 1
    print("PASS: %d load-PC marks, each right before its read helper" % len(seen))
    return 0


if __name__ == "__main__":
    sys.exit(main())
