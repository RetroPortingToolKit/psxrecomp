"""PSX_X_DEBUG_PAUSE=1: step sets buttons, waits for its frames, and stays off otherwise."""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--runtime', required=True, type=Path)
parser.add_argument('--bios', required=True, type=Path)
parser.add_argument('--scratch', required=True, type=Path)
args = parser.parse_args()


def free_port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]


def run(folder, exe, pause, check):
    port = free_port()

    def request(cmd, **fields):
        with socket.create_connection(('127.0.0.1', port)) as s:
            s.settimeout(40)
            s.sendall(json.dumps({'id': 7, 'cmd': cmd, **fields}).encode() + b'\n')
            return json.loads(s.makefile('rb').readline())

    env = dict(os.environ, SDL_AUDIODRIVER='dummy', SDL_AUDIO_DRIVER='dummy',
               PSX_VOLUME='0', PSX_DEBUG_SERVER='1', TEMP=str(folder), TMP=str(folder))
    env.pop('PSX_X_DEBUG_PAUSE', None)
    if pause:
        env['PSX_X_DEBUG_PAUSE'] = '1'
    proc = subprocess.Popen(
        [exe, '--hidden-window', '--renderer', 'software', '--bios', args.bios.resolve(),
         '--debug-port', str(port), '--memcard-dir', folder / 'saves'],
        cwd=folder, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    try:
        deadline = time.monotonic() + 30
        while True:
            try:
                if request('frame')['frame'] > 5:
                    break
            except OSError:
                pass
            assert proc.poll() is None, 'runtime exited'
            assert time.monotonic() < deadline, 'runtime did not start'
            time.sleep(0.05)
        check(request)
    finally:
        proc.kill()
        proc.wait()


def paused(request):
    assert request('pause')['ok']
    time.sleep(0.1)
    start = request('frame')['frame']
    time.sleep(0.1)
    assert request('frame')['frame'] == start, 'not paused'

    for frames in (1, 5, 1):
        reply = request('step', frames=frames, wait=True)
        start += frames
        assert reply == {'id': 7, 'ok': True, 'frames': frames, 'frame': start}, reply
        assert request('frame')['frame'] == start

    # Buttons reach the pad in the stepped frame and hold until changed.
    for buttons in (0xBFFF, 0xFFFF):
        start += 1
        assert request('step', buttons=f'0x{buttons:04X}', wait=True)['frame'] == start
        assert int(str(request('pad_status')['pad']), 0) == buttons
    start += 1
    request('step', buttons='0xBFFF', wait=True)
    start += 1
    request('step', wait=True)
    assert int(str(request('pad_status')['pad']), 0) == 0xBFFF

    # A rejected request does not step.
    assert not request('step', frames=0, wait=True)['ok']
    assert not request('step', buttons='0xFFFF', port=99, wait=True)['ok']
    assert request('frame')['frame'] == start

    # Without wait the reply comes at once, with the frame it started from.
    assert request('step', frames=3)['frame'] == start
    deadline = time.monotonic() + 10
    while request('frame')['frame'] != start + 3:
        assert time.monotonic() < deadline
    assert request('continue')['ok']
    assert request('step', frames=2, wait=True)['ok'], 'step while running'


def disabled(request):
    for cmd in ('pause', 'step', 'continue'):
        reply = request(cmd, wait=True, buttons='0xBFFF')
        assert not reply['ok'] and 'removed' in reply['error'], reply
    first = request('frame')['frame']
    time.sleep(0.5)
    assert request('frame')['frame'] > first


with tempfile.TemporaryDirectory(dir=args.scratch) as tmp:
    folder = Path(tmp)
    exe = folder / args.runtime.name
    shutil.copy2(args.runtime, exe)
    (folder / 'bios').mkdir()
    shutil.copy2(args.bios, folder / 'bios/openbios.bin')
    run(folder, exe, True, paused)
    run(folder, exe, False, disabled)
print('debug step: buttons, wait, rejected requests and disabled gate PASS')
