#!/usr/bin/env python3
"""Fragment islands stop at functions their region already serves.

A strong-root fragment is one recompiler run seeded only with its roots, so a
root whose tail jumps reach the region's functions walked all of them into
one C function. Ape Escape's 0x80100C84 island became a single 321,795-line
function (12 MB of C) and GCC ran out of memory in it under the 4 GiB
per-process build cap. A `partition_boundary` seed caps the walk exactly as a
sibling root caps a region function. Islands within the compile-unit budget
keep their historical output byte for byte; only an oversized island is
regenerated capped.

Usage: test_fragment_partition_boundaries.py [--recompiler <exe>]
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import compile_overlays as CO  # noqa: E402

LOAD = 0x80100000
NOP = 0x00000000
JR_RA = 0x03E00008
FRAME = 0x27BDFFE0          # addiu sp,sp,-32
ADDIU = 0x24420001          # addiu v0,v0,1
ROOT_PC = LOAD + 0x100      # the island root
OWNED = LOAD + 0x200        # a function the region shard already serves
RECOMPILER = None


def jump(target):
    return 0x08000000 | ((target >> 2) & 0x03FFFFFF)


def island_image(size=0x1000) -> bytes:
    data = bytearray(size)
    for addr, word in {ROOT_PC: FRAME, ROOT_PC + 4: jump(OWNED),
                       ROOT_PC + 8: NOP, OWNED: ADDIU,
                       OWNED + 4: JR_RA, OWNED + 8: NOP}.items():
        struct.pack_into('<I', data, addr - LOAD, word)
    return bytes(data)


def covers(ranges: str, pc: int) -> bool:
    for line in ranges.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[0] == 'R':
            lo, length = int(parts[1], 16), int(parts[2], 16)
            if lo <= pc < lo + length:
                return True
    return False


class StopFragment(Exception):
    pass


class RecompilerBoundaryTests(unittest.TestCase):
    def setUp(self):
        if not RECOMPILER:
            self.skipTest('pass --recompiler (ctest always does)')

    def run_recompiler(self, seed_lines):
        data = island_image()
        with tempfile.TemporaryDirectory() as tmp:
            psx = Path(tmp) / 'frag.psx'
            psx.write_bytes(CO.make_psxexe(LOAD, ROOT_PC, data, guard_bytes=0))
            seeds = Path(tmp) / 'seeds.txt'
            seeds.write_text(''.join(line + '\n' for line in seed_lines))
            out = Path(tmp) / 'out'
            out.mkdir()
            proc = subprocess.run(
                [RECOMPILER, str(psx), '--seeds', str(seeds),
                 '--out-dir', str(out), '--overlay'],
                capture_output=True, text=True, cwd=str(ROOT))
            ranges = next(out.glob('*_full.ranges'), None)
            source = next(out.glob('*_full.c'), None)
            return (proc, ranges.read_text() if ranges else '',
                    source.read_text() if source else '')

    def test_island_swallows_the_owned_function_without_a_boundary(self):
        proc, ranges, _src = self.run_recompiler(
            [f'dispatch_root 0x{ROOT_PC:08X}'])
        self.assertEqual(proc.returncode, 0, proc.stderr or proc.stdout)
        self.assertTrue(covers(ranges, OWNED), ranges)

    def test_boundary_caps_the_island_and_exits_to_the_owner(self):
        proc, ranges, src = self.run_recompiler(
            [f'partition_boundary 0x{OWNED:08X}',
             f'dispatch_root 0x{ROOT_PC:08X}'])
        self.assertEqual(proc.returncode, 0, proc.stderr or proc.stdout)
        self.assertIn('1 partition boundary cap the walks', proc.stdout)
        self.assertIn(f'F {ROOT_PC:08X}', ranges)
        self.assertFalse(covers(ranges, OWNED), ranges)
        self.assertNotIn(f'func_{OWNED:08X}(CPUState', src)
        # the jump leaves the island for the owner (dispatcher exit)
        self.assertTrue(f'call_by_address(cpu, 0x{OWNED:08X}u)' in src or
                        f'cpu->pc = 0x{OWNED:08X}u; return;' in src, src[-800:])

    def test_boundary_that_is_also_a_root_is_refused(self):
        proc, _ranges, _src = self.run_recompiler(
            [f'partition_boundary 0x{ROOT_PC:08X}',
             f'dispatch_root 0x{ROOT_PC:08X}'])
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn('both a requested entry and a partition_boundary',
                      proc.stderr)


class FragmentBatchTests(unittest.TestCase):
    """compile_fragment_batch regenerates only an oversized island."""

    def run_batch(self, island_lines, budget):
        data = island_image()
        calls = []
        real_run, real_budget = CO.subprocess.run, CO.FRAGMENT_LINE_BUDGET
        real_patch = CO.patch_generated_c

        def stop(*_args, **_kw):
            raise StopFragment()

        def fake_run(cmd, **kw):
            seeds = Path(cmd[cmd.index('--seeds') + 1]).read_text()
            calls.append(seeds.splitlines())
            if len(calls) > 1:
                return subprocess.CompletedProcess(cmd, 1, '', 'stop')
            out = Path(cmd[cmd.index('--out-dir') + 1])
            (out / 'frag_full.c').write_text('x\n' * island_lines)
            (out / 'frag_full.ranges').write_text('')
            return subprocess.CompletedProcess(cmd, 0, '', '')
        args = argparse.Namespace(recompiler='recomp.exe', game_toml=__file__,
                                  project_root=None, runtime_include='.')
        CO.subprocess.run, CO.FRAGMENT_LINE_BUDGET = fake_run, budget
        CO.patch_generated_c = stop
        result = ('stopped', 'stopped after generation')
        try:
            with open(os.devnull, 'w') as sink:
                stdout, sys.stdout = sys.stdout, sink
                try:
                    result = CO.compile_fragment_batch(
                        [ROOT_PC], data, LOAD, len(data), LOAD & 0x1FFFFFFF,
                        '.', args, {}, {}, guard_bytes=0,
                        partition_boundaries=(ROOT_PC & 0x1FFFFFFF,
                                              OWNED & 0x1FFFFFFF))
                except StopFragment:
                    pass
                finally:
                    sys.stdout = stdout
        finally:
            CO.subprocess.run, CO.FRAGMENT_LINE_BUDGET = real_run, real_budget
            CO.patch_generated_c = real_patch
        return calls, result

    def test_island_within_budget_keeps_its_uncapped_seeds(self):
        calls, _result = self.run_batch(island_lines=3, budget=10)
        self.assertEqual(len(calls), 1)
        self.assertFalse(any(line.startswith('partition_boundary')
                             for line in calls[0]))

    def test_oversized_island_is_regenerated_capped(self):
        calls, result = self.run_batch(island_lines=11, budget=10)
        self.assertEqual(len(calls), 2)
        self.assertEqual(result[1].split(':')[0], 'recompiler-error')
        boundaries = [line for line in calls[1]
                      if line.startswith('partition_boundary')]
        # the requested root itself is never a boundary of its own island
        self.assertEqual(boundaries, [f'partition_boundary 0x{OWNED:08X}'])
        self.assertIn(f'dispatch_root 0x{ROOT_PC:08X}', calls[1])

    def test_boundaries_are_part_of_the_fail_memo_identity(self):
        data = island_image()
        key = lambda bounds: CO._interior_fail_key(  # noqa: E731
            LOAD & 0x1FFFFFFF, ROOT_PC, data, LOAD, len(data), (), (), 1,
            False, {}, 0, partition_boundaries=bounds)
        self.assertNotEqual(key(()), key((OWNED & 0x1FFFFFFF,)))
        self.assertEqual(key((OWNED,)), key((OWNED & 0x1FFFFFFF,)))


class StaticFragmentTests(unittest.TestCase):
    """The static isolated path uses the same budget and boundaries."""

    def run_static_fragment(self, island_lines, budget):
        data = island_image()
        calls = []
        real_run, real_budget = CO.subprocess.run, CO.FRAGMENT_LINE_BUDGET
        real_patch = CO.patch_generated_c_static

        def stop(*_args, **_kw):
            raise StopFragment()

        def fake_run(cmd, **kw):
            seeds = Path(cmd[cmd.index('--seeds') + 1]).read_text()
            calls.append(seeds.splitlines())
            if len(calls) > 1:
                return subprocess.CompletedProcess(cmd, 1, '', 'stop')
            out = Path(cmd[cmd.index('--out-dir') + 1])
            (out / 'frag_full.c').write_text('x\n' * island_lines)
            (out / 'frag_full.ranges').write_text('')
            return subprocess.CompletedProcess(cmd, 0, '', '')

        args = argparse.Namespace(recompiler='recomp.exe', game_toml=__file__,
                                  project_root=None, cps=False)
        CO.subprocess.run, CO.FRAGMENT_LINE_BUDGET = fake_run, budget
        CO.patch_generated_c_static = stop
        result = ('stopped', 'stopped after generation')
        try:
            try:
                result = CO.generate_interior_fragment_static(
                    ROOT_PC, data, LOAD, len(data), LOAD & CO.PHYS_MASK,
                    args, guard_bytes=4,
                    partition_boundaries=(ROOT_PC, OWNED, OWNED & CO.PHYS_MASK,
                                          OWNED + 1, LOAD - 4,
                                          LOAD + len(data) - 4))
            except StopFragment:
                pass
        finally:
            CO.subprocess.run, CO.FRAGMENT_LINE_BUDGET = real_run, real_budget
            CO.patch_generated_c_static = real_patch
        return calls, result

    def test_static_island_at_budget_keeps_its_uncapped_seeds(self):
        calls, _result = self.run_static_fragment(island_lines=10, budget=10)
        self.assertEqual(calls, [[f'dispatch_root 0x{ROOT_PC:08X}']])

    def test_static_oversized_island_is_regenerated_capped(self):
        calls, result = self.run_static_fragment(island_lines=11, budget=10)
        self.assertEqual(len(calls), 2)
        self.assertEqual(result, (None, 'recompiler: exit 1'))
        # Exclude the requested root, duplicate aliases, unaligned addresses
        # and the non-analysable guard word, just as the DLL generator does.
        self.assertEqual(calls[1], [f'partition_boundary 0x{OWNED:08X}',
                                   f'dispatch_root 0x{ROOT_PC:08X}'])

    def test_static_real_recompiler_caps_the_owned_function(self):
        if not RECOMPILER:
            self.skipTest('pass --recompiler (ctest always does)')
        data = island_image()
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / 'fixture.psx'
            image.write_bytes(CO.make_psxexe(LOAD, ROOT_PC, data, guard_bytes=0))
            seeds = Path(tmp) / 'fixture-seeds.txt'
            seeds.write_text(f'dispatch_root 0x{ROOT_PC:08X}\n')
            config = Path(tmp) / 'game.toml'
            config.write_text('[game]\nid="TEST"\nname="fragment boundary"\n'
                              f'exe="{image.as_posix()}"\n'
                              f'[recompiler]\nseeds="{seeds.as_posix()}"\n')
            args = argparse.Namespace(recompiler=RECOMPILER,
                                      game_toml=str(config),
                                      project_root=str(ROOT), cps=False)
            real_budget = CO.FRAGMENT_LINE_BUDGET
            try:
                uncapped, reason = CO.generate_interior_fragment_static(
                    ROOT_PC, data, LOAD, len(data), LOAD & CO.PHYS_MASK,
                    args, guard_bytes=0, partition_boundaries=(OWNED,))
                self.assertEqual(reason, 'ok')
                self.assertIsNotNone(uncapped)
                self.assertTrue(any(start <= OWNED < start + size
                                    for variant in uncapped['variants']
                                    for start, size in variant['ranges']))
                CO.FRAGMENT_LINE_BUDGET = 1
                with open(os.devnull, 'w') as sink:
                    stdout, sys.stdout = sys.stdout, sink
                    try:
                        capped, reason = CO.generate_interior_fragment_static(
                            ROOT_PC, data, LOAD, len(data), LOAD & CO.PHYS_MASK,
                            args, guard_bytes=0, partition_boundaries=(OWNED,))
                    finally:
                        sys.stdout = stdout
                self.assertEqual(reason, 'ok')
                self.assertIsNotNone(capped)
                self.assertFalse(any(start <= OWNED < start + size
                                     for variant in capped['variants']
                                     for start, size in variant['ranges']))
                self.assertEqual({v['addr'] for v in capped['variants']}, {ROOT_PC})
            finally:
                CO.FRAGMENT_LINE_BUDGET = real_budget

    def test_static_fragment_stays_in_its_known_span(self):
        """A jump into the padding between known spans is not followed.

        WipEout 3's NTSC patch: a code cave ending in `j` to an earlier cave of
        the same page. The image holds zeros there, so the walk compiled NOPs
        with a guard that RAM never matches, and the AOT audit refused it."""
        if not RECOMPILER:
            self.skipTest('pass --recompiler (ctest always does)')
        span, root = LOAD + 0x40, LOAD + 0x44
        words = [0] * 0x10 + [0, 0x24420001,                       # addiu v0,v0,1
                              0x08000000 | ((LOAD + 8) & 0x0FFFFFFF) >> 2, 0]
        data = b''.join(w.to_bytes(4, 'little') for w in words)
        with tempfile.TemporaryDirectory() as tmp:
            image = Path(tmp) / 'fixture.psx'
            image.write_bytes(CO.make_psxexe(LOAD, root, data, guard_bytes=0))
            config = Path(tmp) / 'game.toml'
            (Path(tmp) / 'seeds.txt').write_text(f'dispatch_root 0x{root:08X}\n')
            config.write_text('[game]\nid="TEST"\nname="known spans"\n'
                              f'exe="{image.as_posix()}"\n'
                              f'[recompiler]\nseeds="{(Path(tmp) / "seeds.txt").as_posix()}"\n')
            args = argparse.Namespace(recompiler=RECOMPILER, game_toml=str(config),
                                      project_root=str(ROOT), cps=True)

            def lowest(**known):
                part, reason = CO.generate_interior_fragment_static(
                    root, data, LOAD, len(data), LOAD & CO.PHYS_MASK, args,
                    guard_bytes=0, **known)
                self.assertEqual(reason, 'ok')
                return min(CO._canonical_guest_addr(start) for v in part['variants']
                           for start, _size in v['ranges'])
            self.assertLess(lowest(), span)
            self.assertGreaterEqual(
                lowest(producer_ranges=((span, LOAD + len(data)),)), span)


if __name__ == '__main__':
    ap = argparse.ArgumentParser()
    ap.add_argument('--recompiler')
    args, rest = ap.parse_known_args()
    RECOMPILER = args.recompiler
    unittest.main(argv=[sys.argv[0]] + rest)
