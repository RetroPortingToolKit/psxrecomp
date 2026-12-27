"""A disc may keep its boot file in a directory. Source-owned fixtures only: no retail data."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tools" / "new_project_layout")]
import prepare_disc as prepare
import probe_disc as probe

BOOT = "SLES_000.00"


def record(name, lba, size, directory=False):
    encoded = (name if directory else name + ";1").encode()
    rec = bytearray(33 + len(encoded) + (len(encoded) % 2 == 0))
    rec[0] = len(rec)
    struct.pack_into("<I", rec, 2, lba)
    struct.pack_into("<I", rec, 10, size)
    rec[25] = 2 if directory else 0
    rec[32] = len(encoded)
    rec[33:33 + len(encoded)] = encoded
    return bytes(rec)


def cooked_disc(folder, cnf_path):
    sectors = [bytearray(2048) for _ in range(30)]
    sectors[16][1:6] = b"CD001"
    struct.pack_into("<I", sectors[16], 158, 20)
    struct.pack_into("<I", sectors[16], 166, 2048)
    cnf = b"BOOT = cdrom:\\" + cnf_path.encode() + b";1\r\n"
    exe = bytearray(4096)
    exe[:8] = b"PS-X EXE"
    struct.pack_into("<I", exe, 0x10, 0x80010000)
    struct.pack_into("<I", exe, 0x18, 0x80010000)
    struct.pack_into("<I", exe, 0x1C, 2048)
    sectors[21][:len(cnf)] = cnf
    sectors[22][:] = exe[:2048]
    sectors[23][:] = exe[2048:]
    root = record("SYSTEM.CNF", 21, len(cnf))
    if folder:
        root += record(folder, 24, 2048, directory=True)
        sectors[24][:] = record(BOOT, 22, len(exe)).ljust(2048, b"\0")
    else:
        root += record(BOOT, 22, len(exe))
    sectors[20][:len(root)] = root
    return b"".join(sectors)


class BootDirectoryTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def disc(self, folder, cnf_path):
        image = self.root / "game.bin"
        image.write_bytes(prepare.iso_to_bin(cooked_disc(folder, cnf_path)))
        cue = self.root / "game.cue"
        cue.write_text('FILE "game.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
        return image, cue

    def test_boot_file_in_a_directory(self):
        image, cue = self.disc("GAME", "GAME\\" + BOOT)
        p = probe.probe(cue)
        self.assertEqual(p.boot_exe, "GAME/" + BOOT)
        self.assertEqual(p.serial, "SLES-00000")
        self.assertEqual(p.serial_exe, BOOT)
        toml = probe.render_game_toml(p, disc_rel="disc/game.cue", out_dir="disc", players=1)
        self.assertIn(f'exe = "disc/GAME/{BOOT}"', toml)
        self.assertIn(f'boot_exe = "GAME/{BOOT}"', toml)
        # What the config names is what prepare_disc can extract.
        _, files = prepare.extract_via(prepare.read_user_bin, image.read_bytes(), p.boot_exe)
        self.assertEqual(files[p.boot_exe][:8], b"PS-X EXE")

    def test_boot_file_at_the_root_is_unchanged(self):
        _, cue = self.disc(None, BOOT)
        p = probe.probe(cue)
        self.assertEqual((p.boot_exe, p.serial_exe, p.serial), (BOOT, BOOT, "SLES-00000"))

    def test_missing_directory_is_refused(self):
        _, cue = self.disc("GAME", "OTHER\\" + BOOT)
        with self.assertRaisesRegex(SystemExit, "boot directory 'OTHER' not on disc"):
            probe.probe(cue)

    @unittest.skipUnless(shutil.which("bash"), "needs bash")
    def test_boot_name_check_ignores_the_directory(self):
        (self.root / "game.toml").write_text(f'[prepare_disc]\nboot_exe = "GAME/{BOOT}"\n')
        (self.root / "CMakeLists.txt").write_text(f'  GEN_MARKER "generated/{BOOT}_dispatch.c"\n')
        run = subprocess.run(["bash", str(ROOT / "tools/ci/check_boot_exe.sh"), str(self.root)],
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("boot-EXE names agree", run.stdout)


if __name__ == "__main__":
    unittest.main()
