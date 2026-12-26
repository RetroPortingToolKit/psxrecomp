#!/usr/bin/env python3
"""The release check that starts a packaged player in netplay mode.

A title's host profile catalog names the exact build it qualifies. When it is
stale, the finished program refuses every match while all other release checks
pass. These tests drive the check with stand-in programs (no game, no disc).
"""
import json
import os
from pathlib import Path
import re
import socket
import sys
import tempfile
from types import SimpleNamespace
import textwrap
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import package_title_release as ptr  # noqa: E402
from release import netplay_admission as na  # noqa: E402
from test_package_title_release import CONFIG, Fixture, write_stage, zip_stage  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
REASON = 'No qualified simulation profile is available for this host.'


class ProgramAnswer(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def ask(self, body):
        program = self.root / 'program.py'
        program.write_text('import os, sys\n' + textwrap.dedent(body), encoding='utf-8')
        env = dict(os.environ, PYTHONIOENCODING='utf-8')
        return na.check([sys.executable, program], 'game disc.cue', cwd=self.root, env=env)

    def test_admission_ends_the_waiting_program(self):
        offer = self.ask('''
            print('psxrecomp: host offer profile=fixture.release revision=3 backend=ENHANCED', file=sys.stderr, flush=True)
            print('psxrecomp: netplay waiting for peer START + tick-0 admit', flush=True)
            sys.stdin.read()
            import threading; threading.Event().wait()   # waits for a player who never joins
        ''')
        self.assertEqual(offer, 'profile=fixture.release revision=3')

    def test_refusal_reports_the_programs_own_words(self):
        with self.assertRaises(na.NotAdmitted) as caught:
            self.ask('''
                print('psxrecomp: netplay refused: %s', file=sys.stderr, flush=True)
                sys.exit(1)
            ''' % REASON)
        self.assertEqual(str(caught.exception), 'netplay refused: ' + REASON)

    def test_other_refusal_form(self):
        with self.assertRaisesRegex(na.NotAdmitted, 'netplay refused: no verified disc TOC'):
            self.ask("print('psxrecomp: netplay refused \\u2014 no verified disc TOC', flush=True)")

    def test_exit_without_an_answer_is_a_failure(self):
        with self.assertRaisesRegex(na.NotAdmitted, r'(?s)exit code 7.*profile requires OpenGL'):
            self.ask("print('profile requires OpenGL', flush=True); sys.exit(7)")

    def test_program_that_cannot_start_is_a_failure(self):
        with self.assertRaisesRegex(na.NotAdmitted, 'cannot start'):
            na.check([self.root / 'missing'], 'd.cue', cwd=self.root, env=dict(os.environ))

    def test_starts_hidden_as_one_ordinary_player(self):
        self.ask('''
            import json
            json.dump(sys.argv[1:], open('args.json', 'w'))
            print('psxrecomp: netplay waiting for peer', flush=True)
        ''')
        args = json.loads((self.root / 'args.json').read_text())
        self.assertIn('--hidden-window', args)
        self.assertIn('--no-launcher', args)
        self.assertEqual(args[args.index('--disc') + 1], 'game disc.cue')
        # np_host_direct_loopback_scope() grants lab profiles to numeric
        # 127.0.0.1 pairs. A release must be admitted without them.
        for option in ('--net-bind', '--net-peer'):
            self.assertRegex(args[args.index(option) + 1], r'^localhost:\d+$')

    def test_peer_port_stays_reserved_while_the_program_runs(self):
        self.ask('''
            import socket
            port = int(sys.argv[sys.argv.index('--net-peer') + 1].split(':')[1])
            probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                probe.bind(('127.0.0.1', port))
            except OSError:
                print('psxrecomp: netplay waiting for peer', flush=True)
        ''')

    def test_engine_still_prints_these_answers(self):
        source = (ROOT / 'runtime/src/main.cpp').read_text(encoding='utf-8')
        self.assertIn('"' + na.ADMITTED, source)
        refusals = re.findall(r'"(psxrecomp: netplay refused[^"]*)"', source)
        self.assertGreaterEqual(len(refusals), 2)
        for text in refusals:
            self.assertRegex(text.replace('\\n', ''), na.REFUSED)

    def test_check_has_no_time_limit(self):
        source = Path(na.__file__).read_text(encoding='utf-8')
        self.assertNotRegex(source, r'timeout|settimeout|time\.(sleep|monotonic|time)|import time')


class PlayerEnvironment(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.base = {'PATH': 'dev-tools', 'DISPLAY': ':0', 'WAYLAND_DISPLAY': 'w', 'PSX_RENDERER': 'x',
                     'LNG_SCRIPT': 'x', 'RNET_SIM_LOSS_PCT': '9', 'SDL_VIDEODRIVER': 'x11',
                     'TITLE_RECOMP_DISC': 'x', 'SystemRoot': r'C:\Windows', 'KEEP': '1'}

    def test_developer_settings_do_not_reach_the_player(self):
        env = na.environment(self.root, 'windows', base=self.base, strip=('TITLE_RECOMP_',))
        for key in ('PSX_RENDERER', 'LNG_SCRIPT', 'RNET_SIM_LOSS_PCT', 'SDL_VIDEODRIVER', 'TITLE_RECOMP_DISC'):
            self.assertNotIn(key, env)
        self.assertEqual(env['KEEP'], '1')
        self.assertEqual(env['PATH'], r'C:\Windows\System32;C:\Windows')
        self.assertEqual((env['PSX_HIDDEN_WINDOW'], env['SDL_AUDIO_DRIVER']), ('1', 'dummy'))
        for key in ('TEMP', 'APPDATA', 'LOCALAPPDATA', 'HOME'):
            self.assertTrue(Path(env[key]).is_relative_to(self.root))

    def test_linux_has_no_display_to_open_a_window_on(self):
        env = na.environment(self.root, 'linux', base=self.base)
        self.assertNotIn('DISPLAY', env)
        self.assertNotIn('WAYLAND_DISPLAY', env)
        self.assertEqual(env['SDL_VIDEO_DRIVER'], 'offscreen')
        self.assertEqual(env['PATH'], 'dev-tools')


class PackageGate(unittest.TestCase):
    def setUp(self):
        self.fixture = Fixture()
        self.addCleanup(self.fixture.close)
        self.root = self.fixture.root
        (self.root / 'game.toml').write_text('[game]\nid = "SLUS-00000"\nname = "Fixture"\nexe = "SLUS_000.00"\ndisc = "disc/game.cue"\n')
        (self.root / 'disc').mkdir()
        (self.root / 'disc/game.cue').write_text('cue')
        (self.root / 'dist').mkdir()
        self.stage = self.root / 'stage'
        write_stage(self.stage, 'public')

    def artifact(self, netplay):
        path = self.stage / 'RELEASE_MANIFEST.json'
        manifest = json.loads(path.read_text())
        manifest.pop('netplay', None)
        if netplay is not None:
            manifest['netplay'] = netplay
        path.write_text(json.dumps(manifest))
        artifact = self.root / 'dist' / ptr.artifact_name(self.fixture.config(), 'v1.2.3', 'public', 'windows')
        zip_stage(self.stage, artifact)
        return artifact

    def declare(self, text='[title]\nexecutable = "fixture"\nwindow_title = "Fixture"\n[build]\nnetplay = true\n'):
        (self.root / 'title.toml').write_text(text)

    def verify(self, artifact, answer='profile=x revision=1', **kwargs):
        effect = answer if isinstance(answer, Exception) else None
        with mock.patch.object(na, 'check', side_effect=effect, return_value=answer) as check:
            ptr.verify_artifact(artifact, self.fixture.config(), 'public', 'v1.2.3', **kwargs)
        return check

    def test_refusal_fails_the_package_with_its_exact_text(self):
        with self.assertRaises(ptr.PackagingError) as caught:
            self.verify(self.artifact(True), na.NotAdmitted('netplay refused: ' + REASON))
        self.assertIn('packaged Fixture.exe does not start it: netplay refused: ' + REASON,
                      str(caught.exception))
        # Neither extraction nor player data stays behind.
        self.assertEqual([p.name for p in (self.root / 'dist').iterdir() if p.is_dir()], [])

    def test_admitted_package_passes_and_runs_the_extracted_program(self):
        check = self.verify(self.artifact(True))
        command, disc = check.call_args.args
        self.assertEqual(command[0].name, 'Fixture.exe')
        self.assertIn('.psx-release-verify-', str(command[0]))
        self.assertEqual(disc, self.root / 'disc/game.cue')

    def test_title_without_netplay_is_not_started(self):
        (self.root / 'disc/game.cue').unlink()   # and needs no disc
        self.verify(self.artifact(False)).assert_not_called()
        self.verify(self.artifact(None)).assert_not_called()

    def test_older_package_follows_the_title_declaration(self):
        self.declare()
        self.assertTrue(self.fixture.config().netplay)
        self.verify(self.artifact(None)).assert_called_once()
        self.verify(self.artifact(False)).assert_not_called()   # what was built wins

    def test_recipe_argument_declares_netplay(self):
        (self.root / 'release.toml').write_text(CONFIG.format(extra='').replace(
            '-DPSX_PGXP_VARIANT=OFF', '-DPSX_NETPLAY=ON'))
        self.assertTrue(self.fixture.config().netplay)

    def test_missing_disc_is_an_error_and_never_a_skip(self):
        (self.root / 'disc/game.cue').unlink()
        with self.assertRaisesRegex(ptr.PackagingError, r'needs the original disc: .*game\.cue not found'):
            self.verify(self.artifact(True))
        other = self.root / 'other.cue'
        other.write_text('cue')
        self.assertEqual(self.verify(self.artifact(True), disc=str(other)).call_args.args[1], other.resolve())

    def test_unnamed_disc_is_an_error(self):
        (self.root / 'game.toml').write_text('[game]\nid = "SLUS-00000"\n')
        with self.assertRaisesRegex(ptr.PackagingError, 'names no disc'):
            self.verify(self.artifact(True))

    def test_linux_starts_the_appimage_entry_point_with_private_data(self):
        (self.root / 'packaging').mkdir()
        (self.root / 'packaging/x.desktop').write_text('x')
        (self.root / 'release.toml').write_text(CONFIG.format(
            extra='[linux]\ndesktop_file = "packaging/x.desktop"\npayload_dir = "fixture"\nenv_prefix = "FIX"\n'))
        manifest = dict(executable='Fixture', netplay=True)
        private, app = self.root / 'private', self.root / 'squashfs-root'
        with mock.patch.object(na, 'check', return_value='x') as check:
            ptr.check_netplay_admission(self.fixture.config(), manifest, 'linux', app / 'usr/share/fixture',
                                        private, app_root=app)
        self.assertEqual(check.call_args.args[0], [app / 'AppRun'])
        env = check.call_args.kwargs['env']
        self.assertEqual(env['APPDIR'], str(app))
        self.assertTrue(Path(env['FIX_DATA_DIR']).is_relative_to(private))

    def test_regional_backend_is_started_with_its_own_disc(self):
        for name, text in (('backend.toml', CONFIG.format(extra='').replace(
                'version_file = "VERSION"', 'version_file = "VERSION"\ngame_toml = "jp.toml"')),
                           ('jp.toml', '[game]\ndisc = "disc/jp.cue"\n'), ('disc/jp.cue', 'cue'),
                           ('regional.toml', 'x')):
            (self.root / name).write_text(text)
        (self.root / 'release.toml').write_text(CONFIG.format(
            extra='[[backend]]\nconfig = "backend.toml"\ndestination = "jp"\n').replace(
            'version_file = "VERSION"', 'version_file = "VERSION"\nbackend_catalog = "regional.toml"'))
        child = self.stage / 'jp'
        child.mkdir()
        (child / 'RELEASE_MANIFEST.json').write_text(json.dumps(dict(executable='Japan.exe', netplay=True)))
        with mock.patch.object(na, 'check', return_value='x') as check:
            ptr.check_netplay_admission(self.fixture.config(), dict(executable='Fixture.exe', netplay=False),
                                        'windows', self.stage, self.root / 'private')
        self.assertEqual(check.call_args.args, ([child / 'Japan.exe'], self.root / 'disc/jp.cue'))

    def test_build_records_whether_it_offers_netplay(self):
        for option, expected in (('ON', True), ('OFF', False), (None, False)):
            ctx = SimpleNamespace(
                config=self.fixture.config(), stage=self.stage, version='v1.2.3', channel='public',
                platform='windows', game_id='SLUS-00000', exe_name='Fixture.exe', mod_packages=[],
                bios_backends=['OpenBIOS'], cache={} if option is None else {'PSX_NETPLAY': option},
                prov=dict(source_commit='a', source_dirty=False, dirty_paths=[], framework_commit='b',
                          recomp_ui_commit=None))
            self.assertIs(ptr.write_manifest(ctx, {})['netplay'], expected)


if __name__ == '__main__':
    unittest.main()
