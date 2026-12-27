"""The end of an unattended capture saves a running replay recording.

Compiles the branch of the vblank handler that ends the run (main.cpp) against
stubs that log the calls it makes.
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

STUBS = r'''
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
typedef enum { REPLAY_IDLE, REPLAY_ARMING, REPLAY_RECORDING, REPLAY_PLAYING } ReplayState;
static ReplayState state;
static bool finished;
static char calls[64];
static int psx_capture_vblank(void) { return finished; }
static ReplayState replay_session_state(void) { return state; }
static void replay_session_checkpoint_at_boundary(void) { strcat(calls, "C"); }
static void replay_frontend_shutdown(void) { strcat(calls, "S"); }
static void replay_exit(int status, const char *origin) {
    strcat(calls, !status && !strcmp(origin, "capture-complete") ? "X" : "?");
}
static void handler(void) {
'''
MAIN = r'''
}
int main(void) {
    static const struct { bool finished; ReplayState state; const char *want; } cases[] = {
        { true, REPLAY_RECORDING, "CSX" },   /* last frame kept, file written, then exit */
        { true, REPLAY_IDLE, "X" },
        { true, REPLAY_PLAYING, "X" },       /* playback reports its own verdict */
        { false, REPLAY_RECORDING, "" },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        finished = cases[i].finished; state = cases[i].state; calls[0] = 0;
        handler();
        if (strcmp(calls, cases[i].want)) {
            fprintf(stderr, "case %u: calls \"%s\", expected \"%s\"\n", i, calls, cases[i].want);
            return 1;
        }
    }
    puts("PASS: a capture that ends saves the running replay recording");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', required=True)
    args = parser.parse_args()
    source = (Path(__file__).resolve().parents[1] / 'src/main.cpp').read_text(encoding='utf-8')
    start = source.index('    if (psx_capture_vblank()) {')
    block = source[start:source.index('\n    }\n', start) + 7]
    with tempfile.TemporaryDirectory(prefix='psx-capture-exit-') as directory:
        path, program = Path(directory) / 'exit.c', Path(directory) / 'exit.exe'
        path.write_text(STUBS + block + MAIN, encoding='utf-8')
        subprocess.run([args.cc, '-std=c11', '-Wall', '-Wno-unused-function', str(path),
                        '-o', str(program)], check=True)
        raise SystemExit(subprocess.run([str(program)]).returncode)


if __name__ == '__main__':
    main()
