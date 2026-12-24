"""present_shot completes while TCP turbo is on.

Turbo skips presentation, so a staged capture used to wait forever. Boots
OpenBIOS in a hidden window: no disc, user settings or native saves are used.
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser()
parser.add_argument('--runtime', type=Path, required=True)
parser.add_argument('--bios', type=Path, required=True)
parser.add_argument('--scratch', type=Path, required=True)
args = parser.parse_args()


def request(port, cmd, **fields):
    with socket.create_connection(('127.0.0.1', port), timeout=20) as sock:
        sock.sendall(json.dumps({'id': 1, 'cmd': cmd, **fields}).encode() + b'\n')
        reply = json.loads(sock.makefile('rb').readline())
    assert reply['ok'], (cmd, reply)
    return reply


def wait_for(what, check, proc, seconds=30):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        assert proc.poll() is None, (what, 'runtime exited', proc.returncode)
        try:
            value = check()
        except OSError:
            value = None
        if value:
            return value
        time.sleep(0.05)
    raise AssertionError('timed out: ' + what)


def capture(port, proc, folder, name):
    path = folder / (name + '.png')
    before = request(port, 'present_shot_seq')['seq']
    request(port, 'present_shot', path=path.as_posix())

    def done():
        reply = request(port, 'present_shot_seq')
        return reply if reply['seq'] != before else None
    assert wait_for(name, done, proc)['wrote'] == 1, name
    assert path.read_bytes().startswith(b'\x89PNG'), name


def run(renderer, scratch):
    folder = scratch / renderer
    (folder / 'bios').mkdir(parents=True)
    exe = folder / args.runtime.name
    shutil.copy2(args.runtime, exe)
    shutil.copy2(args.bios, folder / 'bios/openbios.bin')
    env = dict(os.environ, SDL_AUDIODRIVER='dummy', SDL_AUDIO_DRIVER='dummy',
               PSX_VOLUME='0', PSX_DEBUG_SERVER='1', TEMP=str(folder), TMP=str(folder))
    with socket.socket() as reserve:
        reserve.bind(('127.0.0.1', 0))
        port = reserve.getsockname()[1]
    with (folder / 'run.log').open('wb') as log:
        proc = subprocess.Popen(
            [str(exe), '--hidden-window', '--renderer', renderer, '--bios', str(args.bios.resolve()),
             '--debug-port', str(port), '--memcard-dir', str(folder / 'saves')],
            cwd=folder, env=env, stdout=log, stderr=subprocess.STDOUT,
            creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        try:
            wait_for('listener', lambda: request(port, 'ping'), proc)
            capture(port, proc, folder, 'normal')
            request(port, 'turbo', enabled=1)
            capture(port, proc, folder, 'turbo')
            capture(port, proc, folder, 'turbo-again')
            print(f'PASS {renderer}', flush=True)
        finally:
            proc.kill()
            proc.wait()


with tempfile.TemporaryDirectory(prefix='present-shot-turbo-', dir=args.scratch) as directory:
    for name in ('software', 'opengl'):
        run(name, Path(directory))
