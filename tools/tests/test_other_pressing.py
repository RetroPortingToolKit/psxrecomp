"""Another pressing of a known disc: other track digests, same boot program.
Source-owned fixtures only: the synthetic ISO of test_psx_chd."""
from __future__ import annotations

import contextlib
import hashlib
import io
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from test_psx_chd import BOOT, cooked_disc  # also puts the tools on sys.path
import prepare_disc as prepare
import psx_chd
import psxrecomp_cli as cli
import probe_disc
from sdk_progress import ProgressReporter

PROGRAM_SHA256 = hashlib.sha256(cooked_disc()[22 * 2048:23 * 2048]).hexdigest()


def other_pressing() -> bytes:
    iso = bytearray(cooked_disc())
    iso[23 * 2048] = 1  # a sector outside the boot program
    return prepare.iso_to_bin(bytes(iso))


class FakeChd:
    """A one-track CHD without libchdr: ChdDisc over in-memory sectors."""

    def __init__(self, data: bytes):
        self.data = data
        self.tracks = psx_chd.build_track_table(
            [psx_chd.ChdTrack(1, "MODE2_RAW", "NONE", len(data) // 2352)], v2=[True])
        self.data_frames = self.tracks[0].frames

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        pass

    def iter_track_chunks(self, track):
        yield self.data

    def read_track(self, track):
        return self.data


class OtherPressingTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.data = other_pressing()
        self.known = hashlib.sha1(prepare.iso_to_bin(cooked_disc())).hexdigest()
        (self.root / "Other.bin").write_bytes(self.data)
        self.cue = self.root / "Other.cue"
        self.cue.write_text('FILE "Other.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
        self.chd = self.root / "Other.chd"
        self.chd.write_bytes(b"stand-in")
        for name, value in (("find_libchdr", lambda *a: Path("libchdr.fake")),
                            ("LibChdr", lambda path: None),
                            ("ChdDisc", lambda path, lib: FakeChd(self.data))):
            patcher = patch.object(psx_chd, name, value)
            patcher.start()
            self.addCleanup(patcher.stop)

    def prep(self, **extra):
        return {"boot_exe": BOOT, "known_sha1": [self.known], **extra}

    def verify(self, disc, prep):
        log = io.StringIO()
        identity = cli.verify_disc_path(
            disc, prep, skip_hash=False, progress=ProgressReporter(log_stream=log))
        return identity, log.getvalue()

    def test_listed_program_is_accepted(self):
        for disc in (self.cue, self.chd):
            with self.subTest(disc.suffix):
                prep = self.prep(known_boot_sha256=[PROGRAM_SHA256.upper()])
                identity, log = self.verify(disc, prep)
                self.assertTrue(identity["verified"])
                self.assertEqual(log.count("Another pressing with the same game program"), 1)
                args = SimpleNamespace(skip_hash_check=False)
                self.assertFalse(cli.disc_matched_known_digests(identity, prep, args))

    def test_unlisted_or_unreadable_program_is_refused_by_name(self):
        for disc in (self.cue, self.chd):
            for extra, shown in (({}, PROGRAM_SHA256), ({"boot_exe": "NONE.EXE"}, "unreadable")):
                with self.subTest((disc.suffix, shown)):
                    with self.assertRaises(cli.DiscVerifyError) as ctx:
                        self.verify(disc, self.prep(known_boot_sha256=["0" * 64], **extra))
                    self.assertIn(f"sha256={shown}", str(ctx.exception))

    def test_without_the_key_nothing_changes(self):
        for disc in (self.cue, self.chd):
            with self.subTest(disc.suffix):
                with self.assertRaises(cli.DiscVerifyError) as ctx:
                    self.verify(disc, self.prep())
                self.assertNotIn("boot program", str(ctx.exception))

    def run_prepare(self, source: Path, boot_hashes: str):
        config = self.root / "game.toml"
        config.write_text(
            f'[game]\nid = "SLUS-00000"\n[prepare_disc]\nboot_exe = "{BOOT}"\n'
            f'known_sha1 = ["{self.known}"]\n{boot_hashes}', encoding="utf-8")
        output = io.StringIO()
        args = ["prepare_disc.py", str(source), "--config", str(config),
                "--out-dir", str(self.root / f"out{source.suffix}")]
        with patch.object(sys, "argv", args), contextlib.redirect_stdout(output), \
                contextlib.redirect_stderr(output), patch.object(prepare, "_configure_stdio"):
            code = prepare.main()
        return code, output.getvalue()

    def test_prepare_disc(self):
        for disc in (self.cue, self.chd):
            with self.subTest(disc.suffix):
                code, log = self.run_prepare(disc, f'known_boot_sha256 = [\n  "{PROGRAM_SHA256}",\n]\n')
                self.assertEqual(code, 0, log)
                self.assertIn("another pressing with the same game program", log)
                code, log = self.run_prepare(disc, f'known_boot_sha256 = ["{"0" * 64}"]\n')
                self.assertEqual(code, 1, log)
                self.assertIn(f"sha256={PROGRAM_SHA256}", log)
                code, log = self.run_prepare(disc, "")
                self.assertEqual(code, 1, log)
                self.assertNotIn("boot program", log)

    def test_new_projects_get_the_key(self):
        with contextlib.redirect_stderr(io.StringIO()):
            probe = probe_disc.probe(self.cue)
        self.assertIn(f'known_boot_sha256 = ["{PROGRAM_SHA256}"]',
                      probe_disc.render_game_toml(probe, disc_rel="Other.cue", out_dir="disc", players=1))


if __name__ == "__main__":
    unittest.main()
