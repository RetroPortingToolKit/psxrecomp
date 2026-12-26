"""Start a packaged player in netplay mode and read its own admission answer.

The engine refuses online play when a title's host simulation catalog does not
name the exact build that runs (docs/NETPLAY.md). A build therefore can pass
every other release check and still refuse every match. This check asks the
finished package: it is started hidden, as one player of a two-player session,
and prints either that it waits for the other player or why it refuses.

There is no time limit. The check ends when the program answers or exits.
"""
from __future__ import annotations

import collections
import os
from pathlib import Path
import re
import signal
import socket
import subprocess

# Printed by runtime/src/main.cpp; tools/tests/test_netplay_admission.py keeps
# these two in step with it.
ADMITTED = 'psxrecomp: netplay waiting for peer'
REFUSED = re.compile(r'psxrecomp: netplay refused(?:: | \u2014 )(.*)')
OFFER = re.compile(r'psxrecomp: host offer (profile=\S+ revision=\S+)')

CREATE_NO_WINDOW = 0x08000000
# Nothing from the packager's own shell may select a renderer, profile, mod,
# transport or window for the player build under test.
PRIVATE_PREFIXES = ('PSX_', 'PSXRECOMP_', 'LNG_', 'RNET_', 'RECOMP_', 'SDL_', 'SDL3_', 'GCOV_',
                    'LLVM_PROFILE_', 'LD_', 'APPIMAGE', 'APPDIR', 'ARGV0', 'OWD')


class NotAdmitted(Exception):
    """The program refused netplay, or exited without an answer."""


def environment(private, platform, *, base=None, strip=(), extra=None):
    """A player's environment: no developer variables, private writable folders."""
    private = Path(private)
    prefixes = tuple(p.upper() for p in PRIVATE_PREFIXES + tuple(strip))
    env = {key: value for key, value in (os.environ if base is None else base).items()
           if not key.upper().startswith(prefixes)}
    folders = dict(TEMP='temp', TMP='temp', TMPDIR='temp', HOME='home', APPDATA='userdata',
                   LOCALAPPDATA='userdata', XDG_DATA_HOME='userdata', XDG_CONFIG_HOME='userdata',
                   XDG_CACHE_HOME='userdata', XDG_STATE_HOME='userdata')
    for key, name in folders.items():
        (private / name).mkdir(parents=True, exist_ok=True)
        env[key] = str(private / name)
    env.update(PSX_HIDDEN_WINDOW='1', LNG_TEST_HIDDEN='1', PSX_NET_MODE='delay', PSX_NET_TRANSPORT='lan',
               SDL_AUDIODRIVER='dummy', SDL_AUDIO_DRIVER='dummy')
    if platform == 'windows':
        root = env.get('SystemRoot') or env.get('SYSTEMROOT') or r'C:\Windows'
        env['PATH'] = root + r'\System32;' + root   # no toolchain DLLs from the packager's PATH
    else:
        # No display server is needed or used, so no window can appear.
        env.update(SDL_VIDEODRIVER='offscreen', SDL_VIDEO_DRIVER='offscreen')
        env.pop('DISPLAY', None)
        env.pop('WAYLAND_DISPLAY', None)
    env.update(extra or {})
    return env


def arguments(disc, bind, peer):
    """One player of a direct session. The addresses are names, not numbers:
    a numeric 127.0.0.1 pair would also admit loopback-only lab profiles, which
    no player can use."""
    return ['--hidden-window', '--no-launcher', '--disc', str(disc), '--netplay',
            '--net-slot', '0', '--net-input-player', '0',
            '--net-bind', 'localhost:%d' % bind, '--net-peer', 'localhost:%d' % peer,
            '--net-delay', '2', '--net-session-id', '1']


def reserve():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(('127.0.0.1', 0))
    return sock, sock.getsockname()[1]


def exit_text(code):
    if code is not None and code < 0:
        try:
            return 'signal ' + signal.Signals(-code).name
        except ValueError:
            pass
    return 'exit code %s' % (hex(code) if code is not None and code > 255 else code)


def check(command, disc, *, cwd, env, tail=12):
    """Return the offered profile when `command` admits netplay, else raise
    NotAdmitted with the program's own words."""
    peer_socket, peer = reserve()   # held: no other program can answer as the peer
    own_socket, bind = reserve()
    own_socket.close()
    kwargs = dict(cwd=str(cwd), env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                  stderr=subprocess.STDOUT)
    if os.name == 'nt':
        kwargs['creationflags'] = CREATE_NO_WINDOW
    process = None
    recent = collections.deque(maxlen=tail)
    offer = None
    try:
        process = subprocess.Popen([str(c) for c in command] + arguments(disc, bind, peer), **kwargs)
        for raw in process.stdout:
            line = raw.decode('utf-8', 'replace').rstrip()
            if line:
                recent.append(line)
            found = OFFER.search(line)
            if found:
                offer = found.group(1)
            found = REFUSED.search(line)
            if found:
                raise NotAdmitted('netplay refused: ' + found.group(1))
            if ADMITTED in line:
                return offer or 'no host profile reported'
        raise NotAdmitted('the program ended (%s) without admitting or refusing netplay; last output:\n    %s'
                          % (exit_text(process.wait()), '\n    '.join(recent) or '(none)'))
    except OSError as error:
        raise NotAdmitted('cannot start %s (%s)' % (command[0], error)) from error
    finally:
        # The answer is in; this private copy has nothing left to do.
        if process is not None:
            if process.poll() is None:
                process.kill()
            process.stdout.close()
            process.wait()
        peer_socket.close()
