#!/usr/bin/env python3
"""gen_bios_seeds_from_elf: which data words become code seeds.

A small MIPS ELF holds one kernel function at 0x500, a jump table, an embedded
file, and a GCC switch-result table. The jump table's targets are seeds. Words
of the embedded file that happen to equal a code address are not, and neither
are interior addresses a switch returns; a function it returns is.
"""
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "gen_bios_seeds_from_elf.py")
PROFILE = '''[program]
load_address = "0xBFC00000"
text_size    = "0x80000"
[[recompiler.address_model.copy]]
name   = "Kernel"
rom_lo = "0x1FC10000"
rom_hi = "0x1FC10100"
ram_lo = "0x00000500"
'''
TEXT, RODATA = 0x500, 0xBFC01000
DATA = [0x510, 0x520,            # a jump table: no symbol of its own
        0x530, 0x534,            # an embedded file's bytes
        0x540, 0x580,            # a switch's results: a patch slot, a function
        0x538]                   # after the file: a pointer again
SYMBOLS = [("handler", TEXT, 0x80, 2, 1), ("callback", 0x580, 0x10, 2, 1),
           ("_binary_font_raw_start", RODATA + 8, 0, 0, 2),
           ("_binary_font_raw_end", RODATA + 16, 0, 0, 2),
           ("_binary_font_raw_size", 8, 0, 0, 0xFFF1),
           ("CSWTCH.26", RODATA + 16, 8, 1, 2)]


def elf():
    strings = b"\0" + b"".join(name.encode() + b"\0" for name, *_ in SYMBOLS)
    symbols = bytes(16)
    for name, value, size, kind, section in SYMBOLS:
        at = strings.index(b"\0" + name.encode() + b"\0") + 1
        symbols += struct.pack("<IIIBBH", at, value, size, kind, 0, section)
    text, data = bytes(0x100), struct.pack("<%dI" % len(DATA), *DATA)
    body, headers = b"", [bytes(40)]
    for kind, flags, addr, content, link, entry in (
            (1, 6, TEXT, text, 0, 0), (1, 2, RODATA, data, 0, 0),
            (2, 0, 0, symbols, 4, 16), (3, 0, 0, strings, 0, 0)):
        headers.append(struct.pack("<10I", 0, kind, flags, addr, 52 + len(body), len(content),
                                   link, 0, 4, entry))
        body += content + bytes(-len(content) % 4)
    head = b"\x7fELF\1\1\1" + bytes(9) + struct.pack(
        "<HHIIIIIHHHHHH", 2, 8, 1, TEXT, 0, 52 + len(body), 0, 52, 0, 0, 40, len(headers), 4)
    return head + body + b"".join(headers)


class SeedTest(unittest.TestCase):
    def test_pointers(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = {name: os.path.join(tmp, name) for name in ("p.toml", "b.elf", "x.json", "o.json")}
            with open(paths["p.toml"], "w") as f:
                f.write(PROFILE)
            with open(paths["b.elf"], "wb") as f:
                f.write(elf())
            with open(paths["x.json"], "w") as f:
                json.dump({"seeds": [{"address": "0xBFC02000", "label": "miss"}]}, f)
            subprocess.run([sys.executable, "-B", TOOL, "--profile", paths["p.toml"],
                            "--elf", paths["b.elf"], "--extra", paths["x.json"],
                            "--out", paths["o.json"]], check=True, stdout=subprocess.DEVNULL)
            with open(paths["o.json"]) as f:
                seeds = {int(s["address"], 16): s["label"] for s in json.load(f)["seeds"]}
        ram = {a - 0xBFC10000 + TEXT for a in seeds if a >= 0xBFC10000}
        self.assertEqual(ram, {0x500, 0x510, 0x520, 0x538, 0x580})
        self.assertEqual(seeds[0xBFC10080], "callback")
        self.assertEqual(seeds[0xBFC02000], "miss")


if __name__ == "__main__":
    unittest.main()
