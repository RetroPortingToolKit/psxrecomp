#!/usr/bin/env python3
"""Player/development diagnostics policy: title keys, CMake mode decisions,
the packager's ring declaration check and the Linux package guide.

Usage: test_diagnostic_rings_policy.py [--cmake PATH]
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import package_title_release as ptr  # noqa: E402
import title_project  # noqa: E402

POLICY = ROOT / 'runtime/psx_diagnostics_policy.cmake'
CMAKE = os.environ.get('PSX_TEST_CMAKE') or shutil.which('cmake')


def cmake_rows(build):
    """The title data rows write_cmake emits for a [build] table."""
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / 'title.cmake'
        title_project.write_cmake({'title': {}, 'build': dict(build)}, out)
        return out.read_text(encoding='utf-8').splitlines()


class TitleKeyTests(unittest.TestCase):
    def test_both_player_exceptions_default_false(self):
        rows = cmake_rows({})
        self.assertIn('set(PSXT_RELEASE_TCP_DEBUG [===[OFF]===])', rows)
        self.assertIn('set(PSXT_RELEASE_DIAG_RINGS [===[OFF]===])', rows)

    def test_keys_are_independent(self):
        rows = cmake_rows({'release_tcp_debug': True})
        self.assertIn('set(PSXT_RELEASE_TCP_DEBUG [===[ON]===])', rows)
        self.assertIn('set(PSXT_RELEASE_DIAG_RINGS [===[OFF]===])', rows)
        rows = cmake_rows({'release_diag_rings': True})
        self.assertIn('set(PSXT_RELEASE_TCP_DEBUG [===[OFF]===])', rows)
        self.assertIn('set(PSXT_RELEASE_DIAG_RINGS [===[ON]===])', rows)

    def test_keys_are_strict_booleans(self):
        for key in ('release_tcp_debug', 'release_diag_rings'):
            for value in ('true', 1, 0, 'yes', None):
                with self.subTest(key=key, value=value):
                    with self.assertRaisesRegex(ValueError, 'build.%s must be a boolean' % key):
                        cmake_rows({key: value})

    def test_title_cannot_define_the_ring_switch(self):
        for name in ('PSX_HAS_DIAGNOSTIC_RINGS=1', 'PSX_HAS_TCP_DEBUG=1'):
            with self.subTest(name=name):
                with self.assertRaisesRegex(ValueError, 'owned by the engine build mode'):
                    cmake_rows({'source_definitions': {'src/hook.c': [name]}})


class CMakeModeTests(unittest.TestCase):
    def setUp(self):
        if not CMAKE:
            self.skipTest('cmake not found')
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.src = Path(self.tmp.name) / 'src'
        self.src.mkdir()
        (self.src / 'CMakeLists.txt').write_text(
            'cmake_minimum_required(VERSION 3.20)\nproject(policy_fixture NONE)\n'
            'include("%s")\n'
            'psxrecomp_diagnostics_policy("${MODE}" "${TCP}" "${RINGS}" "${TOOLS}" tcp rings)\n'
            'file(WRITE "${CMAKE_BINARY_DIR}/result.txt" "${tcp}|${rings}")\n' % POLICY.as_posix())
        self.runs = 0

    def decide(self, mode, tcp=False, rings=False, tools=False):
        self.runs += 1
        build = Path(self.tmp.name) / ('build%d' % self.runs)
        result = subprocess.run(
            [CMAKE, '-S', str(self.src), '-B', str(build), '-DMODE=' + mode,
             '-DTCP=' + ('ON' if tcp else 'OFF'), '-DRINGS=' + ('ON' if rings else 'OFF'),
             '-DTOOLS=' + ('ON' if tools else 'OFF')], capture_output=True, text=True)
        if result.returncode:
            return result
        return (build / 'result.txt').read_text()

    def test_development_modes_keep_everything(self):
        for mode in ('quick', 'debug', 'qa', 'REFERENCE'):
            with self.subTest(mode=mode):
                self.assertEqual(self.decide(mode), '1|1')
                self.assertEqual(self.decide(mode, tools=True), '1|1')

    def test_player_build_compiles_both_out(self):
        self.assertEqual(self.decide('release'), '0|0')

    def test_player_opt_ins_are_separate(self):
        self.assertEqual(self.decide('release', tcp=True), '1|0')
        self.assertEqual(self.decide('release', rings=True), '0|1')
        self.assertEqual(self.decide('release', tcp=True, rings=True), '1|1')
        self.assertEqual(self.decide('release', tcp=True, rings=True, tools=True), '1|1')

    def test_player_debug_tools_require_the_ring_opt_in(self):
        result = self.decide('release', tcp=True, tools=True)
        self.assertNotIsInstance(result, str)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('build.release_diag_rings', result.stderr)


class PackagerRingDeclarationTests(unittest.TestCase):
    def ctx(self, preserve):
        return SimpleNamespace(config=SimpleNamespace(preserve_diagnostic_rings=preserve))

    def test_matching_declarations(self):
        self.assertTrue(ptr.check_diagnostic_rings(self.ctx(True), {'PSX_DIAGNOSTIC_RINGS': 'ON'}))
        self.assertFalse(ptr.check_diagnostic_rings(self.ctx(False), {'PSX_DIAGNOSTIC_RINGS': 'OFF'}))

    def test_recipe_preserves_but_runtime_compiled_out(self):
        with self.assertRaisesRegex(ptr.PackagingError, 'release_diag_rings = true'):
            ptr.check_diagnostic_rings(self.ctx(True), {'PSX_DIAGNOSTIC_RINGS': 'OFF'})

    def test_undeclared_rings_in_player_build(self):
        with self.assertRaisesRegex(ptr.PackagingError, 'does not\\s+declare'):
            ptr.check_diagnostic_rings(self.ctx(False), {'PSX_DIAGNOSTIC_RINGS': 'ON'})

    def test_engine_before_the_policy_is_not_guessed(self):
        self.assertIsNone(ptr.check_diagnostic_rings(self.ctx(True), {}))
        self.assertIsNone(ptr.check_diagnostic_rings(self.ctx(False), {}))


class LinuxGuideTests(unittest.TestCase):
    def ctx(self, root, linux_guide=None):
        windows = root / 'START_HERE.txt'
        windows.write_text('Game - @VERSION@ - Windows x64\n\nRun Game.exe, then press Play.\n',
                           encoding='utf-8')
        config = SimpleNamespace(
            name='Game-USA', display_name='Game (USA)', start_here=windows,
            linux=dict(start_here=linux_guide, env_prefix='GAME_RECOMP'), path=root / 'release.toml')
        return SimpleNamespace(config=config, platform='linux', version='1.2.3', channel='public')

    def test_linux_package_never_gets_the_windows_guide(self):
        with tempfile.TemporaryDirectory() as tmp:
            ctx = self.ctx(Path(tmp))
            text = ptr.platform_start_here(ctx)
            self.assertIsNone(ptr.linux_guide_problem(text))
            self.assertIn('Game (USA) - 1.2.3 - Linux x86_64 AppImage', text)
            self.assertIn('chmod +x Game-USA-v1.2.3-linux-x86_64.AppImage', text)
            self.assertIn('GAME_RECOMP_DATA_DIR', text)
            self.assertNotIn('.exe', text)
            ctx.platform = 'windows'
            self.assertIn('Run Game.exe', ptr.platform_start_here(ctx))

    def test_title_linux_guide_is_used_and_checked(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            guide = root / 'linux.txt'
            guide.write_text('Game - @VERSION@ - Linux AppImage\n\nRun the AppImage.\n', encoding='utf-8')
            self.assertEqual(ptr.platform_start_here(self.ctx(root, guide)),
                             'Game - 1.2.3 - Linux AppImage\n\nRun the AppImage.\n')
            guide.write_text('Game - @VERSION@\n\nRun Game.exe.\n', encoding='utf-8')
            with self.assertRaisesRegex(ptr.PackagingError, 'Windows instructions'):
                ptr.platform_start_here(self.ctx(root, guide))
            guide.write_text('Game - @VERSION@\n\nPress Play.\n', encoding='utf-8')
            with self.assertRaisesRegex(ptr.PackagingError, 'how to run the AppImage'):
                ptr.platform_start_here(self.ctx(root, guide))


if __name__ == '__main__':
    if '--cmake' in sys.argv:
        index = sys.argv.index('--cmake')
        CMAKE = sys.argv[index + 1]
        del sys.argv[index:index + 2]
    unittest.main()
