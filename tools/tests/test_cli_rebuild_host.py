"""psxrecomp_cli.py rebuild: host portability and configure-flag precedence.

No cmake, compiler or game runs: configure/build are replaced by recorders, so
these cases pin what the CLI asks CMake for, and that the pre-build mtime clamp
works on hosts without lutimes (Windows CPython).
"""
import os
from pathlib import Path
import shutil
import sys
import tempfile
import time
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT), str(ROOT / 'tools')]
import psxrecomp_cli as cli  # noqa: E402


class ClampFutureMtimesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.future = time.time() + 3600

    def tearDown(self):
        self.tmp.cleanup()

    def touch_future(self, rel):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('x')
        os.utime(path, (self.future, self.future))
        return path

    def test_clamps_without_lutimes(self):
        # Windows CPython: os.utime is absent from supports_follow_symlinks and
        # follow_symlinks=False raises NotImplementedError, not OSError.
        log = self.touch_future('build-release.log')
        with mock.patch.object(cli, '_UTIME_NOFOLLOW', False):
            self.assertEqual(cli.clamp_future_mtimes(self.root), 1)
        self.assertLessEqual(log.stat().st_mtime, time.time())

    def test_skips_build_dir(self):
        self.touch_future('build-release/out.o')
        src = self.touch_future('src/a.c')
        self.assertEqual(
            cli.clamp_future_mtimes(self.root, skip=self.root / 'build-release'), 1)
        self.assertLessEqual(src.stat().st_mtime, time.time())

    def test_never_retimes_symlink_target_without_lutimes(self):
        outside = tempfile.TemporaryDirectory()
        self.addCleanup(outside.cleanup)
        target = Path(outside.name) / 'target.txt'
        target.write_text('x')
        os.utime(target, (self.future, self.future))
        try:
            os.symlink(target, self.root / 'link.txt')
        except (OSError, NotImplementedError):
            self.skipTest('symlinks unavailable on this host')
        with mock.patch.object(cli, '_UTIME_NOFOLLOW', False):
            self.assertEqual(cli.clamp_future_mtimes(self.root), 0)
        self.assertGreater(target.stat().st_mtime, time.time())


class RebuildConfigureFlagsTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        (self.root / 'game.toml').write_text('[game]\nid = "TEST-00001"\n')
        self.configures = []

    def tearDown(self):
        self.tmp.cleanup()

    def rebuild(self, extra, pgo=False):
        args = cli.build_parser().parse_args(
            ['rebuild', '--config', str(self.root / 'game.toml'),
             '--project-root', str(self.root), '--build-dir', 'build-x',
             *(['--force-pgo', '--disc', str(self.root / 'game.toml')] if pgo
               else ['--no-pgo']),
             *[f'--cmake-extra={e}' for e in extra]])
        exe = self.root / 'build-x' / 'psx-runtime.exe'

        def configure(root, build_dir, pgo, extra, progress):
            self.configures.append((pgo, list(extra)))

        with mock.patch.object(cli, 'activate_embedded_toolchain', return_value=True), \
             mock.patch.object(cli, '_cmake_configure', side_effect=configure), \
             mock.patch.object(cli, '_cmake_build'), \
             mock.patch.object(cli, 'run_pgo_train'), \
             mock.patch.object(cli, '_resolve_runtime_exe', return_value=(exe, '')), \
             mock.patch.object(cli, 'stage_overlay_toolchain_for_product'):
            self.assertEqual(cli.cmd_rebuild(args, mock.Mock()), cli.EXIT_OK)

    @staticmethod
    def debug_tools(extra):
        values = [e.split('=', 1)[1] for e in extra if e.startswith('-DPSX_DEBUG_TOOLS=')]
        return values[-1]  # CMake applies the last -D for a name

    def test_shipping_build_defaults_debug_tools_off(self):
        self.rebuild([])
        self.assertEqual([self.debug_tools(e) for _, e in self.configures], ['OFF'])

    def test_cmake_extra_overrides_debug_tools(self):
        self.rebuild(['-DPSX_DEBUG_TOOLS=ON'])
        self.rebuild(['-DPSX_BUILD_MODE=debug', '-DPSX_DEBUG_TOOLS=OFF'])
        self.assertEqual([self.debug_tools(e) for _, e in self.configures], ['ON', 'OFF'])

    def test_debug_and_qa_modes_keep_debug_tools(self):
        for mode in ('debug', 'qa', 'quick', 'release', 'REFERENCE'):
            self.rebuild(['-DPSX_BUILD_MODE=' + mode])
        self.rebuild(['-DPSX_BUILD_MODE:STRING=release', '-DPSX_BUILD_MODE:STRING=debug'])
        self.assertEqual([self.debug_tools(e) for _, e in self.configures],
                         ['ON', 'ON', 'OFF', 'OFF', 'OFF', 'ON'])

    def test_pgo_instrument_stage_keeps_debug_tools_on(self):
        # PGO training drives the debug server; a user OFF must not break it,
        # while the optimized stage still honours the user's choice.
        self.rebuild(['-DPSX_DEBUG_TOOLS=OFF'], pgo=True)
        self.assertEqual([(p, self.debug_tools(e)) for p, e in self.configures],
                         [('generate', 'ON'), ('use', 'OFF')])


class EmitterHostToolsTest(unittest.TestCase):
    """A successful native-tools check must reach the emitter build on POSIX."""

    def build(self, platform, *, download=True, ensured=True):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            cmake = root / 'cmake'
            ninja = root / 'ninja'
            cmake.touch()
            ninja.touch()
            tools = {'cmake': cmake, 'ninja': ninja}
            with mock.patch.object(cli.sys, 'platform', platform), \
                 mock.patch.object(cli, 'activate_embedded_toolchain', return_value=False) as activate, \
                 mock.patch.object(cli, 'ensure_toolchain_for_rebuild', return_value=ensured) as ensure, \
                 mock.patch.object(cli, 'resolve_embedded_toolchain_bin', return_value=None), \
                 mock.patch.object(cli, 'recompiler_source_dir', return_value=ROOT / 'recompiler'), \
                 mock.patch.object(cli, 'find_psxrecomp_game', side_effect=FileNotFoundError), \
                 mock.patch.object(cli, '_which_tool', side_effect=tools.get), \
                 mock.patch.object(cli.subprocess, 'run', return_value=mock.Mock(
                     returncode=0, stdout='', stderr='')) as run:
                built = cli._build_recompiler_targets(
                    root, mock.Mock(), ('psxrecomp-game', 'psxrecomp-bios'),
                    download_toolchain=download, build_dir_override=root / 'build')
                self.assertEqual(built, root / 'build')
                self.assertEqual(run.call_count, 2)
                configure, compile = [call.args[0] for call in run.call_args_list]
                self.assertEqual(configure[0], str(cmake))
                self.assertIn(str(ROOT / 'recompiler'), configure)
                self.assertEqual(compile[0], str(cmake))
                for target in ('psxrecomp-game', 'psxrecomp-bios'):
                    self.assertIn(target, compile)
                if download:
                    ensure.assert_called_once_with(root, mock.ANY, download=True)
                else:
                    ensure.assert_not_called()
                return activate.call_count

    def test_successful_native_ensure_builds_emitters(self):
        for platform in ('linux', 'darwin'):
            with self.subTest(platform=platform):
                self.assertEqual(self.build(platform), 1)

    def test_explicit_no_download_keeps_system_tool_fallback(self):
        for platform in ('linux', 'darwin', 'win32'):
            with self.subTest(platform=platform):
                self.build(platform, download=False)

    def test_windows_successful_ensure_still_requires_usable_pack(self):
        with self.assertRaisesRegex(RuntimeError, 'bin/ is not usable'):
            self.build('win32')


class CmakeBuildToolTest(unittest.TestCase):
    """Build must run the cmake that configured the tree, never a PATH cmake.

    On Windows a PATH ``cmake`` is often MSYS2's, which rewrites the Windows
    build directory as ``/f/.../F:/...`` and fails.
    """

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.build = Path(self.tmp.name) / 'build-release'
        self.build.mkdir()
        self.configured = Path(self.tmp.name) / 'toolchain' / 'bin' / 'cmake.exe'
        self.configured.parent.mkdir(parents=True)
        self.configured.write_text('')

    def tearDown(self):
        self.tmp.cleanup()

    def build_cmd(self):
        calls = []

        def run(cmd, **_):
            calls.append(cmd)
            return mock.Mock(returncode=0, stdout='', stderr='')

        with mock.patch.object(cli.subprocess, 'run', side_effect=run):
            cli._cmake_build(self.build, 'psx-runtime', mock.Mock())
        return calls[0]

    def test_uses_cmake_command_from_cache(self):
        (self.build / 'CMakeCache.txt').write_text(
            'CMAKE_GENERATOR:INTERNAL=Ninja\n'
            f'CMAKE_COMMAND:INTERNAL={self.configured}\n')
        with mock.patch.object(cli, '_which_tool', return_value=Path('/msys/usr/bin/cmake')):
            self.assertEqual(self.build_cmd()[0], str(self.configured))

    def test_falls_back_to_path_without_cache(self):
        with mock.patch.object(cli, '_which_tool', return_value=Path('/usr/bin/cmake')):
            self.assertEqual(self.build_cmd()[0], str(Path('/usr/bin/cmake')))

    def test_stale_cache_entry_falls_back_to_path(self):
        (self.build / 'CMakeCache.txt').write_text(
            f'CMAKE_COMMAND:INTERNAL={self.configured.parent / "gone.exe"}\n')
        with mock.patch.object(cli, '_which_tool', return_value=Path('/usr/bin/cmake')):
            self.assertEqual(self.build_cmd()[0], str(Path('/usr/bin/cmake')))

    def test_no_cmake_anywhere_is_an_error(self):
        with mock.patch.object(cli, '_which_tool', return_value=None):
            with self.assertRaises(RuntimeError):
                cli._cmake_build(self.build, 'psx-runtime', mock.Mock())


class PgoTrainAudioTest(unittest.TestCase):
    """A muted training run must select SDL's silent driver, window or not."""

    def train_env(self, **options):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exe = root / 'game.exe'
            exe.write_bytes(b'')
            with mock.patch.object(cli, '_resolve_runtime_exe', return_value=(exe, None)), \
                    mock.patch.object(cli.time, 'sleep'), \
                    mock.patch.dict(os.environ), \
                    mock.patch.object(cli.subprocess, 'Popen') as popen:
                for name in ('SDL_AUDIO_DRIVER', 'SDL_AUDIODRIVER'):
                    os.environ.pop(name, None)
                popen.return_value.poll.return_value = 0
                # Nothing really ran, so there is no profile to merge.
                with self.assertRaisesRegex(RuntimeError, 'no PGO profiles'):
                    cli.run_pgo_train(root, root / 'build', exe_basename='game', target='psx-runtime',
                                      disc=root / 'game.cue', config=root / 'game.toml', train_secs=1,
                                      train_runs=1, progress=mock.Mock(), **options)
            return popen.call_args.kwargs['env']

    def test_muted_window_uses_the_dummy_driver(self):
        env = self.train_env(mute_host_audio=True, hide_video=False)
        self.assertEqual((env['SDL_AUDIO_DRIVER'], env['SDL_AUDIODRIVER']), ('dummy', 'dummy'))

    def test_unmuted_window_keeps_the_host_driver(self):
        env = self.train_env(mute_host_audio=False, hide_video=False)
        self.assertNotIn('SDL_AUDIO_DRIVER', env)
        self.assertNotIn('SDL_AUDIODRIVER', env)



class MovedBuildDirTest(unittest.TestCase):
    """A game folder that was moved or copied after its setup."""

    PLAYER = ('saves/card1.mcd', 'settings.toml', 'mods/state.toml', 'mods/texture-packs/pack/a.png',
              'mods/own/cmake_install.cmake', 'Game')
    STATE = ('CMakeCache.txt', 'build.ninja', '.ninja_log', 'cmake_install.cmake', 'CMakeFiles/a.o',
             'sub/cmake_install.cmake', 'sub/CMakeFiles/b.o', '_deps/x-subbuild/CMakeCache.txt')

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.old = Path(tmp.name) / 'old'
        self.new = Path(tmp.name) / 'new'
        self.build = self.old / 'build-release'
        for rel in self.PLAYER + self.STATE:
            path = self.build / rel
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(rel)
        self.cache(self.build, self.old)
        sub = self.build / '_deps/x-subbuild'
        self.cache(sub, sub)

    @staticmethod
    def cache(folder, home):
        (folder / 'CMakeCache.txt').write_text(
            f'CMAKE_CACHEFILE_DIR:INTERNAL={folder.as_posix()}\n'
            f'CMAKE_HOME_DIRECTORY:INTERNAL={home.as_posix()}\n')

    def configure(self, root, tools=('cmake',)):
        done = mock.Mock(returncode=0, stdout='', stderr='')
        with mock.patch.object(cli, '_which_tool', lambda name: name if name in tools else None), \
                mock.patch.object(cli, 'resolve_embedded_toolchain_bin', lambda root: None), \
                mock.patch.object(cli.subprocess, 'run', return_value=done):
            cli._cmake_configure(root, root / 'build-release', pgo='', extra=[], progress=mock.Mock())

    def left(self, root, names):
        return [rel for rel in names if (root / 'build-release' / rel).exists()]

    def test_same_place_keeps_the_build(self):
        self.configure(self.old)
        self.assertEqual(self.left(self.old, self.STATE), list(self.STATE))

    def test_moved_folder_loses_the_cmake_state_only(self):
        self.old.rename(self.new)
        self.configure(self.new)
        self.assertEqual(self.left(self.new, self.STATE), [])
        self.assertEqual(self.left(self.new, self.PLAYER), list(self.PLAYER))

    def test_copy_beside_the_original(self):
        shutil.copytree(self.old, self.new)
        self.configure(self.new)
        self.assertEqual(self.left(self.new, self.STATE), [])
        self.assertEqual(self.left(self.old, self.STATE), list(self.STATE))

    def test_other_generator_keeps_what_the_player_has(self):
        # An interrupted build left a cache made without Ninja; Ninja is there now.
        with open(self.build / 'CMakeCache.txt', 'a') as cache:
            cache.write('CMAKE_GENERATOR:INTERNAL=Unix Makefiles\n')
        self.configure(self.old, tools=('cmake', 'ninja'))
        self.assertEqual(self.left(self.old, self.STATE), [])
        for rel in self.PLAYER:
            self.assertEqual((self.build / rel).read_text(), rel)

    def test_pruned_setup_still_shows_the_move(self):
        # A finished setup removes the main cache; the dependencies keep theirs.
        (self.build / 'CMakeCache.txt').unlink()
        self.assertFalse(cli._build_dir_was_moved(self.build, self.old))
        self.old.rename(self.new)
        self.assertTrue(cli._build_dir_was_moved(self.new / 'build-release', self.new))


if __name__ == '__main__':
    unittest.main()
