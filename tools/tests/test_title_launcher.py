"""A title chooses its launcher once, in title.toml."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import title  # noqa: E402
import title_project  # noqa: E402

GAME = '[game]\nname = "Fixture"\nid = "SLUS-00000"\nexe = "disc/SLUS_000.00"\n'


class TitleLauncherTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def declare(self, line=""):
        (self.root / "game.toml").write_text(GAME, encoding="utf-8")
        (self.root / "title.toml").write_text("[title]\n" + line + "\n[build]\n", encoding="utf-8")
        return title_project.load_title(self.root)

    def add(self, *options):
        """Run `title.py add` with every child process recorded, not started."""
        commands = []

        def run(argv, root):
            commands.append([str(a) for a in argv])
            if "--write-game-toml" in commands[-1]:
                (self.root / "game.toml").write_text(GAME, encoding="utf-8")

        argv = ["title.py", "add", "--project-root", str(self.root), "--disc", "fixture.cue", *options]
        with patch.object(sys, "argv", argv), patch.object(title, "run", run), \
                patch.dict("os.environ"):
            title.main()
        added = [c[-1] for c in commands if c[:3] == ["git", "submodule", "add"]]
        return added, title_project.load_title(self.root)["title"]["launcher"]

    def test_undeclared_title_keeps_recomp_ui(self):
        self.assertEqual(self.declare()["title"]["launcher"], "recomp-ui")

    def test_external_reaches_the_cmake_data(self):
        output = self.root / "title.cmake"
        title_project.write_cmake(self.declare('launcher = "external"'), output)
        self.assertIn("set(PSXT_LAUNCHER [===[external]===])", output.read_text(encoding="utf-8"))

    def test_unknown_launcher_is_refused(self):
        with self.assertRaisesRegex(ValueError, "title.launcher"):
            self.declare('launcher = "other"')

    def test_add_fetches_recomp_ui_by_default(self):
        self.assertEqual(self.add("--launcher", "recomp-ui"), (["psxrecomp", "recomp-ui"], "recomp-ui"))
        self.assertEqual(title_project.DEFAULT_LAUNCHER, "recomp-ui")

    def test_add_external_never_fetches_recomp_ui(self):
        self.assertEqual(self.add("--launcher", "external"), (["psxrecomp"], "external"))


if __name__ == "__main__":
    unittest.main()
