#!/usr/bin/env python3
"""Cut a PSXRecomp title release: one command, every platform, both channels.

    psxrecomp/tools/package_title_release.py --channel public|playtest
        [--config packaging/release.toml] [--platform windows|linux|all]

Run from the title repository root (or pass --root). The title keeps only its
release config (packaging/release.toml, see docs/RELEASING_A_TITLE.md); every
step below is the framework's, so a release fix lands once for every title.

--channel is REQUIRED and has no default:
  public    public production release. -DPSX_RELEASE_CHANNEL=public, so
            PSX_PUBLIC_RELEASE=ON. Recording starts on; the optional input display
            starts off in both channels.
  playtest  non-public playtest package. The same independent defaults apply; every
            artifact name carries "-playtest".
Every audit runs in the matching mode.

What one run owns, in order (any failure ends with one line
"PACKAGING FAILED: <reason>" and a non-zero exit; nothing warns and continues):
  1. source provenance: title/framework/recomp-ui commits; refuses a dirty
     tracked tree unless --allow-dirty (recorded in the manifest).
  2. emitters: psxrecomp-game AND psxrecomp-bios, always, up front.
  3. source preparation: recompiled OpenBIOS present (regen if missing),
     game C regenerated from the disc, static AOT units when the title's AOT
     mode is "static". On Windows, --platform linux/all prepares once here and
     the Linux build compiles the same audited sources.
  4. configure + build: Release, diagnostic tools off unless the recipe declares
     a preserved-ring exception, OpenBIOS-only backend
     (PSXRECOMP_BIOS_STEMS=OpenBIOS), PSX_RELEASE_CHANNEL=<channel>,
     PSX_GAME_VERSION from the title's version file; every owned value is
     read back from CMakeCache.txt.
  5. stage: executable, assets, OpenBIOS + notice, configs, mod catalog
     (verified against the build's own catalog list; developer-channel
     features pruned from public packages), overlay cache via the original-
     disc AOT pipeline (AOT mode "cache") and/or overlay toolchain, notices,
     title docs, START_HERE.txt with @VERSION@ stamped, execution contract.
  6. gates: no disc/BIOS dumps/saves/personal state/generated C/build kit;
     OpenBIOS only; diagnostics defaults per channel; Windows executable
     imports only system DLLs; static AOT receipt matches the linked sources.
  7. artifact: Windows ZIP (portable POSIX names) or Linux AppImage
     (tools/package_appimage.sh, fixed linuxdeploy/appimagetool pins), its
     .sha256, RELEASE_MANIFEST.json inside, then the artifact is re-opened /
     extracted and verified (`verify` below) before success is printed.
  8. online play: a title built with netplay is started from that extracted
     artifact, hidden, as one player of a two-player session. The package fails
     with the program's own words unless it admits the session.

Linux from Windows: --platform linux (or all) runs the Linux half inside WSL
(default distribution) on the same checkout, from /mnt/<drive>/...

    package_title_release.py verify --channel C [--config ...] ARTIFACT
re-checks a finished ZIP or AppImage by extracting it.
--disc names the original disc for step 8 (default: the title's [game].disc).
"""
from __future__ import annotations

import argparse
import errno
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import platform as _platform
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

try:
    import tomllib
except ModuleNotFoundError:  # Python < 3.11
    import tomli as tomllib  # type: ignore

TOOLS = Path(__file__).resolve().parent
FRAMEWORK = TOOLS.parent
sys.path.insert(0, str(FRAMEWORK / 'external/shared-cores/recomp-platform-core'))
from recomp_toolchain import cmake_compiler_args, compiler_name, executable, prepend_path
from recomp_windows import parse_imports
from recomp_build import build_command, configure_command, job_count
from recomp_project import read_manifest

sys.path.insert(0, str(TOOLS))
import runtime_hot_pgo
from utf8_console import use_utf8_console

CHANNELS = ('public', 'playtest')
DIAGNOSTICS_DEFAULTS = {'recording': True, 'osd': False}
PLATFORMS = ('windows', 'linux')
ARTIFACT_SUFFIX = {'windows': 'windows-x64.zip', 'linux': 'linux-x86_64.AppImage'}
TOOLCHAIN_PLATFORM = {'windows': 'win', 'linux': 'linux'}
AOT_MODES = ('cache', 'static', 'audited-cache', 'none')
OPENBIOS_SIZE = 524288
CREATE_NO_WINDOW = 0x08000000
PUBLIC_FORBIDDEN_MODS = frozenset((
    'psx.enhancement.cd-speed', 'psx.enhancement.fast-loading'))

# Flags the packager owns. A title's [build].cmake_args may not set them.
OWNED_CMAKE = ('CMAKE_BUILD_TYPE', 'PSX_BUILD_MODE', 'PSX_EXECUTION_PROFILE',
               'PSX_DEBUG_TOOLS', 'PSX_RELEASE_CHANNEL',
               'PSX_PUBLIC_RELEASE', 'PSXRECOMP_BIOS_STEMS', 'PSX_GAME_VERSION',
               'PSX_SOURCE_COMMIT', 'PSXRECOMP_ROOT', 'PSX_RUNTIME_IPO', 'PSX_PGO',
               'PSXRECOMP_BIOS_EMITTER_BUILD_DIR',
               'CMAKE_EXPORT_COMPILE_COMMANDS', 'CMAKE_PROJECT_INCLUDE',
               'PSX_RUNTIME_HOT_PGO_MODE', 'PSX_RUNTIME_HOT_PGO_TARGET', 'PSX_NATIVE_KERNEL')

# Windows system DLLs a self-contained release executable may import.
SYSTEM_DLLS = frozenset('''
advapi32 bcrypt bcryptprimitives cfgmgr32 comdlg32 crypt32 d2d1 d3d11 d3d12 dbghelp dinput8 dwmapi
dwrite dxgi gdi32 hid imm32 iphlpapi kernel32 msvcrt ntdll ole32 oleaut32
opengl32 rpcrt4 setupapi shell32 shlwapi ucrtbase user32 userenv uxtheme
version winhttp winmm wintrust ws2_32
'''.split())

# Never in a player package (beyond bios/openbios.bin).
DISC_SUFFIXES = {'.cue', '.iso', '.img', '.chd', '.ccd', '.sub', '.mds', '.mdf',
                 '.pbp', '.ecm', '.mcd', '.mcr', '.pst', '.pack', '.srm', '.gme'}
PERSONAL_NAMES = {'settings.toml', 'disc.cfg', 'bios.cfg', 'rom.cfg', 'state.toml',
                  'state.toml.tmp', 'keybinds.ini', 'overlay_captures.json',
                  'diagnostics-location.txt', 'psx_last_run_report.json',
                  'psx_crash.txt', 'psx_freeze_heartbeat.json'}
BUILD_KIT = ('psxrecomp', 'recomp-ui', 'generated', 'seeds', 'src', 'disc', 'iso', 'overlay_toolchain',
             'saves', 'toolchain', 'CMakeLists.txt', 'codegen_setup.c',
             'codegen_setup.h', 'psxrecomp_cli.py', 'psxrecomp-game',
             'psxrecomp-game.exe', 'psxrecomp-bios', 'psxrecomp-bios.exe')


class PackagingError(Exception):
    pass


def fail(message):
    raise PackagingError(message)


def log(message=''):
    print(message, flush=True)


def sha256(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as stream:
        for block in iter(lambda: stream.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def host_platform():
    if os.name == 'nt':
        return 'windows'
    if sys.platform.startswith('linux'):
        return 'linux'
    fail('unsupported host %s: packaging runs on Windows or Linux' % sys.platform)


def run(command, what, cwd=None, env=None, capture=False):
    """Run a child, stream its output, fail loudly on a non-zero exit.

    Output is piped through this process so CREATE_NO_WINDOW never loses it:
    no child ever opens a console window on the desktop."""
    command = [str(c) for c in command]
    log('+ ' + ' '.join(shlex.quote(c) for c in command))
    kwargs = dict(cwd=str(cwd) if cwd else None, env=env, stdin=subprocess.DEVNULL,
                  stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if os.name == 'nt':
        # A console of its own would read batch files in the legacy code page, so
        # share this process's (hidden when it had none) once that is UTF-8.
        kwargs['creationflags'] = 0 if use_utf8_console() else CREATE_NO_WINDOW
    try:
        process = subprocess.Popen(command, **kwargs)
    except OSError as error:
        fail('%s: cannot start %s (%s)' % (what, command[0], error))
    captured = []
    for raw in process.stdout:
        line = raw.decode('utf-8', 'replace')
        if capture:
            captured.append(line)
        else:
            sys.stdout.write(line)
            sys.stdout.flush()
    process.stdout.close()
    code = process.wait()
    if code != 0:
        if capture:
            sys.stdout.write(''.join(captured))
        fail('%s failed (exit %d)' % (what, code))
    return ''.join(captured)


def read_declaration(path):
    if sys.version_info < (3, 11):
        return tomllib.loads(read_text(path))  # Legacy tomli packaging hosts.
    return read_manifest(path, format='toml')


def read_text(path):
    return Path(path).read_text(encoding='utf-8-sig')


# --------------------------------------------------------------------------
# Config
# --------------------------------------------------------------------------
class Config:
    """packaging/release.toml, validated. Unknown keys are errors (a typo in a
    release config must not silently drop a step)."""

    SCHEMA = {
        '': {'schema', 'product', 'build', 'aot', 'overlay_toolchain', 'diagnostics',
             'payload', 'linux', 'hooks', 'backend'},
        'product': {'name', 'display_name', 'exe_name', 'version_file', 'game_toml',
                    'player_game_toml', 'runtime_target', 'zip_folder', 'launcher_boxart',
                    'backend_catalog'},
        'build': {'cmake_args', 'linux_cmake_args', 'windows_cmake_args', 'regenerate',
                  'binary_identity', 'selective_pgo', 'pgo_train_seconds', 'pgo_train_frames',
                  'pgo_train_headless', 'preserve_diagnostic_rings'},
        'aot': {'mode', 'profile', 'cps'},
        'overlay_toolchain': {'ship'},
        'diagnostics': {'game_id', 'package_id', 'replay_helper', 'allow_hd_textures'},
        'payload': {'start_here', 'files', 'build_files', 'build_trees', 'game_options'},
        'linux': {'app_run', 'desktop_file', 'icon', 'payload_dir', 'env_prefix',
                  'prune_unreferenced_libs', 'start_here'},
        'hooks': {'prepare', 'post_build', 'post_stage'},
    }

    def __init__(self, path, root):
        self.path = Path(path)
        self.root = Path(root)
        self.speedrun = False
        if not self.path.is_file():
            fail('release config not found: %s' % self.path)
        try:
            data = read_declaration(self.path)
        except (tomllib.TOMLDecodeError, UnicodeError) as error:
            fail('%s: %s' % (self.path, error))
        self._check_keys(data)
        if data.get('schema') != 1:
            fail('%s: schema must be 1' % self.path)
        product = self._table(data, 'product', required=True)
        self.name = self._name(product, 'name')
        self.display_name = self._str(product, 'display_name', self.name)
        self.exe_name = product.get('exe_name')
        if self.exe_name is not None:
            self._name(product, 'exe_name')
        self.version_file = self._file(product, 'version_file', required=True)
        self.game_toml = self._file(product, 'game_toml', default='game.toml')
        self.player_game_toml = self._file(product, 'player_game_toml',
                                           default=product.get('game_toml', 'game.toml'))
        self.runtime_target = self._str(product, 'runtime_target', 'psx-runtime')
        self.zip_folder = self._str(product, 'zip_folder', '')
        if self.zip_folder:
            self._name(product, 'zip_folder')
        self.launcher_boxart = self._file(product, 'launcher_boxart')
        self.generated_boxart = None
        self.backend_catalog = self._file(product, 'backend_catalog')
        self.backends = []
        backends = data.get('backend', [])
        if not isinstance(backends, list):
            fail('backend must be an array of recipe declarations')
        destinations = []
        for entry in backends:
            if not isinstance(entry, dict) or set(entry) - {'config', 'destination', 'platforms'}:
                fail('backend entries take config, destination and optional platforms')
            destination = self._relpath(self._str(entry, 'destination', required=True))
            relative = Path(destination)
            if any(relative == old or relative in old.parents or old in relative.parents
                   for old in destinations):
                fail('backend destinations overlap')
            destinations.append(relative)
            platforms = entry.get('platforms', ['windows'])
            if not isinstance(platforms, list) or not platforms or not set(platforms) <= {'windows'}:
                fail('shipped backend handoff currently supports Windows packages')
            self.backends.append(dict(config=self._file(entry, 'config', required=True),
                                      destination=destination, platforms=platforms))
        if self.backends and not self.backend_catalog:
            fail('a backend package needs its matching backend_catalog')

        build = self._table(data, 'build')
        self.cmake_args = self._args(build, 'cmake_args')
        self.compression = False
        # Ships without recomp-ui: declared here, or a PSX_RECOMP_UI=OFF build.
        self.external_launcher = False
        self.netplay = False   # title declaration; a build's own CMake cache wins
        manifest = next((arg.split('=', 1)[1] for arg in self.cmake_args
                         if arg.startswith('-DPSX_TITLE_MANIFEST=')), 'title.toml')
        if (self.root / manifest).is_file():
            from title_project import load_title
            title = load_title(self.root, manifest)
            self.compression = title['build'].get('compression', False)
            self.external_launcher = title['title']['launcher'] == 'external'
            self.netplay = title['build'].get('netplay', False) is True
            if self.launcher_boxart is None:
                cover = title['title'].get('cover')
                if isinstance(cover, str) and cover.startswith('@BUILD@/'):
                    # Title generators run during CMake configuration. The runtime
                    # directory also depends on platform and retained-build options.
                    self.generated_boxart = self._relpath(cover.removeprefix('@BUILD@/'))
                elif cover:
                    self.launcher_boxart = self._file({'cover': cover}, 'cover')
        self.platform_cmake_args = {'linux': self._args(build, 'linux_cmake_args'),
                                    'windows': self._args(build, 'windows_cmake_args')}
        for arg in self.cmake_args:
            declared = re.fullmatch(r'-DPSX_NETPLAY(?::BOOL)?=(.*)', arg)
            if declared:
                self.netplay = cmake_bool(declared.group(1))
        self.regenerate = self._bool(build, 'regenerate', True)
        self.binary_identity = self._str(build, 'binary_identity', '')
        self.selective_pgo = self._bool(build, 'selective_pgo', True)
        self.preserve_diagnostic_rings = self._bool(build, 'preserve_diagnostic_rings', False)
        self.pgo_train_seconds = build.get('pgo_train_seconds', 10)
        if (type(self.pgo_train_seconds) is not int or
                not 1 <= self.pgo_train_seconds <= 300):
            fail('%s: pgo_train_seconds must be an integer from 1 to 300' % self.path)
        # Legacy seconds select the equivalent finite frame workload, never a wall deadline.
        self.pgo_train_frames = build.get('pgo_train_frames', self.pgo_train_seconds * 60)
        if type(self.pgo_train_frames) is not int or not 1 <= self.pgo_train_frames <= 18000:
            fail('%s: pgo_train_frames must be an integer from 1 to 18000' % self.path)
        self.pgo_train_headless = self._bool(build, 'pgo_train_headless', False)

        aot = self._table(data, 'aot')
        self.aot_mode = self._str(aot, 'mode', 'none')
        if self.aot_mode not in AOT_MODES:
            fail('%s: [aot] mode must be one of %s' % (self.path, ', '.join(AOT_MODES)))
        profile = aot.get('profile', '')
        if isinstance(profile, str) and profile.startswith('@BUILD@/'):
            relative = Path(profile.removeprefix('@BUILD@/'))
            if relative.is_absolute() or '..' in relative.parts:
                fail('generated AOT profile must remain in the build tree')
            self.aot_profile = Path(profile)
        else:
            self.aot_profile = self._file(aot, 'profile', required=self.aot_mode in ('cache', 'static'))
        self.aot_cps = self._bool(aot, 'cps', self.aot_mode == 'static')

        # Older declarations may still request the retired SDK payload.
        # Never stage it, including for playtest packages.
        self._bool(self._table(data, 'overlay_toolchain'), 'ship', False)
        self.ship_toolchain = False

        diag = self._table(data, 'diagnostics')
        self.diagnostics = None
        if diag:
            self.diagnostics = dict(game_id=self._str(diag, 'game_id', required=True),
                                    package_id=self._str(diag, 'package_id', required=True),
                                    replay_helper=self._bool(diag, 'replay_helper', True),
                                    allow_hd_textures=self._bool(diag, 'allow_hd_textures', False))

        payload = self._table(data, 'payload', required=True)
        self.ship_game_options = self._bool(payload, 'game_options', True)
        self.start_here = self._file(payload, 'start_here', required=True)
        self.files = []
        for item in payload.get('files', []):
            if isinstance(item, str):
                item = {'from': item, 'to': item}
            if not isinstance(item, dict) or set(item) - {'from', 'to'} or 'from' not in item:
                fail('%s: [payload] files entries are "path" or {from=, to=}' % self.path)
            source = self.root / item['from']
            if not source.is_file():
                fail('%s: payload file not found: %s' % (self.path, item['from']))
            self.files.append((source, self._relpath(item.get('to', item['from']))))
        self.build_files = [self._relpath(p) for p in payload.get('build_files', [])]
        self.build_trees = [self._relpath(p) for p in payload.get('build_trees', [])]

        linux = self._table(data, 'linux')
        self.linux = None
        if linux:
            self.linux = dict(app_run=self._file(linux, 'app_run') or
                              Path(__file__).resolve().parent / 'new_project_layout/templates/AppRun.in',
                              desktop_file=self._file(linux, 'desktop_file', required=True),
                              icon=self._file(linux, 'icon') or
                              Path(__file__).resolve().parents[1] / 'assets/psxrecomp.png',
                              payload_dir=self._name(linux, 'payload_dir'),
                              env_prefix=self._str(linux, 'env_prefix',
                                                   'PSX_' + re.sub(r'[^A-Za-z0-9_]', '_', self.name).upper()),
                              prune_libs=self._bool(linux, 'prune_unreferenced_libs', False),
                              start_here=self._file(linux, 'start_here'))
            if not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', self.linux['env_prefix']):
                fail('%s: linux.env_prefix must be an environment variable prefix' % self.path)

        hooks = self._table(data, 'hooks')
        self.hooks = {}
        for phase in ('prepare', 'post_build', 'post_stage'):
            entries = hooks.get(phase, [])
            if not isinstance(entries, list):
                fail('%s: [[hooks.%s]] must be an array of tables' % (self.path, phase))
            self.hooks[phase] = []
            for entry in entries:
                if not isinstance(entry, dict) or set(entry) - {'command', 'platforms'}:
                    fail('%s: hooks.%s entries take command = [...] and optional platforms'
                         % (self.path, phase))
                command = entry.get('command')
                if (not isinstance(command, list) or not command or
                        not all(isinstance(c, str) for c in command)):
                    fail('%s: hooks.%s command must be a non-empty list of strings'
                         % (self.path, phase))
                platforms = entry.get('platforms', list(PLATFORMS))
                if not set(platforms) <= set(PLATFORMS):
                    fail('%s: hooks.%s platforms must be within %s' % (self.path, phase, PLATFORMS))
                self.hooks[phase].append((command, platforms))

        for args in [self.cmake_args] + list(self.platform_cmake_args.values()):
            for arg in args:
                match = re.match(r'^-D([A-Za-z0-9_]+)', arg)
                # Maintained older builders accept this explicit safe default.
                if re.fullmatch(r'-DPSX_NATIVE_KERNEL(?::BOOL)?=OFF', arg, re.IGNORECASE):
                    continue
                if match and match.group(1) in OWNED_CMAKE:
                    fail('%s: [build] cmake args may not set %s; the packager owns it '
                         '(channel via --channel)' % (self.path, match.group(1)))

    def _check_keys(self, data):
        unknown = set(data) - self.SCHEMA['']
        for table, allowed in self.SCHEMA.items():
            if table and isinstance(data.get(table), dict):
                unknown |= {'%s.%s' % (table, k) for k in set(data[table]) - allowed}
        if unknown:
            fail('%s: unknown key(s): %s' % (self.path, ', '.join(sorted(unknown))))

    def _table(self, data, key, required=False):
        value = data.get(key)
        if value is None:
            if required:
                fail('%s: missing [%s]' % (self.path, key))
            return {}
        if not isinstance(value, dict):
            fail('%s: %s must be a table' % (self.path, key))
        return value

    def _str(self, table, key, default=None, required=False):
        value = table.get(key, default)
        if value is None or (required and value == ''):
            fail('%s: missing %s' % (self.path, key))
        if not isinstance(value, str):
            fail('%s: %s must be a string' % (self.path, key))
        return value

    def _bool(self, table, key, default):
        value = table.get(key, default)
        if not isinstance(value, bool):
            fail('%s: %s must be true or false' % (self.path, key))
        return value

    def _name(self, table, key):
        value = self._str(table, key, required=True)
        if not re.fullmatch(r'[A-Za-z0-9_][A-Za-z0-9_.-]*', value):
            fail('%s: %s %r must be a plain file name' % (self.path, key, value))
        return value

    def _args(self, table, key):
        value = table.get(key, [])
        if not isinstance(value, list) or not all(isinstance(a, str) for a in value):
            fail('%s: %s must be a list of strings' % (self.path, key))
        return value

    def _relpath(self, value):
        path = PurePosixPath(value)
        if path.is_absolute() or '..' in path.parts or not path.parts or ':' in value:
            fail('%s: %r must be a relative path inside the package' % (self.path, value))
        return path.as_posix()

    def _file(self, table, key, default=None, required=False):
        value = table.get(key, default)
        if value is None:
            if required:
                fail('%s: missing %s' % (self.path, key))
            return None
        if not isinstance(value, str):
            fail('%s: %s must be a string' % (self.path, key))
        path = self.root / value
        if not path.is_file():
            fail('%s: %s not found: %s' % (self.path, key, value))
        return path

    def version(self):
        raw = read_text(self.version_file).strip()
        if not raw or not re.fullmatch(r'v?[0-9][0-9A-Za-z.+-]*', raw):
            fail('%s: invalid version %r' % (self.version_file, raw))
        return raw


def artifact_name(config, version, channel, plat):
    bare = version[1:] if version.startswith('v') else version
    suffix = '-playtest' if channel == 'playtest' else ''
    if config.speedrun:
        suffix += '-speedrun'
    return '%s-v%s%s-%s' % (config.name, bare, suffix, ARTIFACT_SUFFIX[plat])


# --------------------------------------------------------------------------
# Provenance
# --------------------------------------------------------------------------
def git_executable():
    explicit = os.environ.get('PSX_RELEASE_GIT')
    if explicit:
        return explicit
    if os.name == 'nt':
        # PowerShell's `git` is often devkitPro MSYS git, which cannot read a
        # worktree whose .git names an F:/ path.
        for candidate in (r'C:\Program Files\Git\cmd\git.exe',):
            if os.path.isfile(candidate):
                return candidate
    found = shutil.which('git')
    if not found:
        fail('git not found (set PSX_RELEASE_GIT)')
    return found


def git(repo, *args):
    return run([git_executable(), '-C', repo] + list(args), 'git %s' % ' '.join(args),
               capture=True).strip()


def provenance(root, ui_root, *, framework_root=None):
    """Commits and cleanliness, from git or (inside WSL) from the Windows parent."""
    framework_root = Path(framework_root or FRAMEWORK)
    env = os.environ
    if env.get('PSX_RELEASE_SOURCE_COMMIT'):
        return dict(source_commit=env['PSX_RELEASE_SOURCE_COMMIT'],
                    source_date_epoch=int(env.get('PSX_RELEASE_SOURCE_DATE_EPOCH') or 0),
                    source_dirty=env.get('PSX_RELEASE_SOURCE_DIRTY') == '1',
                    dirty_paths=json.loads(env.get('PSX_RELEASE_DIRTY_PATHS', '[]')),
                    framework_commit=env['PSX_RELEASE_FRAMEWORK_COMMIT'],
                    recomp_ui_commit=env.get('PSX_RELEASE_UI_COMMIT') or None,
                    packager_commit=env.get('PSX_RELEASE_PACKAGER_COMMIT') or
                    git(FRAMEWORK, 'rev-parse', 'HEAD'))
    status = git(root, 'status', '--porcelain', '--untracked-files=no', '--ignore-submodules=none')
    dirty = [line[3:] for line in status.splitlines() if line.strip()]
    fw_status = git(framework_root, 'status', '--porcelain', '--untracked-files=no')
    dirty += ['psxrecomp/' + line[3:] for line in fw_status.splitlines() if line.strip()]
    if framework_root.resolve() != FRAMEWORK.resolve():
        tool_status = git(FRAMEWORK, 'status', '--porcelain', '--untracked-files=no')
        dirty += ['packager/' + line[3:] for line in tool_status.splitlines() if line.strip()]
    ui_commit = None
    if ui_root and (Path(ui_root) / '.git').exists():
        ui_commit = git(ui_root, 'rev-parse', 'HEAD')
    return dict(source_commit=git(root, 'rev-parse', 'HEAD'),
                source_date_epoch=int(git(root, 'log', '-1', '--format=%ct')),
                source_dirty=bool(dirty),
                dirty_paths=dirty, framework_commit=git(framework_root, 'rev-parse', 'HEAD'),
                recomp_ui_commit=ui_commit, packager_commit=git(FRAMEWORK, 'rev-parse', 'HEAD'))


def recomp_ui_root(ctx):
    return None if ctx.config.external_launcher else ctx.root / 'recomp-ui'


def retained_framework_root(ctx):
    """Current packaging tools may consume a different, unchanged compiled engine.

    Bind that engine to both the retained CMake source path and the title's
    committed gitlink; the build receipt still checks its exact commit below.
    """
    cache = cmake_cache(ctx.runtime_build)
    source = cache.get('CMAKE_HOME_DIRECTORY')
    framework = cache.get('PSXRECOMP_ROOT')
    if not source or Path(source).resolve() != ctx.root.resolve() or not framework:
        fail('retained release has no matching title/framework source paths')
    framework = Path(framework).resolve()
    entry = git(ctx.root, 'ls-tree', 'HEAD', '--', 'psxrecomp')
    match = re.fullmatch(r'160000 commit ([0-9a-f]{40})\s+psxrecomp', entry)
    if not match or git(framework, 'rev-parse', 'HEAD') != match.group(1):
        fail('retained compiled framework differs from the title engine gitlink')
    return framework


# --------------------------------------------------------------------------
# Toolchain
# --------------------------------------------------------------------------
class Toolchain:
    def __init__(self, plat, toolchain_bin):
        self.platform = plat
        self.env = dict(os.environ)
        if plat == 'windows':
            self.bin = Path(toolchain_bin).resolve()

            def native_tool(*names):
                try:
                    return str(self.bin / compiler_name(*names, bin_dir=self.bin))
                except ValueError:
                    fail('%s missing from %s (pass --toolchain-bin)' % (' or '.join(names), self.bin))

            self.env = prepend_path(self.env, self.bin)
            self.cmake = native_tool('cmake.exe')
            for cc, cxx in (('gcc.exe', 'g++.exe'), ('clang.exe', 'clang++.exe')):
                if (self.bin / cc).is_file() and (self.bin / cxx).is_file():
                    self.gcc, self.gxx = native_tool(cc), native_tool(cxx)
                    break
            else:
                fail('No complete GCC or Clang compiler pair in %s (pass --toolchain-bin)' % self.bin)
            self.make = native_tool('ninja.exe')
            self.objdump = native_tool('objdump.exe', 'llvm-objdump.exe')
            self.exe_suffix = '.exe'
        else:
            try:
                self.cmake, self.gcc, self.gxx = [str(executable(tool, env=self.env)) for tool in ('cmake', 'gcc', 'g++')]
            except ValueError as error:
                fail(str(error))
            self.make = shutil.which('ninja') or shutil.which('make')
            if not self.make:
                fail('ninja or make not found on PATH')
            self.objdump = None
            self.exe_suffix = ''
        self.generator = 'Ninja' if (plat == 'windows' or shutil.which('ninja')) else 'Unix Makefiles'


def hook_tokens(ctx, **extra):
    tokens = dict(python=sys.executable, root=str(ctx.root), framework=str(FRAMEWORK),
                  channel=ctx.channel, platform=ctx.platform, version=ctx.version,
                  build_dir=str(ctx.runtime_build), work_dir=str(ctx.work))
    tokens.update(extra)
    return tokens


def run_hooks(ctx, phase, **extra):
    for command, platforms in ctx.config.hooks[phase]:
        if ctx.platform not in platforms:
            continue
        tokens = hook_tokens(ctx, **extra)
        try:
            argv = [part.format(**tokens) for part in command]
        except KeyError as error:
            fail('hooks.%s: unknown token %s' % (phase, error))
        run(argv, 'hooks.%s %s' % (phase, ' '.join(command[:2])), cwd=ctx.root, env=ctx.tc.env)


# --------------------------------------------------------------------------
# Build steps
# --------------------------------------------------------------------------
class Context:
    pass


def build_emitters(ctx):
    build = getattr(ctx, 'recompiler_build', None) or ctx.work / 'recompiler'
    run(configure_command(ctx.tc.cmake, FRAMEWORK / 'recompiler', build, native_toolchain_args(ctx.tc),
                          generator=ctx.tc.generator, config='Release', env=ctx.tc.env),
        'emitter configure', env=ctx.tc.env)
    run(build_command(ctx.tc.cmake, build, ('psxrecomp-game', 'psxrecomp-bios'), jobs=ctx.jobs),
        'emitter build', env=ctx.tc.env)
    for name in ('psxrecomp-game', 'psxrecomp-bios'):
        if not (build / (name + ctx.tc.exe_suffix)).is_file():
            fail('emitter build did not produce %s' % (build / (name + ctx.tc.exe_suffix)))
    ctx.recompiler_dir = build
    ctx.recompiler = build / ('psxrecomp-game' + ctx.tc.exe_suffix)


def ensure_openbios(ctx):
    # Configure generates the backend; fail before doing other release work.
    for name in ('openbios.bin', 'OpenBIOS.toml', 'OpenBIOS.LICENSE'):
        if not (FRAMEWORK / 'bios' / name).is_file():
            fail('OpenBIOS generation input is missing: bios/' + name)


def aot_environment(ctx):
    """Use the declared developer BIOS for resident recipes in every AOT mode."""
    env = ctx.tc.env.copy()
    if ctx.bios_input and ctx.config.aot_profile and json.loads(read_text(ctx.config.aot_profile)).get('bios_resident'):
        # This is an extractor input, never compiled-cache payload data.
        env['PSXRECOMP_BIOS_ROM'] = str(ctx.bios_input)
    return env


def prepare_sources(ctx):
    """Platform-independent source generation: game C and static AOT units."""
    config = ctx.config
    if config.regenerate:
        run([ctx.recompiler, '--config', config.game_toml], 'game C regeneration',
            cwd=ctx.root, env=ctx.tc.env)
    # The same declared hook/profile generators serve direct builds and releases.
    # Materialize them before static AOT consumes a generated profile.
    from title_project import load_title
    from title_build_data import prepare
    manifest = 'title.toml'
    for argument in config.cmake_args:
        if argument.startswith('-DPSX_TITLE_MANIFEST='):
            manifest = argument.split('=', 1)[1]
    if (ctx.root / manifest).is_file():
        prepare(load_title(ctx.root, manifest), ctx.root, ctx.runtime_build, 'ENHANCED', effects=True)
    if config.aot_mode == 'static':
        run([sys.executable, FRAMEWORK / 'tools/aot_overlay_pipeline.py', 'static',
             '--profile', config.aot_profile, '--game-toml', config.game_toml,
             '--recompiler', ctx.recompiler, '--work-dir', ctx.work / 'aot-static',
             '--gcc', ctx.tc.gcc, '--cmake', ctx.tc.cmake, '--workers', ctx.jobs, '--reuse']
            + (['--cps'] if config.aot_cps else []),
            'static AOT generation', cwd=ctx.root, env=aot_environment(ctx))
    run_hooks(ctx, 'prepare')


def cmake_cache(build):
    path = Path(build) / 'CMakeCache.txt'
    if not path.is_file():
        fail('no CMakeCache.txt in %s' % build)
    values = {}
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        match = re.match(r'^([A-Za-z0-9_.+-]+):[A-Z_]+=(.*)$', line)
        if match:
            values[match.group(1)] = match.group(2)
    return values


def cmake_bool(value):
    return str(value).upper() in ('ON', '1', 'TRUE', 'YES', 'Y')


def configured_cmake_value(build, filename, key):
    """Read the current CMake detection file, ignoring any older cache versions."""
    cache = cmake_cache(build)
    version = '.'.join(cache.get('CMAKE_CACHE_%s_VERSION' % part, '')
                       for part in ('MAJOR', 'MINOR', 'PATCH'))
    path = Path(build) / 'CMakeFiles' / version / filename
    if not path.is_file():
        fail('CMake compiler identity is missing: %s' % path)
    match = re.search(r'set\(%s "([^"]+)"\)' % re.escape(key), read_text(path))
    if not match:
        fail('CMake compiler identity is unreadable: %s' % path)
    return match.group(1)


def native_toolchain_args(toolchain):
    return cmake_compiler_args(cc=toolchain.gcc, cxx=toolchain.gxx, ninja=toolchain.make)


def wait_training_guest_frames(process, stdout_path, frames):
    """Observe the existing guest-counter BENCH completion; startup has no deadline."""
    expected = dict(first=1, last=1 + frames, frames=frames)
    pending = b''
    with Path(stdout_path).open('rb') as output:
        while True:
            position = output.tell()
            try:
                raw = output.readline()
            except OSError as error:
                if error.errno != errno.ENODATA:
                    raise
                # DrvFs can briefly report ENODATA while a native child grows
                # this log. Preserve the exact byte cursor and finite-frame
                # requirement; a read transport error does not stop the child.
                output.seek(position)
                time.sleep(0.025)
                continue
            if raw:
                pending += raw
                if not pending.endswith(b'\n'):
                    continue
                match = re.match(rb'^\[BENCH\] window=(\d+):(\d+) frames=(\d+)\b', pending)
                pending = b''
                if match:
                    observed = dict(zip(('first', 'last', 'frames'), map(int, match.groups())))
                    if observed != expected:
                        fail('PGO guest-frame completion does not match the requested workload: %s' % observed)
                    return observed
            else:
                code = process.poll()
                if code is not None:
                    fail('PGO boot exited early (exit %s), before completing %d guest frames' % (code, frames))
                time.sleep(0.025)


def train_release_pgo(ctx, generated):
    """One isolated real boot for build profiles, not a gameplay QA/gain claim."""
    attempt = ctx.pgo_attempt
    directory = runtime_hot_pgo.phase_directory(ctx.runtime_build, ctx.config.runtime_target, attempt)
    receipt = directory / 'training.json'
    private = ctx.work / ('pgo-training-' + attempt)
    if receipt.exists():
        retained = json.loads(read_text(receipt))
        if (retained['status'] != 'trained-boot-only' or
                retained['generate_receipt_sha256'] != sha256(directory / 'generate.json') or
                retained['config_sha256'] != sha256(ctx.config.game_toml) or
                retained['binary_sha256'] != generated['artifacts'][0]['sha256'] or
                runtime_hot_pgo.profiles(ctx.runtime_build, ctx.config.runtime_target,
                                         generated['commands'], attempt) != retained['profiles']):
            fail('Retained PGO training changed; preserve it and select a new attempt')
        log('Reused verified boot training; original receipt and profiles preserved')
        return retained
    if private.exists():
        fail('Preserve incomplete PGO training; select a new attempt')
    # A compatible generate receipt may survive another baseline/manual build.
    # Train the exact saved instrumented executable, never whichever binary is
    # currently in the mutable runtime output directory.
    runtime_hot_pgo.restore_artifacts(ctx.runtime_build, generated)
    private.mkdir()
    for name in ('state', 'resident-cache', 'temp', 'userdata'):
        (private / name).mkdir()
    exe = locate_executable(ctx)
    bios = exe.parent / 'bios/openbios.bin'
    if not bios.is_file() or bios.stat().st_size != OPENBIOS_SIZE:
        fail('PGO boot training needs the build-staged OpenBIOS')
    env = {key: value for key, value in ctx.tc.env.items()
           if not key.startswith(('PSX_', 'SDL_', 'GCOV_', 'LLVM_PROFILE_'))}
    env.update(SDL_AUDIODRIVER='dummy', SDL_AUDIO_DRIVER='dummy', SDL_NO_SIGNAL_HANDLERS='0',
               PSX_RUNTIME_PERF_DIAG='1',
               PSX_BENCH_WINDOW='1:%d' % (ctx.config.pgo_train_frames + 1),
               PSX_BENCH_EXIT='1',
               PSX_RESIDENT_CACHE=str(private / 'resident-cache'),
               PSX_OVERLAY_CACHE_DIR=str(exe.parent / 'cache'),
               TEMP=str(private / 'temp'), TMP=str(private / 'temp'),
               TMPDIR=str(private / 'temp'), APPDATA=str(private / 'userdata'),
               LOCALAPPDATA=str(private / 'userdata'),
               XDG_DATA_HOME=str(private / 'userdata'),
               XDG_CONFIG_HOME=str(private / 'userdata'))
    argv = [str(exe), '--game', str(ctx.config.game_toml), '--bios', str(bios),
            '--memcard-dir', str(private / 'state'), '--no-launcher',
            '--headless' if ctx.config.pgo_train_headless else '--hidden-window']
    record = dict(status='training', purpose='Build-stage boot profiles only; no gameplay QA or performance qualification',
                  binary_sha256=sha256(exe), config_sha256=sha256(ctx.config.game_toml),
                  generate_receipt_sha256=sha256(directory / 'generate.json'),
                  seconds=ctx.config.pgo_train_seconds, argv=argv, private=str(private),
                  presentation='headless-software' if ctx.config.pgo_train_headless else 'hidden-window')
    log('Build-stage PGO boot profiles: %d guest frames, %s, muted; no gameplay QA claim'
        % (ctx.config.pgo_train_frames, record['presentation']))
    process = None
    try:
        with (private / 'stdout.log').open('wb') as out, (private / 'stderr.log').open('wb') as err:
            process = subprocess.Popen(argv, cwd=exe.parent, env=env, stdin=subprocess.DEVNULL,
                                       stdout=out, stderr=err)
            started = time.monotonic()
            record['frame_completion'] = wait_training_guest_frames(
                process, private / 'stdout.log', ctx.config.pgo_train_frames)
            code = process.wait()
            record['close'] = dict(method='runtime finite guest-frame self-exit',
                                   pid=process.pid, exit_code=code)
            if code != 0:
                fail('PGO training did not close normally (exit %s)' % code)
            marker = '[BENCH] self_exit=normal frame=%d' % (ctx.config.pgo_train_frames + 1)
            if marker not in (private / 'stdout.log').read_text(encoding='utf-8', errors='replace').splitlines():
                fail('PGO runtime did not report its own finite guest-frame exit')
            record['elapsed_seconds'] = time.monotonic() - started
        runtime_hot_pgo.verify_inputs(generated)
        record['profiles'] = runtime_hot_pgo.profiles(
            ctx.runtime_build, ctx.config.runtime_target, generated['commands'], attempt)
        if sha256(exe) != record['binary_sha256'] or sha256(ctx.config.game_toml) != record['config_sha256']:
            fail('PGO training binary/configuration changed')
        record['status'] = 'trained-boot-only'
    except BaseException as error:
        record.update(status='failed', failure=str(error))
        raise
    finally:
        try:
            if process is not None and process.poll() is None:
                # A failed close request does not authorize killing healthy work.
                # Retain exact ownership so the caller can inspect or request normal quit.
                record['owned_process'] = dict(pid=process.pid, running=True)
        except BaseException as cleanup_error:
            record['cleanup_error'] = str(cleanup_error)
        finally:
            receipt.write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8', newline='\n')
    return record


def release_pgo_attempt(ctx, recipe):
    """Select compatible retained work, leaving every older attempt immutable."""
    recipes = ctx.work / 'runtime-pgo-attempts'
    recipes.mkdir(exist_ok=True)
    for path in sorted(recipes.glob('a[0-9][0-9][0-9][0-9].json')):
        saved = json.loads(read_text(path))
        attempt = saved.pop('attempt')
        if saved != recipe:
            continue
        directory = runtime_hot_pgo.phase_directory(ctx.runtime_build, ctx.config.runtime_target, attempt)
        try:
            for phase in ('baseline', 'generate', 'use'):
                receipt = directory / (phase + '.json')
                if receipt.is_file():
                    record = json.loads(read_text(receipt))
                    if record['status'] != 'built':
                        raise RuntimeError('incomplete phase receipt')
                    runtime_hot_pgo.verify_inputs(record)
                    runtime_hot_pgo.verify_artifacts(record)
                elif (directory / 'artifacts' / phase).exists():
                    raise RuntimeError('incomplete retained artifacts')
            training = directory / 'training.json'
            if training.is_file():
                record = json.loads(read_text(training))
                generated = json.loads(read_text(directory / 'generate.json'))
                if (record['status'] != 'trained-boot-only' or
                        runtime_hot_pgo.profiles(ctx.runtime_build, ctx.config.runtime_target,
                                                 generated['commands'], attempt) != record['profiles']):
                    raise RuntimeError('incompatible retained training')
            elif (ctx.work / ('pgo-training-' + attempt)).exists() or (directory / 'data').exists():
                raise RuntimeError('interrupted training retained')
        except (OSError, ValueError, KeyError, RuntimeError) as error:
            log('Preserving PGO %s; starting another attempt: %s' % (attempt, error))
            continue
        ctx.pgo_attempt = attempt
        return path
    for index in range(1, 10000):
        attempt = 'a%04d' % index
        path = recipes / (attempt + '.json')
        directory = runtime_hot_pgo.phase_directory(ctx.runtime_build, ctx.config.runtime_target, attempt)
        if path.exists() or directory.exists() or (ctx.work / ('pgo-training-' + attempt)).exists():
            continue
        with path.open('x', encoding='utf-8', newline='\n') as stream:
            json.dump(dict(recipe, attempt=attempt), stream, indent=2)
            stream.write('\n')
        ctx.pgo_attempt = attempt
        return path
    fail('No unused PGO attempt namespace remains; preserve the retained history')


def build_selective_pgo(ctx, args, cache):
    """Delegate strict three-TU phases to the qualified shared workflow."""
    marker = ctx.runtime_build / ('psxrecomp_exe_name-%s.txt' % ctx.config.runtime_target)
    basename = read_text(marker).strip() if marker.is_file() else ctx.config.runtime_target
    binary = basename + ctx.tc.exe_suffix
    controlled = runtime_hot_pgo.CONTROLLED
    configure_args = [arg for arg in args if not any(
        re.match(r'-[DU]' + re.escape(key) + r'(?::|=|$)', arg) for key in controlled)]
    for key in ('CMAKE_C_COMPILER', 'CMAKE_CXX_COMPILER', 'CMAKE_MAKE_PROGRAM'):
        configure_args.append('-D%s=%s' % (key, cache[key]))
    recipe = dict(source=str(ctx.root), build=str(ctx.runtime_build), framework=str(FRAMEWORK),
                  cmake=cache['CMAKE_COMMAND'], target=ctx.config.runtime_target, binary=binary,
                  companions=[basename + '.execution.json'],
                  configure_args=['-G', cache['CMAKE_GENERATOR']] + configure_args)
    commands = json.loads(read_text(ctx.runtime_build / 'compile_commands.json'))
    normalized = [re.sub(r'(?:"-fprofile-[^"]+"|-fprofile-\S+|-Werror=(?:missing-profile|coverage-mismatch))', '', row['command'])
                  for row in commands]
    recipe['source_binding'] = dict(source=ctx.prov['source_commit'], framework=ctx.prov['framework_commit'],
        ui=ctx.prov['recomp_ui_commit'], release_config=sha256(ctx.config.path),
        game_config=sha256(ctx.config.game_toml),
        compile_commands=hashlib.sha256(json.dumps([' '.join(row.split()) for row in normalized]).encode()).hexdigest())
    recipe_path = release_pgo_attempt(ctx, recipe)
    directory = runtime_hot_pgo.phase_directory(ctx.runtime_build, ctx.config.runtime_target, ctx.pgo_attempt)
    for phase in ('baseline', 'generate'):
        run([sys.executable, TOOLS / 'runtime_hot_pgo.py', phase, '--config', recipe_path,
             '--jobs', ctx.jobs], 'selective PGO ' + phase, cwd=ctx.root, env=ctx.tc.env)
    generated = json.loads(read_text(directory / 'generate.json'))
    training = train_release_pgo(ctx, generated)
    run([sys.executable, TOOLS / 'runtime_hot_pgo.py', 'use', '--config', recipe_path,
         '--jobs', ctx.jobs], 'strict selective PGO use', cwd=ctx.root, env=ctx.tc.env)
    used = json.loads(read_text(directory / 'use.json'))
    if used['status'] != 'built' or used['profiles'] != training['profiles']:
        fail('Strict PGO use did not retain the actual boot training profiles')
    ctx.runtime_pgo = dict(status='selective-use', training_scope='boot-only; not gameplay QA or a per-title gain claim',
                           attempt=ctx.pgo_attempt,
                           frame_completion=training['frame_completion'],
                           selected_sources=used['selected_sources'], profiles=used['profiles'],
                           receipts={phase: sha256(directory / (phase + '.json'))
                                     for phase in ('baseline', 'generate', 'training', 'use')})
    # The player manifest needs identities, not private build paths or gcda blobs.
    ctx.runtime_pgo['profiles'] = {name: {key: row[key] for key in ('sha256', 'bytes')}
                                   for name, row in used['profiles'].items()}


def check_diagnostic_rings(ctx, cache):
    """The recipe's preserved-ring declaration must match what the runtime
    compiled. Engines from before the ring policy do not record it (they
    compiled the rings into every build); that is logged, not guessed."""
    built = cache.get('PSX_DIAGNOSTIC_RINGS')
    if built is None:
        log('Runtime predates the diagnostic-ring policy; ring state not recorded by its build')
        return None
    built = cmake_bool(built)
    if built != ctx.config.preserve_diagnostic_rings:
        if ctx.config.preserve_diagnostic_rings:
            fail('the recipe preserves diagnostic rings but the runtime compiled them out; '
                 'set build.release_diag_rings = true in title.toml')
        fail('the runtime compiled diagnostic rings into a player build the recipe does not '
             'declare; remove build.release_diag_rings or set preserve_diagnostic_rings')
    return built


def expected_debug_tools(config, runtime_pgo, rings):
    # runtime_hot_pgo explicitly disables developer tools in every phase.
    # A title can still keep its independent player diagnostic rings.
    if runtime_pgo.get('status') == 'selective-use':
        if not config.selective_pgo:
            fail('selective PGO was not enabled by the release recipe')
        if config.preserve_diagnostic_rings and rings is not True:
            fail('selective PGO player build lacks the declared diagnostic rings')
        return False
    return config.preserve_diagnostic_rings


def configure_and_build(ctx):
    owned = {
        'CMAKE_BUILD_TYPE': 'Release',
        'PSX_SPEEDRUN': 'ON' if ctx.config.speedrun else 'OFF',
        'PSX_BUILD_MODE': 'release',
        'PSX_EXECUTION_PROFILE': 'ENHANCED',
        'PSX_DEBUG_TOOLS': 'ON' if ctx.config.preserve_diagnostic_rings else 'OFF',
        'PSX_NATIVE_KERNEL': 'OFF',
        'PSX_RELEASE_CHANNEL': ctx.channel,
        'PSXRECOMP_BIOS_STEMS': 'OpenBIOS;SCPH1001',
        'PSX_GAME_VERSION': ctx.version,
        'PSX_SOURCE_COMMIT': ctx.prov['source_commit'],
        # The framework running this script is the framework that gets built.
        'PSXRECOMP_ROOT': FRAMEWORK.as_posix(),
        'PSXRECOMP_BIOS_EMITTER_BUILD_DIR': ctx.recompiler_dir.as_posix(),
        'PSX_RUNTIME_IPO': 'OFF', 'PSX_PGO': '',
        'CMAKE_EXPORT_COMPILE_COMMANDS': 'ON',
    }
    # CMake 3.28 treats a defined empty project include as a directory, not
    # as no hook. Remove any previous generate/use hook from the baseline.
    args = (['-D%s=%s' % kv for kv in owned.items()] +
            ['-UCMAKE_PROJECT_INCLUDE'] + native_toolchain_args(ctx.tc))
    if ctx.platform == 'windows':
        owned['ZLIB_USE_STATIC_LIBS'] = 'ON'
        args += ['-DZLIB_USE_STATIC_LIBS=ON', '-UZLIB_LIBRARY',
                 '-UZLIB_LIBRARY_RELEASE', '-UZLIB_LIBRARY_DEBUG']
    args += ctx.config.cmake_args + ctx.config.platform_cmake_args[ctx.platform]
    if ctx.bios_input:
        args.append('-DPSXRECOMP_BIOS_SCPH1001_IMAGE=' + ctx.bios_input.as_posix())
    if ctx.platform == 'linux':
        # The interpreter running this script; WSL otherwise finds the Windows
        # pyenv shim first (beads-eio.3.299). --build-id=none keeps the ELF a
        # function of its sources.
        args += ['-DPSX_PYTHON=%s' % sys.executable,
                 '-DCMAKE_EXE_LINKER_FLAGS=-Wl,--build-id=none',
                 '-DCMAKE_C_COMPILER_LAUNCHER=', '-DCMAKE_CXX_COMPILER_LAUNCHER=']
    run(configure_command(ctx.tc.cmake, ctx.root, ctx.runtime_build, args,
                          generator=ctx.tc.generator, config='Release', env=ctx.tc.env),
        'runtime configure', env=ctx.tc.env)
    cache = cmake_cache(ctx.runtime_build)
    if 'CMAKE_PROJECT_INCLUDE' in cache:
        fail('baseline CMAKE_PROJECT_INCLUDE must be unset (the title CMake overrode it?)')
    expected = dict(owned, PSX_PUBLIC_RELEASE='ON' if ctx.channel == 'public' else 'OFF')
    for arg in ctx.config.cmake_args + ctx.config.platform_cmake_args[ctx.platform]:
        match = re.match(r'^-D([A-Za-z0-9_]+)(?::[A-Z]+)?=(.*)$', arg)
        if match:
            expected.setdefault(match.group(1), match.group(2))
    for key, want in expected.items():
        got = cache.get(key)
        if key == 'PSXRECOMP_ROOT':
            same = got is not None and Path(got).resolve() == FRAMEWORK
        else:
            same = (got == want or
                    (want.upper() in ('ON', 'OFF') and got is not None and
                     cmake_bool(got) == cmake_bool(want)))
        if not same:
            fail('configured %s=%r but CMakeCache.txt has %r (the title CMake overrode it?)'
                 % (key, want, got))
    check_launcher(ctx, cache)
    check_diagnostic_rings(ctx, cache)
    if not ctx.config.selective_pgo:
        ctx.runtime_pgo = dict(status='disabled-explicit', requested=False)
    elif (cache.get('CMAKE_GENERATOR') == 'Ninja' and
          configured_cmake_value(ctx.runtime_build, 'CMakeCCompiler.cmake', 'CMAKE_C_COMPILER_ID') == 'GNU' and
          configured_cmake_value(ctx.runtime_build, 'CMakeCXXCompiler.cmake', 'CMAKE_CXX_COMPILER_ID') == 'GNU' and
          not cmake_bool(configured_cmake_value(ctx.runtime_build, 'CMakeSystem.cmake', 'CMAKE_CROSSCOMPILING'))):
        build_selective_pgo(ctx, args, cache)
    else:
        ctx.runtime_pgo = dict(status='portable-unprofiled', requested=True,
                               reason='Selective PGO requires native GNU C/C++ and Ninja')
        log('Selective PGO unavailable for this toolchain; building the portable unprofiled runtime')
    if ctx.runtime_pgo['status'] != 'selective-use':
        run(build_command(ctx.tc.cmake, ctx.runtime_build, ctx.config.runtime_target, jobs=ctx.jobs), 'runtime build', env=ctx.tc.env)
    ctx.cache = cmake_cache(ctx.runtime_build)
    rings = check_diagnostic_rings(ctx, ctx.cache)
    if cmake_bool(ctx.cache['PSX_DEBUG_TOOLS']) != expected_debug_tools(ctx.config, ctx.runtime_pgo, rings):
        fail('final developer tools setting does not match the release build policy')


def check_launcher(ctx, cache):
    """A PSX_RECOMP_UI=OFF build ships nothing of recomp-ui."""
    if cmake_bool(cache.get('PSX_RECOMP_UI', 'ON')):
        if ctx.config.external_launcher:
            fail('PSX_RECOMP_UI=ON: this title declares an external launcher')
        return
    if cache.get('RECOMP_UI_ROOT'):
        fail('PSX_RECOMP_UI=OFF, but RECOMP_UI_ROOT=%s compiles recomp-ui sources in; '
             'configure without it' % cache['RECOMP_UI_ROOT'])
    ctx.config.external_launcher = True
    ctx.config.launcher_boxart = ctx.config.generated_boxart = None
    ctx.prov['recomp_ui_commit'] = None


def locate_executable(ctx):
    marker = ctx.runtime_build / ('psxrecomp_exe_name-%s.txt' % ctx.config.runtime_target)
    candidates = []
    if marker.is_file():
        candidates.append(read_text(marker).strip())
    candidates.append(ctx.config.runtime_target)
    for name in candidates:
        for directory in (ctx.runtime_build, ctx.runtime_build / 'Release'):
            path = directory / (name + ctx.tc.exe_suffix)
            if path.is_file():
                return path
    fail('built executable not found under %s (marker %s)' % (ctx.runtime_build, marker))


def linked_bios_backends(ctx):
    registry = ctx.runtime_build / 'psx_bios_registry.c'
    if not registry.is_file():
        fail('build has no compiled BIOS registry: %s' % registry)
    linked = re.findall(r'^\s*&([A-Za-z_][A-Za-z0-9_]*)_psx_bios_backend,',
                        read_text(registry), re.MULTILINE)
    declared = [stem for stem in ctx.cache.get('PSXRECOMP_BIOS_STEMS', '').split(';') if stem]
    if not declared or linked != declared:
        fail('compiled BIOS backends %r do not match declared backends %r; provide the developer images and rebuild in release mode' % (linked, declared))
    game = read_declaration(ctx.config.game_toml)
    if not game.get('runtime', {}).get('openbios', True) and not any(s != 'OpenBIOS' for s in linked):
        fail('retail-required title has no compiled retail BIOS backend')
    return linked


def check_build_outputs(ctx):
    ctx.bios_backends = linked_bios_backends(ctx)
    exe = locate_executable(ctx)
    ctx.built_exe = exe
    ctx.exe_dir = exe.parent
    stamp = ctx.exe_dir / 'psx_game_version.txt'
    if not stamp.is_file():
        fail('missing %s (rebuild with a current runtime.cmake)' % stamp)
    built = read_text(stamp).strip()
    if built != ctx.version:
        fail('binary version stamp %r != %s %r' % (built, ctx.config.version_file.name, ctx.version))
    if ctx.config.binary_identity:
        token = ctx.config.binary_identity.format(
            version=ctx.version, commit=ctx.prov['source_commit'],
            commit12=ctx.prov['source_commit'][:12])
        data = exe.read_bytes()
        if token.encode('utf-8') not in data:
            fail('executable lacks build identity %r: stale binary or wrong source commit' % token)
        log('build identity present: %s' % token)
    if ctx.config.aot_mode == 'static':
        ctx.static_audit = check_static_audit(ctx)
    run_hooks(ctx, 'post_build', exe=str(exe))


def check_static_audit(ctx):
    """The linked static AOT units are exactly the audited original-disc output."""
    config = ctx.config
    profile = json.loads(read_text(config.aot_profile))
    output = profile.get('static_output')
    if not output:
        fail('%s: AOT mode "static" needs a profile static_output' % config.aot_profile)
    out_dir = (config.game_toml.parent / output).parent
    receipt_path = out_dir / 'AOT_STATIC_AUDIT.json'
    if not receipt_path.is_file():
        fail('missing %s; the static AOT step did not publish' % receipt_path)
    audit = json.loads(read_text(receipt_path))
    if not audit.get('all_pairs_valid') or not audit.get('all_guards_match_known_input_bytes'):
        fail('original-disc static AOT audit failed (%s)' % receipt_path)
    expected = profile.get('expected_records')
    if expected is not None and audit.get('recipe_count') != expected:
        fail('static AOT recipe_count %s != profile expected_records %s'
             % (audit.get('recipe_count'), expected))
    inputs = audit.get('generation_inputs', {})
    if inputs.get('game_toml_sha256') != sha256(config.game_toml):
        fail('%s changed since static AOT generation' % config.game_toml.name)
    if inputs.get('profile_sha256') != sha256(config.aot_profile):
        fail('AOT profile changed since static AOT generation')
    files = audit.get('files') or {}
    if not files:
        fail('static AOT receipt lists no files')
    for name, digest in files.items():
        if sha256(out_dir / name) != digest:
            fail('static AOT unit %s differs from its audit receipt' % name)
    ninja = ctx.runtime_build / 'build.ninja'
    if ninja.is_file():
        exe = ctx.built_exe.name
        links = [line for line in read_text(ninja).splitlines()
                 if line.startswith('build ') and 'EXECUTABLE_LINKER' in line and exe in line.split(':')[0]]
        if not links:
            fail('no link rule for %s in build.ninja' % exe)
        for name in files:
            if name.endswith('.c') and not any(name in line for line in links):
                fail('static AOT unit %s is not linked into %s' % (name, exe))
    log('static AOT receipt verified: %d recipes, %d files' % (audit.get('recipe_count', 0), len(files)))
    return dict(recipe_count=audit.get('recipe_count'),
                published_variants=audit.get('published_variants'),
                full_static_coverage_proven=audit.get('full_static_coverage_proven'),
                profile_sha256=audit.get('profile_sha256'),
                generation_inputs_sha256=audit.get('generation_inputs_sha256'))


# --------------------------------------------------------------------------
# Staging
# --------------------------------------------------------------------------
def copy(src, dst):
    dst = Path(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src, dst)


def build_release_cache(ctx):
    """Compile all shipping overlay code before a retained release is ready."""
    if ctx.config.aot_mode != 'cache':
        return {}
    output = ctx.work / 'compiled-cache'
    output.mkdir(parents=True, exist_ok=True)
    copy(ctx.config.player_game_toml, output / 'game.toml')
    run([sys.executable, TOOLS / 'aot_overlay_pipeline.py', 'release',
         '--profile', ctx.config.aot_profile, '--game-toml', ctx.config.game_toml,
         '--runtime-config', output / 'game.toml', '--runtime-build-dir', ctx.runtime_build,
         '--runtime-target', ctx.config.runtime_target, '--recompiler', ctx.recompiler,
         '--work-dir', ctx.work / 'aot-cache', '--stage', output, '--gcc', ctx.tc.gcc,
         '--workers', ctx.jobs] + (['--cps'] if ctx.config.aot_cps else []),
        'original-disc compiled release cache', cwd=ctx.root, env=aot_environment(ctx))
    if not (output / 'AOT_CACHE_AUDIT.json').is_file():
        fail('release build produced no AOT_CACHE_AUDIT.json')
    return {path.relative_to(output).as_posix(): sha256(path)
            for path in sorted(output.rglob('*')) if path.is_file()}


def check_release_cache(ctx, hashes):
    output = ctx.work / 'compiled-cache'
    if ctx.config.aot_mode == 'cache' and not hashes:
        fail('retained release lacks its compiled overlay cache; build before packaging')
    actual = {path.relative_to(output).as_posix(): sha256(path)
              for path in sorted(output.rglob('*')) if path.is_file()} if output.is_dir() else {}
    if actual != hashes:
        fail('compiled release cache changed since its retained build')
    return output


def retained_packaging_metadata(root, recipe_path, saved, wanted):
    """Keep compiled identity exact when only reviewed packaging data advanced.

    This does not rewrite a build receipt or label an old executable as newly
    compiled. Both source/config identities are recorded in the release.
    """
    try:
        if set(saved) != set(wanted) or any(saved[k] != wanted[k]
                for k in wanted if k not in ('source', 'config')):
            return None
        before, after = saved['source'], wanted['source']
        if not all(re.fullmatch(r'[0-9a-f]{40}', v) for v in (before, after)):
            return None
        relative = Path(recipe_path).resolve().relative_to(Path(root).resolve()).as_posix()
        if not relative.startswith('packaging/'):
            return None
        default = git(root, 'symbolic-ref', '--short', 'refs/remotes/origin/HEAD')
        if not default.startswith('origin/'):
            return None
        git(root, 'merge-base', '--is-ancestor', before, after)
        git(root, 'merge-base', '--is-ancestor', after, default)
        changed = git(root, 'diff', '--name-only', '--no-renames', before, after).splitlines()
        allowed = {relative, 'packaging/release/asset-notices.json',
                   'packaging/release/ARTWORK-NOTICES.txt'}
        if not changed or not set(changed) <= allowed:
            return None
        def recipe(commit):
            return subprocess.check_output([git_executable(), '-C', str(root),
                'show', commit + ':' + relative], stderr=subprocess.DEVNULL)
        old_raw, new_raw = recipe(before), recipe(after)
        if (hashlib.sha256(old_raw).hexdigest() != saved['config'] or
                hashlib.sha256(new_raw).hexdigest() != wanted['config']):
            return None
        old, new = tomllib.loads(old_raw.decode('utf-8')), tomllib.loads(new_raw.decode('utf-8'))
        if old != new:
            old_flag = old.get('diagnostics', {}).pop('allow_hd_textures', None)
            new_flag = new.get('diagnostics', {}).pop('allow_hd_textures', None)
            if old_flag is not None or new_flag is not True or old != new:
                return None
        return dict(source_commit=after, config_sha256=wanted['config'],
                    compiled_source_commit=before, compiled_config_sha256=saved['config'],
                    changed_paths=changed)
    except (KeyError, ValueError, TypeError, PackagingError, subprocess.CalledProcessError):
        return None


LINUX_START_HERE = Path(__file__).resolve().parent / 'release/templates/START_HERE-linux.txt'


def linux_guide_problem(text):
    """Why a START_HERE text cannot be the guide of a Linux AppImage, or None."""
    if re.search(r'\.exe\b|\bWindows\b', text, re.IGNORECASE):
        return 'the Linux package guide gives Windows instructions'
    if 'AppImage' not in text:
        return 'the Linux package guide does not say how to run the AppImage'
    return None


def platform_start_here(ctx):
    """START_HERE.txt for the package being staged. A Linux package uses the
    title's [linux] start_here, or else the engine's AppImage guide; it never
    reuses the Windows guide."""
    config = ctx.config
    if ctx.platform != 'linux':
        return stamp_start_here(read_text(config.start_here), ctx.version, config.start_here)
    if not config.linux:
        fail('%s has no [linux] table (AppRun, desktop file, icon, payload_dir)' % config.path)
    source = config.linux['start_here']
    if source:
        text = stamp_start_here(read_text(source), ctx.version, source)
    else:
        source = LINUX_START_HERE
        text = render_template(source, dict(
            APP_NAME=config.display_name, VERSION=ctx.version,
            ARTIFACT=artifact_name(config, ctx.version, ctx.channel, 'linux'),
            DATA_NAME=config.name, ENV_PREFIX=config.linux['env_prefix']))
    problem = linux_guide_problem(text)
    if problem:
        fail('%s: %s' % (source, problem))
    return text


def stamp_start_here(text, version, source):
    if '@VERSION@' in text:
        return text.replace('@VERSION@', version)
    # Retained releases may already have an exact, current version in their
    # first-line title. Accept that header, without requiring a source edit and
    # a new build receipt just to exchange it for a placeholder.
    header = text.splitlines()[0] if text.splitlines() else ''
    if re.search(r'(?<![\w.-])' + re.escape(version) + r'(?![\w.-])', header):
        return text
    fail('%s must contain @VERSION@ or an exact current version (%s) in its header'
         % (source, version))


def stage_payload(ctx):
    config, stage, exe_dir = ctx.config, ctx.stage, ctx.exe_dir
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)
    exe_name = (config.exe_name or ctx.built_exe.stem) + ctx.tc.exe_suffix
    ctx.exe_name = exe_name
    copy(ctx.built_exe, stage / exe_name)
    if ctx.platform == 'linux':
        os.chmod(stage / exe_name, 0o755)
    copy(ctx.exe_dir / 'psx_game_version.txt', stage / 'psx_game_version.txt')

    if not config.external_launcher:
        for tree in ('assets/fonts', 'assets/img'):
            if not (exe_dir / tree).is_dir():
                fail('%s missing: the recomp-ui launcher assets were not staged by the build'
                     % (exe_dir / tree))
    if (exe_dir / 'assets').is_dir():
        # A reused build folder can hold what an earlier recomp-ui build staged.
        stale = {'fonts', 'img', 'theme_game.ini'} if config.external_launcher else set()
        shutil.copytree(exe_dir / 'assets', stage / 'assets', ignore=lambda folder, names:
                        stale if Path(folder) == exe_dir / 'assets' else set())
    if config.generated_boxart is not None:
        config.launcher_boxart = ctx.runtime_build / config.generated_boxart
        if not config.launcher_boxart.is_file():
            fail('missing generated launcher boxart: %s' % config.launcher_boxart)
    if config.launcher_boxart is not None:
        staged = stage / 'assets/img/boxart.tga'
        if not staged.is_file() or sha256(staged) != sha256(config.launcher_boxart):
            fail('staged launcher boxart does not match %s' % config.launcher_boxart)

    bios, notice = exe_dir / 'bios/openbios.bin', exe_dir / 'bios/OpenBIOS.LICENSE'
    if not bios.is_file() or bios.stat().st_size != OPENBIOS_SIZE or not notice.is_file():
        fail('the build did not stage OpenBIOS (%d bytes) and its MIT notice' % OPENBIOS_SIZE)
    copy(bios, stage / 'bios/openbios.bin')
    copy(notice, stage / 'bios/OpenBIOS.LICENSE')

    copy(config.player_game_toml, stage / 'game.toml')
    options = config.root / 'game_options.toml'
    if config.ship_game_options and options.is_file():
        copy(options, stage / 'game_options.toml')
    game = read_declaration(stage / 'game.toml')
    ctx.game_id = game.get('game', {}).get('id')
    if not ctx.game_id:
        fail('[game] id missing from %s' % config.player_game_toml)

    # Mod catalog: the build's own catalog list is the invariant.
    run([sys.executable, TOOLS / 'release_stage.py', 'stage-mods', '--build-path', exe_dir,
         '--stage', stage, '--runtime-target', config.runtime_target], 'mod catalog staging')
    # Loading/pacing packages never belong in any player release channel.
    for package_id in PUBLIC_FORBIDDEN_MODS:
        package = stage / 'mods/bundled' / package_id
        if package.is_dir():
            shutil.rmtree(package)
    if ctx.channel == 'public':
        run([sys.executable, TOOLS / 'mod_channel_filter.py', stage / 'mods/bundled'],
            'developer-channel pruning')
    ctx.mod_packages = staged_mod_ids(stage)
    if not ctx.mod_packages:
        fail('staged mod catalog is empty')
    check_public_mod_packages(stage, ctx.mod_packages)
    check_diagnostics(ctx, stage)

    for rel in config.build_files:
        if not (exe_dir / rel).is_file():
            fail('build file %s missing beside the executable' % rel)
        copy(exe_dir / rel, stage / rel)
    for rel in config.build_trees:
        source = exe_dir / rel
        if not source.is_dir():
            fail('build directory %s missing beside the executable' % rel)
        shutil.copytree(source, stage / rel)
    if config.diagnostics and config.diagnostics['replay_helper'] and not config.speedrun:
        helper = exe_dir / 'replay-diagnostics.py'
        if not helper.is_file():
            fail('diagnostics replay helper missing beside the executable (%s)' % helper)
        copy(helper, stage / 'replay-diagnostics.py')

    if config.aot_mode == 'cache':
        compiled = check_release_cache(ctx, ctx.compiled_cache_hashes)
        ctx.built_libraries = {}
        for relative in ctx.compiled_cache_hashes:
            copy(compiled / relative, stage / relative)
            if Path(relative).suffix.lower() in ('.dll', '.so'):
                ctx.built_libraries[Path(relative).as_posix()] = ctx.compiled_cache_hashes[relative]
    elif config.aot_mode == 'audited-cache':
        stage_audited_cache(ctx)
        strip_staged_cache(ctx)
    if config.ship_toolchain:
        command = [sys.executable, TOOLS / 'release_stage.py', 'stage-toolchain', '--stage', stage,
                   '--recomp-dir', ctx.recompiler_dir, '--recomp-tools', TOOLS,
                   '--recomp-include', FRAMEWORK / 'runtime/include',
                   '--dl-cache', ctx.dl_cache, '--platform', TOOLCHAIN_PLATFORM[ctx.platform]]
        if ctx.platform == 'windows':
            command += ['--mingw-bin', ctx.tc.bin]
        run(command, 'overlay toolchain staging', env=ctx.tc.env)
        if config.aot_mode == 'audited-cache':
            strip_regional_toolchain(ctx)

    licenses = stage / 'licenses'
    licenses.mkdir(exist_ok=True)
    for notice_file in sorted((FRAMEWORK / 'runtime/licenses').iterdir()):
        if notice_file.is_file():
            copy(notice_file, licenses / notice_file.name)
    if config.compression:
        copy(FRAMEWORK / 'external/shared-cores/recomp-compression-core/LICENSE',
             licenses / 'recomp-compression-core-LICENSE')
    copy(FRAMEWORK / 'LICENSE', licenses / 'psxrecomp-LICENSE')
    copy(FRAMEWORK / 'PERMISSIONS.md', licenses / 'psxrecomp-PERMISSIONS.md')
    if (FRAMEWORK / 'THIRD_PARTY_ATTRIBUTION.md').is_file():
        copy(FRAMEWORK / 'THIRD_PARTY_ATTRIBUTION.md', licenses / 'psxrecomp-THIRD_PARTY_ATTRIBUTION.md')
    if not config.external_launcher:
        ui_root = Path(ctx.cache.get('RECOMP_UI_ROOT') or (config.root / 'recomp-ui'))
        if not (ui_root / 'LICENSE').is_file():
            fail('recomp-ui LICENSE not found under %s' % ui_root)
        copy(ui_root / 'LICENSE', licenses / 'recomp-ui-LICENSE')
        for sub in ('fonts', 'img'):
            notice_md = ui_root / 'assets/common' / sub / 'NOTICE.md'
            if notice_md.is_file():
                copy(notice_md, stage / 'assets' / sub / 'NOTICE.md')

    for source, rel in config.files:
        if config.speedrun and str(rel).replace('\\', '/') in ('README.md', 'docs/DIAGNOSTICS.md', 'RELEASE_NOTES.md'):
            continue
        copy(source, stage / rel)
    start_here = platform_start_here(ctx)
    if config.speedrun:
        guide = ctx.root / 'packaging/SPEEDRUN.md'
        text = stamp_start_here(read_text(guide), ctx.version, guide)
        start_here = text if ctx.platform == 'windows' else start_here + '\n' + text
        (stage / 'SPEEDRUN.md').write_text(text, encoding='utf-8')
    (stage / 'START_HERE.txt').write_text(start_here, encoding='utf-8', newline='\n')
    run_hooks(ctx, 'post_stage', stage=str(stage))


def stage_audited_cache(ctx):
    """Reuse only the original-disc artifacts named by an exact audit receipt."""
    import aot_overlay_pipeline as pipeline
    receipt = json.loads(read_text(ctx.aot_attempt / 'audit.json'))
    if (receipt.get('game_id') != ctx.game_id or not receipt.get('all_pairs_valid') or
            not receipt.get('all_guards_match_known_input_bytes')):
        fail('native cache audit failed or belongs to another game/region')
    from release_stage import _flavor_from_build
    flavor = _flavor_from_build(str(ctx.runtime_build), ctx.config.runtime_target)
    if receipt.get('flavor', 0) != flavor:
        fail('native cache flavor differs from the actual runtime build')
    tag = pipeline.compiler.cache_tag(str(FRAMEWORK / 'runtime/include'),
        str(ctx.recompiler), str(ctx.config.player_game_toml), flavor)
    if receipt.get('cache_tag') != tag:
        fail('native cache configuration differs from the packaged config')
    cache = ctx.aot_cache or ctx.aot_attempt / 'cache'
    pipeline.stage(cache, ctx.stage, receipt)
    namespace = (ctx.stage / 'cache' / ctx.game_id / 'gcc' /
                 pipeline.compiler.cache_arch_abi() / receipt['cache_tag'])
    ctx.native_modules = [namespace / pair['dll'] for pair in receipt['pairs']]
def strip_staged_cache(ctx):
    if ctx.platform == 'windows':
        stripper = next((Path(ctx.tc.bin) / name for name in ('llvm-strip.exe', 'strip.exe')
                         if (Path(ctx.tc.bin) / name).is_file()), None)
    else:
        stripper = shutil.which('strip')
    if not stripper or not Path(stripper).is_file():
        fail('native strip tool missing for audited cache staging')
    staged_hashes = {}
    ctx.built_libraries = {}
    for module in sorted(ctx.native_modules):
        run([stripper, '--strip-debug', module], 'strip staged native cache')
        staged_hashes[module.name] = sha256(module)
        ctx.built_libraries[module.relative_to(ctx.stage).as_posix()] = staged_hashes[module.name]
    receipt = json.loads(read_text(ctx.stage / 'AOT_CACHE_AUDIT.json'))
    receipt['staged_dll_sha256_after_debug_strip'] = staged_hashes
    (ctx.stage / 'AOT_CACHE_AUDIT.json').write_text(json.dumps(receipt, indent=2) + '\n', encoding='utf-8')


def strip_regional_toolchain(ctx):
    """Keep reused developer emitters relocatable without changing source inputs."""
    toolchain = ctx.stage / 'overlay_toolchain'
    if ctx.platform == 'windows':
        stripper = next((Path(ctx.tc.bin) / name for name in ('llvm-strip.exe', 'strip.exe')
                         if (Path(ctx.tc.bin) / name).is_file()), None)
        if not stripper:
            fail('native strip tool missing for regional emitter staging')
        for name in ('psxrecomp-game.exe', 'psxrecomp-bios.exe'):
            run([stripper, '--strip-debug', toolchain / name], 'strip staged emitter')
        compiler_root = Path(ctx.tc.bin).parent
        llvm_notice = compiler_root / 'LICENSE.TXT'
        if llvm_notice.is_file():
            copy(llvm_notice, ctx.stage / 'licenses/LLVM-LICENSE.txt')
        for source in (compiler_root / 'x86_64-w64-mingw32/share/mingw32').glob('COPYING*'):
            copy(source, ctx.stage / 'licenses' / source.name)
        for relative in ('deps/share/licenses/SDL3/LICENSE.txt', 'share/licenses/SDL3/LICENSE.txt'):
            notice = compiler_root / relative
            if notice.is_file():
                copy(notice, ctx.stage / 'licenses/SDL3-LICENSE.txt')
                break
        for relative in ('deps/include/zlib.h', 'include/zlib.h'):
            header = compiler_root / relative
            if header.is_file():
                text = read_text(header)
                if '*/' in text:
                    notice = ctx.stage / 'licenses/zlib-NOTICE.txt'
                    notice.parent.mkdir(parents=True, exist_ok=True)
                    notice.write_text(text[:text.index('*/') + 2] + '\n', encoding='utf-8')
                break
    for relative, old, new in (
            ('compile_overlays.py', 'C:/Users/...', '<Windows user path>'),
            ('include/audio_trace.h', 'F:/Projects/_audio_round2/ROUND2_PLAN.md',
             'the shared audio measurement design')):
        path = toolchain / relative
        if path.is_file():
            path.write_text(read_text(path).replace(old, new), encoding='utf-8', newline='\n')


def package_existing(args):
    """Stage a previously built region without recompiling other regional products."""
    plat = args.platform or host_platform()
    if plat != host_platform():
        fail('package-existing runs on the target platform host')
    ctx = make_context(args, plat)
    ctx.runtime_build = Path(args.build_dir).resolve()
    ctx.cache = cmake_cache(ctx.runtime_build)
    if cmake_bool(ctx.cache.get('PSX_DEBUG_TOOLS', 'ON')) != ctx.config.preserve_diagnostic_rings:
        fail('debug-tools build does not match the recipe preserved-ring declaration')
    check_diagnostic_rings(ctx, ctx.cache)
    if (ctx.config.preserve_diagnostic_rings and
            ctx.cache.get('PSX_RELEASE_CHANNEL') != ctx.channel):
        fail('preserved diagnostic rings require a build from the matching release channel')
    if ctx.cache.get('CMAKE_BUILD_TYPE') != 'Release':
        fail('package-existing requires an audited Release build')
    if ctx.cache.get('PSX_BUILD_MODE') != 'release':
        fail('package-existing requires PSX_BUILD_MODE=release; quick and QA trees cannot ship')
    if ctx.config.aot_mode != 'audited-cache':
        fail('package-existing requires [aot] mode = "audited-cache"')
    if ctx.cache.get('PSX_EXECUTION_PROFILE') != 'ENHANCED':
        fail('package-existing requires the host-native ENHANCED build profile')
    # The bound execution contract below identifies the built provider.
    # Legacy stable builds can retain an unused old cache flag.
    for key, value in ctx.cache.items():
        if key.endswith('GEOMETRY_VALIDATE') and cmake_bool(value):
            fail('cannot package a private geometry-validation build')
    ctx.prov = provenance(ctx.root, recomp_ui_root(ctx))
    check_launcher(ctx, ctx.cache)
    if ctx.prov['source_dirty'] and not args.allow_dirty:
        fail('tracked release source changes; commit them before packaging')
    ctx.tc = Toolchain(plat, args.toolchain_bin)
    ctx.recompiler = Path(args.recompiler).resolve()
    if not ctx.recompiler.is_file():
        fail('audited emitter not found: %s' % ctx.recompiler)
    ctx.recompiler_dir = ctx.recompiler.parent
    ctx.aot_attempt = Path(args.aot_attempt).resolve()
    ctx.aot_cache = Path(args.aot_cache).resolve() if args.aot_cache else None
    ctx.source_date_epoch = ctx.prov['source_date_epoch']
    ctx.runtime_pgo = dict(status='reused-audited-build',
                          source_commit=ctx.cache.get('PSX_SOURCE_COMMIT'))
    check_build_outputs(ctx)
    stage_payload(ctx)
    artifact = package_verified(ctx, args.disc, scratch=ctx.work)
    log('PACKAGED %s' % artifact)
    return 0


def staged_mod_ids(stage):
    bundled = Path(stage) / 'mods/bundled'
    ids = []
    for manifest in sorted(bundled.glob('*/*/manifest.toml')):
        ids.append(tomllib.loads(read_text(manifest)).get('id', manifest.parent.parent.name))
    return sorted(set(ids))


def check_public_mod_packages(payload, package_ids):
    """Enforce release policy independently of a title's exclusion manifest."""
    forbidden = sorted({str(name).casefold() for name in package_ids} & PUBLIC_FORBIDDEN_MODS)
    if forbidden:
        fail('release contains forbidden loading mod package(s): %s' % ', '.join(forbidden))
    payload = Path(payload)
    for path in sorted(payload.rglob('*')):
        relative = path.relative_to(payload)
        if any(part.casefold() in PUBLIC_FORBIDDEN_MODS for part in relative.parts):
            fail('release contains a forbidden loading mod package path: %s' % relative.as_posix())


def diagnostics_features(data):
    features = {f.get('id'): f for f in data.get('feature', [])}
    if 'recording' not in features and 'input-recording' in features:
        features['recording'] = features['input-recording']
    # These maintained recording controls predate the shared feature spelling.
    # Normalize only the known packages; preserve their public IDs and bindings.
    if (data.get('id') in ('mmx4.diagnostics', 'mmx5.diagnostics') and
            'recording' not in features and 'inputs' in features):
        features['recording'] = features['inputs']
    return features


def diagnostics_defaults(features):
    # NO_OSD catalogs deliberately provide only their recording control.
    return {name: default for name, default in DIAGNOSTICS_DEFAULTS.items()
            if name == 'recording' or name in features}


def diagnostics_manifests(mods_root):
    found = {}
    for manifest in sorted(Path(mods_root).glob('*/*/manifest.toml')):
        data = tomllib.loads(read_text(manifest))
        features = set(diagnostics_features(data))
        if 'recording' in features and str(data.get('id', '')).endswith('.diagnostics'):
            found.setdefault(data['id'], []).append((manifest, data))
    return found


def check_diagnostics(ctx, stage):
    """Recording is on and optional display off; a diagnostics package the
    config does not declare is a config error, not something to skip."""
    found = diagnostics_manifests(Path(stage) / 'mods/bundled')
    declared = ctx.config.diagnostics
    if not declared:
        if found:
            fail('staged catalog carries %s but the release config has no [diagnostics] table'
                 % ', '.join(sorted(found)))
        return
    entries = found.get(declared['package_id'])
    if not entries:
        fail('staged catalog is missing %s' % declared['package_id'])
    for manifest, data in entries:
        if data.get('channel') == 'developer':
            fail('%s must stay player-selectable' % manifest)
        features = diagnostics_features(data)
        for feature, want in diagnostics_defaults(features).items():
            got = features[feature].get('default_enabled')
            if got is not want or features[feature].get('channel') == 'developer':
                fail('%s: %s default_enabled=%r, a %s package needs %r'
                     % (manifest, feature, got, ctx.channel, want))
    log('Diagnostics recording on, optional display off (%s)' % ctx.channel)


def declared_overlay_assets(stage):
    """Hash-bound mod patches are payloads, not standalone disc/BIOS images."""
    allowed = set()
    for manifest in sorted((Path(stage) / 'mods/bundled').glob('*/*/manifest.toml')):
        for overlay in tomllib.loads(read_text(manifest)).get('overlay', []):
            rel = PurePosixPath(overlay.get('file', ''))
            if (rel.is_absolute() or '..' in rel.parts or not rel.parts or
                    rel.parts[0] != 'assets' or rel.suffix.lower() != '.bin' or
                    overlay.get('target') not in ('disc_user', 'disc_raw')):
                continue
            digest = overlay.get('sha256', '')
            expected = overlay.get('expected_sha256', '')
            if not all(re.fullmatch(r'[0-9a-fA-F]{64}', h) for h in (digest, expected)):
                continue
            asset = manifest.parent.joinpath(*rel.parts).resolve()
            if not asset.is_relative_to(manifest.parent.resolve()) or not asset.is_file():
                fail('declared overlay asset missing or outside package: %s' % rel)
            if sha256(asset).lower() != digest.lower():
                fail('declared overlay asset hash mismatch: %s' % rel)
            allowed.add(asset)
    return allowed


def payload_gates(stage, plat, exe_name):
    for sidecar in Path(stage).glob('*.execution.json'):
        data = json.loads(read_text(sidecar))
        if any(item.get('name') == 'bios-kernel' and
               item.get('contract', '').startswith('native-executive-')
               for item in data.get('implementations', [])):
            fail('release requires the stable compiled BIOS/kernel path')
    """Content that must never ship, whatever the title config says."""
    stage = Path(stage)
    overlay_assets = declared_overlay_assets(stage)
    present = [name for name in BUILD_KIT if (stage / name).exists()]
    if 'seeds' in present:
        # Some original-disc runtimes read their declared seed map after launch.
        # Permit that one data file, never a copied developer seeds directory.
        game = read_declaration(stage / 'game.toml')
        seed = game.get('recompiler', {}).get('seeds', '')
        relative = PurePosixPath(seed.replace('\\', '/'))
        declared = stage / relative
        files = {p for p in (stage / 'seeds').rglob('*') if p.is_file()}
        if (not relative.is_absolute() and '..' not in relative.parts and
                relative.parts[:1] == ('seeds',) and relative.suffix == '.txt' and
                files == {declared} and not declared.is_symlink()):
            present.remove('seeds')
    if present:
        fail('package contains build-kit/user content: %s' % ', '.join(present))
    for path in sorted(stage.rglob('*')):
        if path.is_symlink():
            target = (path.parent / os.readlink(path)).resolve()
            if stage.resolve() not in target.parents:
                fail('symlink leaving the package: %s' % path.relative_to(stage))
            continue
        if not path.is_file():
            continue
        rel = path.relative_to(stage).as_posix()
        lower, leaf = rel.lower(), path.name.lower()
        suffix = path.suffix.lower()
        with path.open('rb') as source:
            magic = source.read(4)
            if suffix == '.exe' or magic.startswith(b'\x7fELF') or magic.startswith(b'MZ'):
                token = b'qa_native_coverage_miss'
                pending = magic
                while block := source.read(1024 * 1024):
                    pending += block
                    if token in pending or token.decode().encode('utf-16-le') in pending:
                        fail('QA stop-on-miss executable in player package: %s' % rel)
                    pending = pending[-64:]
        if (re.fullmatch(r'(?:python[0-9.]*|tcc|gcc|g\+\+|clang(?:\+\+)?|cmake|ninja|psxrecomp-(?:game|bios))(?:\.exe)?', leaf)
                or leaf in ('compile_overlays.py', 'bios_module_build.py', 'psxrecomp_cli.py')):
            fail('developer build tool in player package: %s' % rel)
        if (suffix in ('.gcda', '.gcno', '.profraw', '.profdata') or
                (leaf.startswith('libgcov') and not lower.startswith('overlay_toolchain/'))):
            fail('compiler profile/training data in package: %s' % rel)
        if suffix in DISC_SUFFIXES:
            fail('disc/save data in package: %s' % rel)
        openbios = lower == 'bios/openbios.bin'
        if lower.endswith('/bios/openbios.bin') and (stage / 'bios/openbios.bin').is_file():
            openbios = sha256(path) == sha256(stage / 'bios/openbios.bin')
        if (suffix in ('.bin', '.rom') and not openbios and
                path.resolve() not in overlay_assets):
            fail('binary image in package (only bios/openbios.bin may ship): %s' % rel)
        if re.match(r'scph.*\.(bin|rom)', leaf):
            fail('retail BIOS image in package: %s' % rel)
        if leaf in PERSONAL_NAMES or lower.startswith(('mods/installed/', 'saves/', 'diagnostics/')):
            fail('personal/user state in package: %s' % rel)
        if suffix in ('.c', '.cpp', '.cc'):
            fail('source code in package: %s' % rel)
        if plat == 'linux' and suffix in ('.dll', '.exe'):
            fail('Windows binary in a Linux package: %s' % rel)
    bios = stage / 'bios/openbios.bin'
    if not bios.is_file() or bios.stat().st_size != OPENBIOS_SIZE:
        fail('package lacks the bundled OpenBIOS')
    if not (stage / exe_name).is_file():
        fail('package lacks its executable %s' % exe_name)


def windows_imports(exe, objdump):
    text = run([objdump, '-p', exe], 'objdump imports', capture=True)
    try:
        imports = parse_imports(text)
    except ValueError as error:
        fail(str(error))
    if not imports:
        fail('objdump found no imports in %s' % exe)
    foreign = [d for d in imports if d.lower().removesuffix('.dll') not in SYSTEM_DLLS
               and not re.match(r'api-ms-win-[a-z0-9-]+\.dll$', d.lower())]
    if foreign:
        fail('%s is not self-contained: imports %s' % (Path(exe).name, ', '.join(foreign)))
    return imports


def sign_windows(ctx):
    if not (os.environ.get('WINDOWS_SIGN_PFX') or os.environ.get('WINDOWS_SIGN_PFX_BASE64')):
        log('Windows binaries ship unsigned (no WINDOWS_SIGN_PFX certificate configured)')
        ctx.signed = False
        return
    bash = shutil.which('bash')
    if not bash:
        fail('a signing certificate is configured but bash is not available to run sign_windows.sh')
    run([bash, TOOLS / 'ci/sign_windows.sh', ctx.stage], 'Authenticode signing')
    ctx.signed = True


def bind_execution(ctx, binary, output):
    sidecar = ctx.built_exe.with_name(ctx.built_exe.stem + '.execution.json')
    if not sidecar.is_file():
        fail('build published no execution contract %s' % sidecar)
    run([sys.executable, TOOLS / 'release_stage.py', 'stage-execution', '--binary', binary,
         '--manifest', sidecar, '--output', output], 'execution contract binding')


def write_manifest(ctx, extra):
    stage = ctx.stage
    manifest = dict(
        schema=1, product=ctx.config.name, display_name=ctx.config.display_name,
        version=ctx.version, channel=ctx.channel, public_release=ctx.channel == 'public',
        speedrun=ctx.config.speedrun,
        netplay=cmake_bool(ctx.cache.get('PSX_NETPLAY', 'OFF')),
        platform=ctx.platform, game_id=ctx.game_id, executable=ctx.exe_name,
        source_commit=ctx.prov['source_commit'], source_dirty=ctx.prov['source_dirty'],
        dirty_paths=ctx.prov['dirty_paths'], framework_commit=ctx.prov['framework_commit'],
        recomp_ui_commit=ctx.prov['recomp_ui_commit'],
        packager_commit=ctx.prov.get('packager_commit', ctx.prov['framework_commit']),
        debug_tools=cmake_bool(ctx.cache.get('PSX_DEBUG_TOOLS', 'OFF')),
        diagnostic_rings=(cmake_bool(ctx.cache['PSX_DIAGNOSTIC_RINGS'])
                          if 'PSX_DIAGNOSTIC_RINGS' in ctx.cache else None),
        bios_backends=ctx.bios_backends, setup_wizard=cmake_bool(ctx.cache.get('PSX_SETUP_WIZARD', 'OFF')),
        playtest_diagnostics_default_enabled=True if ctx.config.diagnostics else None,
        mod_packages=ctx.mod_packages, aot_mode=ctx.config.aot_mode,
        overlay_toolchain=ctx.config.ship_toolchain, signed=getattr(ctx, 'signed', False),
        packager='psxrecomp/tools/package_title_release.py')
    if hasattr(ctx, 'runtime_pgo'):
        manifest['runtime_pgo'] = ctx.runtime_pgo
    if getattr(ctx, 'packaging_metadata', None):
        manifest['packaging_metadata'] = ctx.packaging_metadata
    if getattr(ctx, 'static_audit', None):
        manifest['static_aot'] = ctx.static_audit
    manifest.update(extra)
    files = {}
    for path in sorted(stage.rglob('*')):
        if path.is_file() and path != stage / 'RELEASE_MANIFEST.json':
            files[path.relative_to(stage).as_posix()] = sha256(path)
    manifest['files'] = files
    (stage / 'RELEASE_MANIFEST.json').write_text(json.dumps(manifest, indent=2) + '\n',
                                                 encoding='utf-8', newline='\n')
    return manifest


def write_sha256(artifact):
    sidecar = Path(str(artifact) + '.sha256')
    sidecar.write_text('%s  %s\n' % (sha256(artifact), Path(artifact).name), encoding='ascii',
                       newline='\n')
    return sidecar


def diagnostics_audit(ctx, target):
    diag = ctx.config.diagnostics
    if not diag:
        return
    command = [sys.executable, TOOLS / 'ci/audit_playtest_diagnostics_package.py', target,
               '--game-id', diag['game_id'], '--diagnostics-id', diag['package_id'],
               '--mode', ctx.channel]
    if ctx.config.speedrun:
        command.append('--speedrun')
    if ctx.config.speedrun or not diag['replay_helper']:
        command.append('--no-replay-helper')
    if diag['allow_hd_textures']:
        command.append('--allow-hd-textures')
    run(command, 'Playtest Diagnostics package audit (%s)' % ctx.channel)


def package_windows(ctx):
    from release.windows_notices import collect_windows_notices
    from release.psx_notices import collect_assets, collect_vendor_toolchain
    from release_stage import TOOLCHAIN_PINS
    vendor = collect_vendor_toolchain(ctx.stage, ctx.dl_cache, TOOLCHAIN_PINS['win'])
    sdl_backends = {ctx.exe_name: ctx.cache.get('PSX_SDL_BACKEND')}
    for child in getattr(ctx, 'backend_contexts', []):
        relative = (child.stage / child.exe_name).relative_to(ctx.stage).as_posix()
        sdl_backends[relative] = child.cache.get('PSX_SDL_BACKEND')
    collect_windows_notices(ctx.stage, [ctx.tc.bin], Path(ctx.tc.gcc), vendor,
                            built_libraries=getattr(ctx, 'built_libraries', {}),
                            sdl_backends=sdl_backends)
    collect_assets(ctx.stage, ctx.root / 'packaging/release/asset-notices.json',
                   launcher_cover=ctx.config.launcher_boxart, title_name=ctx.config.display_name,
                   launcher_covers=[(child.config.launcher_boxart, child.config.display_name)
                                    for child in getattr(ctx, 'backend_contexts', [])])
    # __FILE__/debug paths are mapped by the shared CMake entry. Reject any
    # remaining literal build/config roots before making a player archive.
    roots = {str(p.resolve()) for p in (ctx.root, FRAMEWORK, ctx.runtime_build, ctx.work)}
    for binary in ctx.stage.rglob('*'):
        if not binary.is_file() or binary.suffix.lower() not in ('.exe', '.dll', '.pyd'):
            continue
        content = binary.read_bytes().lower()
        for root in roots:
            for spelling in {root, root.replace('\\', '/'), root.replace('/', '\\')}:
                if any(spelling.lower().encode(codec) in content for codec in ('utf-8', 'utf-16-le')):
                    fail('build-machine path in %s' % binary.relative_to(ctx.stage))
    payload_gates(ctx.stage, 'windows', ctx.exe_name)
    imports = windows_imports(ctx.stage / ctx.exe_name, ctx.tc.objdump)
    log('Verified self-contained: %d imports, all system DLLs' % len(imports))
    sign_windows(ctx)
    seal_backend_payloads(ctx)
    bind_execution(ctx, ctx.stage / ctx.exe_name,
                   ctx.stage / (Path(ctx.exe_name).stem + '.execution.json'))
    from create_release_zip import create_release_zip
    manifest = write_manifest(ctx, dict(system_dll_imports=imports))
    artifact = ctx.out_dir / artifact_name(ctx.config, ctx.version, ctx.channel, 'windows')
    create_release_zip(ctx.stage, artifact, prefix=ctx.config.zip_folder, manifest=manifest)
    diagnostics_audit(ctx, artifact)
    write_sha256(artifact)
    return artifact


def render_template(path, tokens, *, deferred_tokens=()):
    text = read_text(path)
    for key, value in tokens.items():
        text = text.replace('@%s@' % key, value)
    left = sorted(set(re.findall(r'@[A-Z][A-Z0-9_]*@', text)) -
                  {'@%s@' % token for token in deferred_tokens})
    if left:
        fail('%s has unstamped token(s) %s' % (path, ', '.join(left)))
    return text


def package_linux(ctx):
    linux = ctx.config.linux
    if not linux:
        fail('%s has no [linux] table (AppRun, desktop file, icon, payload_dir)' % ctx.config.path)
    from release.linux_notices import collect_linux_notices, sdl_licence, sdl_version
    from release.psx_notices import collect_assets, collect_vendor_toolchain
    from release_stage import TOOLCHAIN_PINS
    vendor = collect_vendor_toolchain(ctx.stage, ctx.dl_cache, TOOLCHAIN_PINS['linux'])
    sdl_backends = {ctx.exe_name: ctx.cache.get('PSX_SDL_BACKEND')}
    for child in getattr(ctx, 'backend_contexts', []):
        relative = (child.stage / child.exe_name).relative_to(ctx.stage).as_posix()
        sdl_backends[relative] = child.cache.get('PSX_SDL_BACKEND')
    collect_linux_notices(ctx.stage, ctx.runtime_build, ctx.cache, sdl_backends=sdl_backends,
                          vendor_hashes=vendor, built_libraries=getattr(ctx, 'built_libraries', {}))
    collect_assets(ctx.stage, ctx.root / 'packaging/release/asset-notices.json',
                   launcher_cover=ctx.config.launcher_boxart, title_name=ctx.config.display_name,
                   launcher_covers=[(child.config.launcher_boxart, child.config.display_name)
                                    for child in getattr(ctx, 'backend_contexts', [])])
    payload_gates(ctx.stage, 'linux', ctx.exe_name)
    diagnostics_audit(ctx, ctx.stage)
    bind_execution(ctx, ctx.stage / ctx.exe_name, ctx.stage / (ctx.exe_name + '.execution.json'))
    libc = run(['getconf', 'GNU_LIBC_VERSION'], 'glibc version', capture=True).strip()
    write_manifest(ctx, dict(linux_build_libc=libc))
    meta = ctx.work / 'appimage-meta'
    if meta.exists():
        shutil.rmtree(meta)
    meta.mkdir(parents=True)
    tokens = dict(VERSION=ctx.version, APP_NAME=ctx.config.display_name, EXE_NAME=ctx.exe_name,
                  PAYLOAD_DIR=linux['payload_dir'], ENV_PREFIX=linux['env_prefix'],
                  ARTIFACT_NAME=ctx.config.name)
    app_run = meta / 'AppRun'
    app_run.write_text(render_template(linux['app_run'], tokens), encoding='utf-8', newline='\n')
    desktop = meta / linux['desktop_file'].name
    desktop.write_text(render_template(linux['desktop_file'], tokens), encoding='utf-8', newline='\n')
    icon = meta / (desktop.stem + '.png')
    icon_source = linux['icon']
    square_png = False
    if icon_source.suffix.lower() == '.png':
        with icon_source.open('rb') as source:
            header = source.read(24)
        square_png = (len(header) == 24 and header.startswith(b'\x89PNG\r\n\x1a\n')
                      and header[16:20] == header[20:24])
    convert = shutil.which('magick') or shutil.which('convert')
    if square_png:
        copy(icon_source, icon)
    elif convert:
        run([convert, icon_source, '-resize', '240x240', '-background', 'transparent',
             '-gravity', 'center', '-extent', '256x256', icon], 'icon conversion')
    else:
        try:
            from PIL import Image, ImageOps
        except ImportError:
            fail('ImageMagick or Pillow is required to convert %s to the AppImage PNG icon' % icon_source)
        with Image.open(icon_source) as original:
            fitted = ImageOps.contain(original.convert('RGBA'), (240, 240),
                                      Image.Resampling.LANCZOS)
            canvas = Image.new('RGBA', (256, 256), (0, 0, 0, 0))
            canvas.alpha_composite(fitted, ((256 - fitted.width) // 2,
                                          (256 - fitted.height) // 2))
            canvas.save(icon, format='PNG')
    artifact = ctx.out_dir / artifact_name(ctx.config, ctx.version, ctx.channel, 'linux')
    env = dict(ctx.tc.env, SOURCE_DATE_EPOCH=str(ctx.source_date_epoch),
               PSX_RELEASE_STAGE_PYTHON=sys.executable)
    command = ['bash', TOOLS / 'package_appimage.sh', '--payload', ctx.stage,
               '--exe-name', ctx.exe_name, '--payload-name', linux['payload_dir'],
               '--app-run', app_run, '--desktop-file', desktop, '--icon', icon,
               '--output', artifact, '--jobs', ctx.jobs]
    if linux['prune_libs']:
        command.append('--prune-unreferenced-libs')
    sdl_text = sdl_licence(ctx.runtime_build, ctx.cache)
    sdl_number = sdl_version(ctx.runtime_build, ctx.cache)
    if sdl_text is not None and sdl_number:
        command += ['--sdl-licence', sdl_text, '--sdl-version', sdl_number]
    run(command, 'AppImage assembly', env=env)
    write_sha256(artifact)
    return artifact


# --------------------------------------------------------------------------
# Verification of a finished artifact (also the `verify` subcommand)
# --------------------------------------------------------------------------
def verify_payload(payload, exe_path, config, channel, plat, version, appdir=None):
    """`appdir` is the whole extracted AppImage; its usr/lib is checked too."""
    payload = Path(payload)
    manifest_path = payload / 'RELEASE_MANIFEST.json'
    if not manifest_path.is_file():
        fail('artifact has no RELEASE_MANIFEST.json')
    manifest = json.loads(read_text(manifest_path))
    problems = []
    if bool(manifest.get('speedrun')) != config.speedrun:
        problems.append('manifest speedrun edition does not match the requested edition')
    if config.speedrun:
        if not (payload / 'SPEEDRUN.md').is_file() or staged_mod_ids(payload) != [config.diagnostics['package_id']]:
            problems.append('expected the speedrun guide and only the locked diagnostics catalog')
    if manifest.get('channel') != channel:
        problems.append('manifest channel %r != %s' % (manifest.get('channel'), channel))
    if manifest.get('version') != version:
        problems.append('manifest version %r != %s' % (manifest.get('version'), version))
    if manifest.get('debug_tools') is not expected_debug_tools(
            config, manifest.get('runtime_pgo', {}), manifest.get('diagnostic_rings')):
        problems.append('manifest debug_tools does not match the release build policy')
    if manifest.get('diagnostic_rings') not in (None, config.preserve_diagnostic_rings):
        problems.append('manifest diagnostic_rings does not match the recipe preserved-ring declaration')
    if read_text(payload / 'psx_game_version.txt').strip() != version:
        problems.append('psx_game_version.txt does not say %s' % version)
    start = read_text(payload / 'START_HERE.txt')
    if version not in start or '@VERSION@' in start:
        problems.append('START_HERE.txt is not stamped with %s' % version)
    if plat == 'linux' and linux_guide_problem(start):
        problems.append('START_HERE.txt: ' + linux_guide_problem(start))
    if plat == 'linux' and not (payload / 'licenses/linux/static-libraries.tsv').is_file():
        problems.append('licenses/linux notices are missing')
    if appdir is not None:
        from release.shared_libraries import unlisted_libraries
        problems += ['shipped shared library without its licence text: %s'
                     % library.relative_to(appdir).as_posix()
                     for library in unlisted_libraries(Path(appdir), payload)]
    staged = staged_mod_ids(payload)
    check_public_mod_packages(payload, [*staged, *manifest.get('mod_packages', [])])
    if staged != manifest.get('mod_packages'):
        problems.append('mod catalog %s != manifest %s' % (staged, manifest.get('mod_packages')))
    found = diagnostics_manifests(payload / 'mods/bundled')
    if config.diagnostics:
        entries = found.get(config.diagnostics['package_id'], [])
        if not entries:
            problems.append('diagnostics package missing')
        for manifest_file, data in entries:
            features = diagnostics_features(data)
            for feature, want in diagnostics_defaults(features).items():
                if features[feature].get('default_enabled') is not want:
                    problems.append('%s %s default_enabled is not %r' % (manifest_file, feature, want))
    elif found:
        problems.append('undeclared diagnostics package(s) %s' % sorted(found))
    files = manifest.get('files', {})
    for rel, digest in files.items():
        path = payload / rel
        if plat == 'linux' and rel in (manifest.get('executable'),
                                       '%s.execution.json' % manifest.get('executable')):
            continue  # moved to usr/bin, possibly re-linked; re-bound by its execution contract
        if not path.is_file():
            problems.append('manifest file missing: %s' % rel)
        elif sha256(path) != digest:
            problems.append('manifest hash mismatch: %s' % rel)
    if problems:
        fail('verification failed:\n  ' + '\n  '.join(problems))
    exe_name = manifest['executable']
    # Re-run the content gates over exactly what a player receives (the
    # payload is a private extraction, so the AppImage's ELF can join it).
    if plat == 'linux':
        copy(exe_path, payload / exe_name)
    payload_gates(payload, plat, exe_name)
    for backend in config.backends:
        if plat in backend['platforms']:
            child = Config(backend['config'], config.root)
            verify_payload(payload / backend['destination'], None, child, channel, plat, child.version())
    return manifest


def netplay_disc(config, override=None):
    """The developer's own disc image, used only to start the packaged program."""
    if override:
        disc = Path(override).resolve()
    else:
        game = read_declaration(config.game_toml).get('game', {})
        discs = game.get('discs') or [game.get('disc')]
        if not discs[0]:
            fail('%s names no disc; the netplay check starts the packaged program and needs one (--disc)'
                 % config.game_toml)
        disc = config.game_toml.parent / discs[0]
    if not disc.is_file():
        fail('the netplay check starts the packaged program and needs the original disc: %s not found (--disc)'
             % disc)
    return disc


def check_netplay_admission(config, manifest, plat, payload, private, disc=None, app_root=None):
    """A package that offers online play must be able to start it. The program
    decides; nothing here knows which profiles a title has qualified."""
    from release import netplay_admission
    players = [(config, manifest, Path(payload), '')]
    for backend in config.backends:
        if plat in backend['platforms']:
            directory = Path(payload) / backend['destination']
            players.append((Config(backend['config'], config.root),
                            json.loads(read_text(directory / 'RELEASE_MANIFEST.json')), directory,
                            ' (%s)' % backend['destination']))
    for index, (player, info, directory, where) in enumerate(players):
        # Packages from before this check do not record the option themselves.
        if not info.get('netplay', player.netplay):
            continue
        image = netplay_disc(player, disc if index == 0 else None)
        home = Path(private) / ('player-%d' % index)
        home.mkdir(parents=True)
        strip, extra = (), {}
        if app_root:
            prefix = player.linux['env_prefix']
            command, cwd = [Path(app_root) / 'AppRun'], home
            strip = (prefix + '_',)
            extra = {'APPDIR': str(app_root), prefix + '_DATA_DIR': str(home / 'data')}
        else:
            command, cwd = [directory / info['executable']], directory
        env = netplay_admission.environment(home, plat, strip=strip, extra=extra)
        name = info['executable'] + where
        log('Starting packaged %s hidden in netplay mode' % name)
        try:
            offer = netplay_admission.check(command, image, cwd=cwd, env=env)
        except netplay_admission.NotAdmitted as refusal:
            fail('this title offers online play, but packaged %s does not start it: %s' % (name, refusal))
        log('Netplay admitted by packaged %s: %s' % (name, offer))


def verify_artifact(artifact, config, channel, version, objdump=None, scratch=None, disc=None):
    """Extract into a private directory under `scratch` (default: beside the
    artifact; never the system temp drive on Windows) and check everything."""
    artifact = Path(artifact)
    plat = 'windows' if artifact.name.endswith('.zip') else 'linux'
    expected = artifact_name(config, version, channel, plat)
    if artifact.name != expected:
        fail('artifact name %s != expected %s' % (artifact.name, expected))
    sidecar = Path(str(artifact) + '.sha256')
    if not sidecar.is_file() or read_text(sidecar).split()[0] != sha256(artifact):
        fail('%s missing or does not match' % sidecar.name)
    if scratch is None:
        scratch = tempfile.gettempdir() if host_platform() == 'linux' else artifact.parent
    work = Path(tempfile.mkdtemp(prefix='.psx-release-verify-', dir=str(scratch)))
    players_home = Path(tempfile.mkdtemp(prefix='.psx-release-netplay-', dir=str(scratch)))
    try:
        if plat == 'windows':
            with zipfile.ZipFile(artifact) as archive:
                for info in archive.infolist():
                    name = info.filename
                    if '\\' in name or name.startswith('/') or '..' in PurePosixPath(name).parts:
                        fail('unsafe/non-portable ZIP entry %r' % name)
                archive.extractall(work)
            payload = work / config.zip_folder if config.zip_folder else work
            if config.zip_folder and sorted(p.name for p in work.iterdir()) != [config.zip_folder]:
                fail('ZIP must hold exactly one top-level folder %s' % config.zip_folder)
            manifest = verify_payload(payload, None, config, channel, 'windows', version)
            exe = payload / manifest['executable']
            if objdump:
                windows_imports(exe, objdump)
            app_root = None
            layout = 'zip'
        else:
            if host_platform() != 'linux':
                fail('verify an AppImage on Linux (or through WSL)')
            os.chmod(artifact, 0o755)
            run([artifact, '--appimage-extract'], 'AppImage extraction', cwd=work, capture=True)
            root = work / 'squashfs-root'
            linux = config.linux
            payload = root / 'usr/share' / linux['payload_dir']
            manifest = json.loads(read_text(payload / 'RELEASE_MANIFEST.json'))
            exe = root / 'usr/bin' / manifest['executable']
            for need, what in ((root / 'AppRun', 'AppRun'), (exe, 'usr/bin executable'),
                               (payload / 'game.toml', 'payload game.toml')):
                if not need.is_file():
                    fail('AppImage layout: %s missing' % what)
            if not os.access(root / 'AppRun', os.X_OK) or not os.access(exe, os.X_OK):
                fail('AppImage layout: AppRun/executable not executable')
            if exe.read_bytes()[:4] != b'\x7fELF':
                fail('AppImage executable is not ELF')
            if not list(root.glob('*.desktop')) or not (root / '.DirIcon').exists():
                fail('AppImage layout: desktop entry or .DirIcon missing')
            if not (root / 'usr/bin/assets').exists():
                fail('AppImage layout: usr/bin/assets link missing')
            missing = run(['env', '-u', 'LD_LIBRARY_PATH', 'ldd', exe], 'ldd', capture=True)
            if 'not found' in missing:
                fail('AppImage executable has unresolved libraries:\n' + missing)
            verify_payload(payload, exe, config, channel, 'linux', version, appdir=root)
            app_root = root
            layout = 'appimage'
        # Last: the program writes its own files beside the extracted payload.
        check_netplay_admission(config, manifest, plat, payload, players_home, disc, app_root)
        log('VERIFIED %s: %s %s, %d mod packages, diagnostics %s, OpenBIOS only (%s)'
            % (artifact.name, manifest['product'], manifest['version'], len(manifest['mod_packages']),
               {True: 'on', False: 'off', None: 'n/a'}[manifest['playtest_diagnostics_default_enabled']],
               layout))
        return manifest
    finally:
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(players_home, ignore_errors=True)


# --------------------------------------------------------------------------
# Driver
# --------------------------------------------------------------------------
def to_wsl_path(path):
    path = str(Path(path).resolve())
    match = re.match(r'^([A-Za-z]):[\\/](.*)$', path)
    if not match:
        fail('cannot map %s into WSL (only drive paths are supported)' % path)
    return '/mnt/%s/%s' % (match.group(1).lower(), match.group(2).replace('\\', '/'))


def run_in_wsl(args, ctx):
    """Run this script's Linux half inside WSL on the same checkout."""
    wsl = shutil.which('wsl.exe') or shutil.which('wsl')
    if not wsl:
        fail('--platform linux on Windows needs WSL (wsl.exe not found)')
    argv = ['python3', to_wsl_path(Path(__file__)), 'package', '--channel', args.channel,
            '--platform', 'linux', '--root', to_wsl_path(ctx.root),
            '--config', to_wsl_path(ctx.config.path), '--jobs', str(ctx.jobs),
            '--out-dir', to_wsl_path(ctx.out_dir), '--sources-prepared']
    if args.speedrun:
        argv += ['--speedrun']
    if args.work_dir:
        argv += ['--work-dir', to_wsl_path(Path(args.work_dir))]
    if args.bios:
        argv += ['--bios', to_wsl_path(Path(args.bios))]
    if args.disc:
        argv += ['--disc', to_wsl_path(Path(args.disc))]
    if args.allow_dirty:
        argv.append('--allow-dirty')
    if args.build_only:
        argv.append('--build-only')
    if args.reuse_build:
        argv.append('--reuse-build')
    env = {'PSX_RELEASE_SOURCE_COMMIT': ctx.prov['source_commit'],
           'PSX_RELEASE_SOURCE_DIRTY': '1' if ctx.prov['source_dirty'] else '0',
           'PSX_RELEASE_DIRTY_PATHS': json.dumps(ctx.prov['dirty_paths']),
           'PSX_RELEASE_FRAMEWORK_COMMIT': ctx.prov['framework_commit'],
            'PSX_RELEASE_PACKAGER_COMMIT': ctx.prov['packager_commit'],
           'PSX_RELEASE_UI_COMMIT': ctx.prov['recomp_ui_commit'] or '',
           'PSX_RELEASE_SOURCE_DATE_EPOCH': str(ctx.prov['source_date_epoch'])}
    script = 'set -e; ' + ' '.join('export %s=%s;' % (k, shlex.quote(v)) for k, v in env.items())
    script += ' exec ' + ' '.join(shlex.quote(a) for a in argv)
    run([wsl, '-e', 'bash', '-c', script], 'Linux packaging in WSL')


def make_context(args, plat):
    ctx = Context()
    ctx.bios_input = Path(args.bios).resolve() if args.bios else None
    ctx.root = Path(args.root).resolve()
    ctx.config = Config(Path(args.config) if Path(args.config).is_absolute()
                        else ctx.root / args.config, ctx.root)
    ctx.config.speedrun = args.speedrun
    if args.speedrun and not (ctx.root / 'packaging/speedrun.cmake').is_file():
        fail('this title does not declare a speedrun profile')
    ctx.channel = args.channel
    ctx.platform = plat
    ctx.version = ctx.config.version()
    ctx.jobs = args.jobs
    ctx.out_dir = Path(args.out_dir).resolve() if args.out_dir else ctx.root / 'dist'
    ctx.out_dir.mkdir(parents=True, exist_ok=True)
    base = Path(args.work_dir).resolve() if args.work_dir else ctx.root / 'build/package'
    ctx.work = base / plat
    ctx.work.mkdir(parents=True, exist_ok=True)
    ctx.runtime_build = ctx.work / 'runtime'
    if ctx.config.aot_profile and str(ctx.config.aot_profile).replace('\\', '/').startswith('@BUILD@/'):
        relative = str(ctx.config.aot_profile).replace('\\', '/').removeprefix('@BUILD@/')
        ctx.config.aot_profile = ctx.runtime_build / relative
    shared_emitters = getattr(args, 'recompiler_build_dir', None)
    ctx.recompiler_build = Path(shared_emitters).resolve() if shared_emitters else None
    ctx.stage = ctx.work / 'stage'
    ctx.dl_cache = base / 'dl-cache'
    return ctx


def package(args):
    host = host_platform()
    platforms = list(PLATFORMS) if args.platform == 'all' else [args.platform or host]
    if host == 'linux' and 'windows' in platforms:
        fail('Windows packages are built on a Windows host')
    artifacts = []
    for plat in platforms:
        ctx = make_context(args, plat)
        ensure_openbios(ctx)
        if ctx.config.aot_mode == 'audited-cache':
            fail('audited-cache uses package-existing with an exact build and audit attempt')
        ui_root = recomp_ui_root(ctx)
        compiled_framework = retained_framework_root(ctx) if args.reuse_build else FRAMEWORK
        ctx.prov = provenance(ctx.root, ui_root, framework_root=compiled_framework)
        if ctx.prov['source_dirty'] and not args.allow_dirty:
            fail('tracked changes in the release source (%s); commit them, or pass --allow-dirty '
                 'for a non-publishable test package' % ', '.join(ctx.prov['dirty_paths'][:8]))
        log('== %s %s | channel %s | platform %s | source %s%s'
            % (ctx.config.name, ctx.version, ctx.channel, plat, ctx.prov['source_commit'][:12],
               ' (DIRTY)' if ctx.prov['source_dirty'] else ''))
        if plat == 'linux' and host == 'windows':
            # Prepare once with this host's emitters; Linux compiles the same sources.
            ctx.tc = Toolchain('windows', args.toolchain_bin)
            ctx.work = ctx.work.parent / 'windows'
            ctx.runtime_build = ctx.work / 'runtime'
            if not args.reuse_build:
                build_emitters(ctx)
                prepare_sources(ctx)
            run_in_wsl(args, ctx)
            if not args.build_only:
                artifacts.append(ctx.out_dir / artifact_name(ctx.config, ctx.version, ctx.channel, 'linux'))
            continue
        ctx.tc = Toolchain(plat, args.toolchain_bin)
        scratch = None
        if plat == 'linux' and not args.build_only:
            if hasattr(os, 'nice'):
                try:
                    os.nice(10)  # packaging must not make the machine unusable
                except OSError:
                    pass
            # The payload, AppDir and verification extraction need a native
            # Linux filesystem (symlinks, exec bits); a /mnt/<drive> DrvFs tree
            # cannot hold them. Removed when this platform finishes.
            scratch = Path(tempfile.mkdtemp(prefix='psx-title-release.', dir='/tmp'))
            fs = run(['stat', '-f', '-c', '%T', scratch], 'stat', capture=True).strip()
            if fs in ('9p', 'drvfs') or fs.startswith('ntfs'):
                fail('/tmp is not a native Linux filesystem (%s)' % fs)
            ctx.stage = scratch / 'stage'
            ctx.tc.env['TMPDIR'] = str(scratch)
            tempfile.tempdir = str(scratch)
        try:
            artifact = package_platform(ctx, args)
            if artifact is not None:
                artifacts.append(artifact)
        finally:
            if scratch is not None:
                tempfile.tempdir = None
                shutil.rmtree(scratch, ignore_errors=True)
    for artifact in artifacts:
        if not artifact.is_file():
            fail('expected artifact was not produced: %s' % artifact)
        log('PACKAGED %s' % artifact)
    return 0


def stage_compiled_payload(ctx, args, *, shared_emitters=None):
    plat = ctx.platform
    epoch = os.environ.get('SOURCE_DATE_EPOCH')
    ctx.source_date_epoch = (int(epoch) if epoch and epoch.isdigit()
                             else ctx.prov['source_date_epoch'])
    needs_emitters = (not args.sources_prepared or ctx.config.ship_toolchain or
                      ctx.config.aot_mode == 'cache' or
                      any(plat in entry['platforms'] for entry in ctx.config.backends))
    if shared_emitters is not None:
        ctx.recompiler = shared_emitters.recompiler
        ctx.recompiler_dir = shared_emitters.recompiler_dir
    elif needs_emitters and not args.reuse_build:
        build_emitters(ctx)
    elif args.reuse_build:
        ctx.recompiler_dir = getattr(ctx, 'recompiler_build', None) or ctx.work / 'recompiler'
        ctx.recompiler = ctx.recompiler_dir / ('psxrecomp-game' + ctx.tc.exe_suffix)
    receipt = ctx.runtime_build / 'RELEASE_BUILD.json'
    if args.reuse_build:
        if not receipt.is_file():
            fail('no retained release build receipt: %s' % receipt)
        saved = json.loads(read_text(receipt))
        check_launcher(ctx, cmake_cache(ctx.runtime_build))
        want = dict(source=ctx.prov['source_commit'], framework=ctx.prov['framework_commit'],
                    ui=ctx.prov['recomp_ui_commit'], config=sha256(ctx.config.path),
                    channel=ctx.channel, platform=plat)
        if saved['inputs'] != want:
            metadata = retained_packaging_metadata(ctx.root, ctx.config.path, saved['inputs'], want)
            if metadata is None:
                fail('retained release source/configuration differs; build again before packaging')
            ctx.packaging_metadata = metadata
            ctx.prov['source_commit'] = saved['inputs']['source']
            log('Reusing unchanged compiled source %s; packaging metadata %s'
                % (ctx.prov['source_commit'], metadata['source_commit']))
        ctx.cache = cmake_cache(ctx.runtime_build)
        rings = check_diagnostic_rings(ctx, ctx.cache)
        debug_tools = expected_debug_tools(ctx.config, saved['runtime_pgo'], rings)
        for key, value in (('PSX_BUILD_MODE', 'release'), ('CMAKE_BUILD_TYPE', 'Release'),
                           ('PSX_EXECUTION_PROFILE', 'ENHANCED'),
                           ('PSX_RELEASE_CHANNEL', ctx.channel),
                           ('PSX_DEBUG_TOOLS', 'ON' if debug_tools else 'OFF')):
            if ctx.cache.get(key) != value:
                fail('retained release requires %s=%s' % (key, value))
        if sha256(locate_executable(ctx)) != saved['executable_sha256']:
            fail('retained release executable changed since its build')
        ctx.runtime_pgo = saved['runtime_pgo']
        ctx.compiled_cache_hashes = saved.get('compiled_cache', {})
        check_release_cache(ctx, ctx.compiled_cache_hashes)
    else:
        if not args.sources_prepared:
            prepare_sources(ctx)
        configure_and_build(ctx)
    check_build_outputs(ctx)
    if not args.reuse_build:
        ctx.compiled_cache_hashes = build_release_cache(ctx)
        receipt.write_text(json.dumps(dict(
            inputs=dict(source=ctx.prov['source_commit'], framework=ctx.prov['framework_commit'],
                        ui=ctx.prov['recomp_ui_commit'], config=sha256(ctx.config.path),
                        channel=ctx.channel, platform=plat),
            executable_sha256=sha256(ctx.built_exe), runtime_pgo=ctx.runtime_pgo,
            compiled_cache=ctx.compiled_cache_hashes), indent=2) + '\n',
            encoding='utf-8')
    if args.build_only:
        log('BUILT %s (no staging or archive)' % ctx.built_exe)
        return
    stage_payload(ctx)


def stage_backend_payloads(ctx, args):
    import copy as copy_module
    ctx.backend_contexts = []
    for index, backend in enumerate(ctx.config.backends):
        if ctx.platform not in backend['platforms']:
            continue
        child = copy_module.copy(ctx)
        child.config = Config(backend['config'], ctx.root)
        if child.config.backends:
            fail('backend recipes must describe one compiled player')
        if child.config.aot_mode == 'audited-cache':
            fail('backend recipes must build their own original-disc native caches')
        child.version = child.config.version()
        child.work = ctx.work / ('backend-' + str(index))
        child.runtime_build = child.work / 'runtime'
        child.stage = child.work / 'stage'
        child.backend_contexts = []
        child.work.mkdir(parents=True, exist_ok=True)
        if child.config.aot_profile and str(child.config.aot_profile).replace('\\', '/').startswith('@BUILD@/'):
            relative = str(child.config.aot_profile).replace('\\', '/').removeprefix('@BUILD@/')
            child.config.aot_profile = child.runtime_build / relative
        for attribute in ('static_audit', 'runtime_pgo'):
            child.__dict__.pop(attribute, None)
        stage_compiled_payload(child, args, shared_emitters=ctx)
        if args.build_only:
            ctx.backend_contexts.append(child)
            continue
        destination = ctx.stage / backend['destination']
        if destination.exists():
            fail('backend would overwrite staged content: ' + backend['destination'])
        shutil.copytree(child.stage, destination)
        if not hasattr(ctx, 'built_libraries'):
            ctx.built_libraries = {}
        for relative, digest in getattr(child, 'built_libraries', {}).items():
            staged = (PurePosixPath(backend['destination']) / relative).as_posix()
            ctx.built_libraries[staged] = digest
        child.stage = destination
        ctx.backend_contexts.append(child)
    if ctx.backend_contexts and not args.build_only:
        copy(ctx.config.backend_catalog, ctx.stage / 'regional-launch.toml')


def seal_backend_payloads(ctx):
    for child in getattr(ctx, 'backend_contexts', []):
        payload_gates(child.stage, child.platform, child.exe_name)
        diagnostics_audit(child, child.stage)
        imports = windows_imports(child.stage / child.exe_name, child.tc.objdump)
        bind_execution(child, child.stage / child.exe_name,
                       child.stage / (Path(child.exe_name).stem + '.execution.json'))
        write_manifest(child, dict(system_dll_imports=imports))


def package_platform(ctx, args):
    plat = ctx.platform
    stage_compiled_payload(ctx, args)
    stage_backend_payloads(ctx, args)
    if args.build_only:
        return None
    return package_verified(ctx, args.disc, scratch=ctx.work if plat == 'windows' else None)


def package_verified(ctx, disc, *, scratch=None):
    # Keep the public artifact and checksum intact until the engine-specific
    # checks have also passed. The verifier needs the final filename.
    destination = ctx.out_dir
    with tempfile.TemporaryDirectory(prefix='.psx-package-', dir=destination) as directory:
        windows = ctx.platform == 'windows'
        ctx.out_dir = Path(directory)
        try:
            archive = package_windows(ctx) if windows else package_linux(ctx)
            verify_artifact(archive, ctx.config, ctx.channel, ctx.version,
                            objdump=ctx.tc.objdump if windows else None, scratch=scratch, disc=disc)
        finally:
            ctx.out_dir = destination
        final = destination / archive.name
        sidecar = Path(str(final) + '.sha256')
        if sidecar.is_dir():
            fail('Checksum path is a directory: %s' % sidecar)
        archive.replace(final)
        Path(str(archive) + '.sha256').replace(sidecar)
        return final


def verify(args):
    root = Path(args.root).resolve()
    config = Config(Path(args.config) if Path(args.config).is_absolute() else root / args.config, root)
    config.speedrun = args.speedrun
    objdump = None
    if os.name == 'nt':
        candidate = Path(args.toolchain_bin) / 'objdump.exe'
        objdump = str(candidate) if candidate.is_file() else shutil.which('objdump')
    for artifact in args.artifacts:
        verify_artifact(artifact, config, args.channel, config.version(), objdump=objdump, disc=args.disc)
    return 0


def check_diagnostics_dir(args):
    """Every *.diagnostics package records by default with its optional display off.
    For packagers that have no release config (package_game_release.sh)."""
    found = diagnostics_manifests(args.bundled)
    for package, entries in sorted(found.items()):
        for manifest, data in entries:
            features = diagnostics_features(data)
            for feature, want in diagnostics_defaults(features).items():
                got = features[feature].get('default_enabled')
                if got is not want or features[feature].get('channel') == 'developer':
                    fail('%s: %s default_enabled=%r, a %s package needs %r'
                         % (manifest, feature, got, args.channel, want))
        log('%s: recording on, optional display off (%s)' % (package, args.channel))
    if not found:
        log('no Playtest Diagnostics package in %s' % args.bundled)
    return 0


def parse_args(argv):
    parser = argparse.ArgumentParser(
        prog='package_title_release.py', description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command')

    def common(p):
        p.add_argument('--channel', required=True, choices=CHANNELS,
                       help='REQUIRED, no default: public or playtest')
        p.add_argument('--speedrun', action='store_true', help='Build the locked input-recording edition')
        p.add_argument('--config', default='packaging/release.toml',
                       help='title release config, relative to --root')
        p.add_argument('--root', default='.', help='title repository root (default: cwd)')
        p.add_argument('--bios', help='developer input: original SCPH-1001 v2.2 image; only compiled code ships')
        p.add_argument('--disc', help='original disc that starts the packaged program for the netplay '
                                      'check (default: [game].disc of the title config)')
        p.add_argument('--toolchain-bin', default=r'C:\msys64\mingw64\bin',
                       help='Windows: MinGW-w64 bin with cmake/ninja/gcc/objdump')

    pkg = sub.add_parser('package', help='build, stage, package and verify (default)')
    common(pkg)
    pkg.add_argument('--platform', choices=PLATFORMS + ('all',),
                     help='default: this host; on Windows "linux"/"all" use WSL')
    cores = os.cpu_count() or 4
    pkg.add_argument('--jobs', type=int,
                     help='parallel jobs (default min(6, cores-2))')
    pkg.add_argument('--out-dir', help='artifact directory (default <root>/dist)')
    pkg.add_argument('--work-dir', help='build/stage directory (default <root>/build-package)')
    pkg.add_argument('--recompiler-build-dir',
                     help='shared native emitter build directory; reconfigured/rebuilt against current framework each run')
    pkg.add_argument('--allow-dirty', action='store_true',
                     help='package uncommitted tracked changes (recorded; not for publication)')
    pkg.add_argument('--sources-prepared', action='store_true', help=argparse.SUPPRESS)
    build_action = pkg.add_mutually_exclusive_group()
    build_action.add_argument('--build-only', action='store_true',
                              help='retain optimized release trees; do not stage or package')
    build_action.add_argument('--reuse-build', action='store_true',
                              help='package exact retained release trees without recompiling')

    existing = sub.add_parser('package-existing', help='stage an already audited regional Release build')
    common(existing)
    existing.add_argument('--platform', choices=PLATFORMS)
    existing.add_argument('--jobs', type=int, default=2)
    existing.add_argument('--out-dir')
    existing.add_argument('--work-dir')
    existing.add_argument('--build-dir', required=True)
    existing.add_argument('--recompiler', required=True)
    existing.add_argument('--aot-attempt', required=True)
    existing.add_argument('--aot-cache')
    existing.add_argument('--allow-dirty', action='store_true')

    ver = sub.add_parser('verify', help='extract and verify finished artifacts')
    common(ver)
    ver.add_argument('artifacts', nargs='+')

    chk = sub.add_parser('check-diagnostics',
                         help='check a staged mods/bundled against the channel (no config)')
    chk.add_argument('--channel', required=True, choices=CHANNELS)
    chk.add_argument('bundled', type=Path)

    if not argv or argv[0] not in ('package', 'package-existing', 'verify', 'check-diagnostics', '-h', '--help'):
        argv = ['package'] + list(argv)
    args = parser.parse_args(argv)
    if args.command == 'package':
        try:
            args.jobs = job_count(args.jobs, default=max(1, min(6, cores - 2)))
        except ValueError as error:
            parser.error(str(error))
    return args


def main(argv=None):
    # Compiler progress includes Unicode even when Windows redirects stdout
    # using a legacy console code page. Keep the release stream UTF-8.
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, 'reconfigure'):
            stream.reconfigure(encoding='utf-8', errors='replace')
    argv = sys.argv[1:] if argv is None else argv
    try:
        args = parse_args(argv)
    except SystemExit as exit_:
        if exit_.code not in (0, None):
            print('\nPACKAGING FAILED: invalid arguments (--channel public|playtest is required)',
                  file=sys.stderr, flush=True)
        raise
    try:
        if args.command == 'check-diagnostics':
            return check_diagnostics_dir(args)
        if args.command == 'package-existing':
            return package_existing(args)
        return package(args) if args.command == 'package' else verify(args)
    except PackagingError as error:
        print('\nPACKAGING FAILED: %s' % error, file=sys.stderr, flush=True)
        return 1
    except KeyboardInterrupt:
        print('\nPACKAGING FAILED: interrupted', file=sys.stderr, flush=True)
        return 130
    except Exception as error:  # an unexpected bug is still a loud failure
        import traceback
        traceback.print_exc()
        print('\nPACKAGING FAILED: %s: %s' % (type(error).__name__, error), file=sys.stderr, flush=True)
        return 1


if __name__ == '__main__':
    sys.exit(main())
