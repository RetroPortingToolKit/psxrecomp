#!/usr/bin/env python3
"""Two kernel calls where OpenBIOS used to depart from retail, run on the image.

The A0 copy and fill routines do nothing for a NULL guarded pointer or a
negative length (PSX-SPX, "BIOS Memory Fill/Copy/Compare"). OpenBIOS once wrote
anyway, from address 0 up, over its exception vector: a game's
memset(NULL, 0, 0x85E00) then lost it its interrupts. B0:55 _get_error(fd) once
hung in OpenBIOS's default handler; Final Fantasy Tactics calls it after reading
a save header. bios_hle.c stood in for both until the bundled image did it
itself, so this executes bios/openbios.bin's own code, through the vectors and
tables its own installer wrote, and fails if a new image brings either back.

With --retail <SCPH1001.BIN> (not in the tree) every call runs there as well
and must leave the same result.
"""
import argparse
import os
import struct
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
STOP = 0x80100000            # a return address nothing runs at
SP = 0x801FFF00
FCB_SIZE, FILES = 0x2C, 16
EBADF = 9


class Image:
    """A BIOS with its kernel in RAM, and enough of an R3000 to call it."""

    def __init__(self, path, kernel_rom, kernel_size, a0_table, files):
        with open(path, "rb") as f:
            self.rom = f.read()
        self.ram = bytearray(0x200000)
        self.ram[0x500:0x500 + kernel_size] = self.rom[kernel_rom:kernel_rom + kernel_size]
        self.ram[0x200:0x500] = self.rom[a0_table:a0_table + 0x300]
        self.sr, self.files = 0, files
        # A0:45 installs the A0/B0/C0 vectors; entered directly, as boot does.
        self.run(self.word(0x200 + 0x45 * 4), ())
        assert self.word(0xA0) and self.word(0xB0), "the kernel installed its vectors"

    def word(self, addr):
        phys = addr & 0x1FFFFFFF
        mem, at = (self.rom, phys - 0x1FC00000) if phys >= 0x1FC00000 else (self.ram, phys)
        return struct.unpack_from("<I", mem, at)[0]

    def put(self, addr, value):
        struct.pack_into("<I", self.ram, addr & 0x1FFFFF, value & 0xFFFFFFFF)

    def call(self, vector, fn, *args):
        return self.run(vector, args, fn)

    def run(self, pc, args, t1=0):
        r = [0] * 32
        r[9], r[29], r[31] = t1, SP, STOP
        r[4:4 + len(args)] = [a & 0xFFFFFFFF for a in args]
        hi = lo = 0
        next_pc, pending = pc + 4, None
        signed = lambda v: v - (1 << 32) if v & 0x80000000 else v
        for _ in range(20_000_000):
            if pc == STOP:
                return r[2]
            i = self.word(pc)
            pc, next_pc = next_pc, next_pc + 4
            op, rs, rt, rd = i >> 26, i >> 21 & 31, i >> 16 & 31, i >> 11 & 31
            fn, imm = i & 63, i & 0xFFFF
            simm = imm - 0x10000 if imm & 0x8000 else imm
            a, b = r[rs], r[rt]
            set_, load, branch = None, None, None
            at = (a + simm) & 0xFFFFFFFF
            if op == 0:
                if fn == 0x00: set_ = rd, b << (i >> 6 & 31)
                elif fn == 0x02: set_ = rd, b >> (i >> 6 & 31)
                elif fn == 0x08: branch = a
                elif fn == 0x09: set_, branch = (rd, next_pc), a
                elif fn == 0x10: set_ = rd, hi
                elif fn == 0x12: set_ = rd, lo
                elif fn in (0x18, 0x19):
                    p = signed(a) * signed(b) if fn == 0x18 else a * b
                    lo, hi = p & 0xFFFFFFFF, p >> 32 & 0xFFFFFFFF
                elif fn in (0x20, 0x21): set_ = rd, a + b
                elif fn in (0x22, 0x23): set_ = rd, a - b
                elif fn == 0x24: set_ = rd, a & b
                elif fn == 0x25: set_ = rd, a | b
                elif fn == 0x2A: set_ = rd, signed(a) < signed(b)
                elif fn == 0x2B: set_ = rd, a < b
                else: raise NotImplementedError("%08X at %08X" % (i, pc - 4))
            elif op == 1:
                assert rt in (0, 1), "branch and link is not used here"
                if (signed(a) < 0) == (rt == 0): branch = pc + simm * 4
            elif op in (2, 3):
                if op == 3: set_ = 31, next_pc
                branch = pc & 0xF0000000 | (i & 0x3FFFFFF) << 2
            elif op == 4: branch = pc + simm * 4 if a == b else None
            elif op == 5: branch = pc + simm * 4 if a != b else None
            elif op == 6: branch = pc + simm * 4 if signed(a) <= 0 else None
            elif op == 7: branch = pc + simm * 4 if signed(a) > 0 else None
            elif op in (8, 9): set_ = rt, at
            elif op == 10: set_ = rt, signed(a) < simm
            elif op == 11: set_ = rt, a < simm & 0xFFFFFFFF
            elif op == 12: set_ = rt, a & imm
            elif op == 13: set_ = rt, a | imm
            elif op == 15: set_ = rt, imm << 16
            elif op == 16:
                if rs == 0: load = rt, self.sr if rd == 12 else 0
                elif rs == 4 and rd == 12: self.sr = b
            elif op == 35 and at & 0x1FFFFFFF >= 0x1F800000 and at & 0x1FFFFFFF < 0x1F810000:
                load = rt, 0                              # an I/O register
            elif op == 35: load = rt, self.word(at)
            elif op == 36: load = rt, self.word(at & ~3) >> (at & 3) * 8 & 0xFF
            elif op in (40, 43):
                phys = at & 0x1FFFFFFF
                # Isolated-cache stores and I/O registers do not reach RAM.
                if not self.sr & 0x10000 and phys < 0x200000:
                    if op == 43: self.put(at, b)
                    else: self.ram[phys] = b & 0xFF
            else: raise NotImplementedError("%08X at %08X" % (i, pc - 4))
            if pending and not (set_ and set_[0] == pending[0]) \
                    and not (load and load[0] == pending[0]):
                r[pending[0]] = pending[1] & 0xFFFFFFFF
            pending = load
            if set_: r[set_[0]] = int(set_[1]) & 0xFFFFFFFF
            r[0] = 0
            if branch is not None: next_pc = branch & 0xFFFFFFFF
        raise AssertionError("the call never returned")


SRC, DST = 0x80010000, 0x80020000


def libc(image, fn, args):
    """Run one A0 call over a known RAM; returns (v0, changed RAM)."""
    image.ram[0x10000:0x10100] = bytes(range(1, 256)) + b"\1"
    image.ram[0x20000:0x20100] = b"\xEE" * 0x100
    before = bytes(image.ram)
    v0 = image.call(0xA0, fn, *args)
    if bytes(image.ram) == before:
        return v0, {}
    return v0, {n: image.ram[n] for n in range(0x200000) if image.ram[n] != before[n]}


def get_error(image, fd):
    """B0:55, then B0:54 (the last error); fd 2 open, 3 open with error 16,
    4 closed with a stale one."""
    at = image.files
    image.ram[at & 0x1FFFFF:(at & 0x1FFFFF) + FILES * FCB_SIZE] = bytes(FILES * FCB_SIZE)
    image.put(at + 2 * FCB_SIZE, 1)
    image.put(at + 3 * FCB_SIZE, 1)
    image.put(at + 3 * FCB_SIZE + 0x18, 16)
    image.put(at + 4 * FCB_SIZE + 0x18, 16)
    return image.call(0xB0, 0x55, fd), image.call(0xB0, 0x54)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--retail", help="an SCPH1001.BIN to run the same calls on")
    args = parser.parse_args()
    # ROM offset and size of the kernel window (bios/OpenBIOS.toml), then, from
    # openbios.elf, romA0table and the file table getFileFromHandle indexes.
    images = [("OpenBIOS", Image(os.path.join(ROOT, "bios", "openbios.bin"),
                                 0x35DFC, 0x5CC0, 0x3B588, 0x73C0))]
    if args.retail:
        images.append(("retail", Image(args.retail, 0x10000, 0x8BF0, 0x4300, 0x8648)))

    failures = 0

    def expect(what, run, want):
        nonlocal failures
        for name, image in images:
            kernel = bytes(image.ram)
            try:
                got = run(image)
            except (AssertionError, NotImplementedError, struct.error) as error:
                got = "a crash (%s)" % error
            image.ram[:] = kernel                # a wrong call wrote over it
            if got != want:
                failures += 1
                print(("FAIL (%s): %s: want %r, got %r" % (name, what, want, got))[:300])

    def refused(what, fn, v0, *call):
        expect(what, lambda image: libc(image, fn, call), (v0, {}))

    def written(what, fn, v0, changed, *call):
        expect(what, lambda image: libc(image, fn, call), (v0, changed))

    refused("memset(NULL, 0, 0x85E00), the measured call", 0x2B, 0, 0, 0, 0x85E00)
    refused("memcpy to NULL", 0x2A, 0, 0, SRC, 64)
    refused("memmove to NULL", 0x2C, 0, 0, SRC, 64)
    refused("bzero(NULL)", 0x28, 0, 0, 64)
    refused("bcopy from NULL", 0x27, 0, 0, DST, 64)
    refused("memset with a negative length", 0x2B, 0, DST, 0, 0xFFFFFFFF)
    refused("memset with no length", 0x2B, 0, DST, 0, 0)
    refused("bzero with a negative length", 0x28, 0, DST, 0x80000000)
    refused("memcpy with a negative length", 0x2A, DST, DST, SRC, 0x80000000)
    refused("memmove with a negative length", 0x2C, DST, DST, SRC, 0x80000000)
    refused("bcopy with a negative length", 0x27, SRC, SRC, DST, 0xFFFFFFFF)
    # What retail performs is performed.
    copied = {0x20000 + n: n + 1 for n in range(64)}
    written("a valid memcpy", 0x2A, DST, copied, DST, SRC, 64)
    written("a valid memmove", 0x2C, DST, copied, DST, SRC, 64)
    written("a valid bcopy", 0x27, SRC, copied, SRC, DST, 64)
    written("a valid memset", 0x2B, DST, {0x20000 + n: 0x5A for n in range(64)}, DST, 0x15A, 64)
    written("a valid bzero", 0x28, DST, {0x20000 + n: 0 for n in range(64)}, DST, 64)
    expect("memcpy from NULL copies", lambda image: [
        libc(image, 0x2A, (DST, 0, 64))[0], image.ram[0x20000:0x20040] == image.ram[:0x40]],
        [DST, True])

    minus_one = 0xFFFFFFFF
    expect("an open file without an error", lambda i: get_error(i, 2)[0], 0)
    expect("an open file with one", lambda i: get_error(i, 3)[0], 16)
    expect("a closed file", lambda i: get_error(i, 4), (minus_one, EBADF))
    expect("fd past the table", lambda i: get_error(i, FILES), (minus_one, EBADF))
    expect("fd -1", lambda i: get_error(i, minus_one), (minus_one, EBADF))

    print("%d failure(s)" % failures if failures else
          "PASS: %s: NULL and negative copies refused, _get_error answers"
          % " and ".join(name for name, _ in images))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
