#!/usr/bin/env python3
"""Run the production rewind and save-state pause loops with a menu provider
that tracks held pad buttons from SDL events: a button released while a loop
runs must reach the provider, so a later L3 alone does not open the menu as
Select+L3."""
import argparse
from pathlib import Path
import subprocess
import tempfile
from test_netplay_load_apply_flow import function_body

PRELUDE = r"""
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#define PSX_SDL3 1
typedef unsigned short Uint16;
typedef int SDL_Keymod, SDL_Keycode, SDL_Scancode;
enum { SDL_QUIT = 1, SDL_CONTROLLERDEVICEADDED, SDL_CONTROLLERDEVICEREMOVED,
       SDL_KEYDOWN, SDL_KEYUP, SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLERBUTTONUP };
enum { BACK = 4, L3 = 7, EAST = 1 };
struct SDL_Event {
    int type;
    struct { SDL_Keymod mod; SDL_Keycode key; SDL_Scancode scancode; int repeat; } key;
    struct { int which; int button; bool down; } gbutton;
};
void *sdl_window;
bool g_headless;
static SDL_Event queue[8];
static int queued, polled;
bool SDL_PollEvent(SDL_Event *ev) {
    if (polled >= queued) return false;
    *ev = queue[polled++];
    return true;
}
uint32_t SDL_GetTicks() { return 0; }
void SDL_Delay(int) {}
/* The menu provider, as recomp-ui tracks pad buttons (g_pad_held). */
static unsigned held;
static int menu_toggles, presses_seen;
int psx_host_input_sink_dispatch(const void *p) {
    const SDL_Event &e = *static_cast<const SDL_Event *>(p);
    if (e.type != SDL_CONTROLLERBUTTONDOWN && e.type != SDL_CONTROLLERBUTTONUP) return 0;
    const unsigned chord = (1u << BACK) | (1u << L3), before = held;
    if (e.type == SDL_CONTROLLERBUTTONDOWN) held |= 1u << e.gbutton.button;
    else held &= ~(1u << e.gbutton.button);
    if ((held & chord) == chord && (before & chord) != chord) ++menu_toggles;
    return 0;
}
static int psx_local_mouse_event(const SDL_Event &) { return 0; }
void psx_local_mouse_begin(void *, bool) {}
void psx_local_mouse_reset() {}
void jogcon_ffb_neutral_all() {}
void freeze_heartbeat_set_paused(int) {}
void debug_server_poll() {}
void psx_crash_trace_set_exit_origin(const char *) {}
void shutdown_runtime() {}
void refresh_player_devices() {}
void close_controller() {}
void rewind_pause_present() {}
void starvation_watchdog_heartbeat() {}
void savestate_input_guard_arm() {}
enum { HOST_KEYMAP_REWIND };
int host_keymap_match_event(int, int, int, int) { return 0; }
void psx_rewind_toggle() {}
/* Each loop closes once its queued events are drained. */
static bool savestate_menu_open;
static int savestate_menu_is_open(void) { return savestate_menu_open; }
static SDL_Keycode savestate_menu_open_key;
void savestate_menu_handle_key(SDL_Keycode, SDL_Scancode, int, int) {}
void savestate_menu_poll_nav(uint32_t) { if (polled >= queued) savestate_menu_open = false; }
static bool rewind_open;
bool psx_rewind_is_open() { return rewind_open; }
void rewind_poll_nav(uint32_t) { if (polled >= queued) rewind_open = false; }
"""

CHECKS = r"""
static SDL_Event pad(int type, int button) {
    SDL_Event e{};
    e.type = type; e.gbutton.button = button; e.gbutton.down = type == SDL_CONTROLLERBUTTONDOWN;
    return e;
}
static int run(const char *name, void (*loop)(void), bool *open) {
    held = 0; menu_toggles = 0; queued = polled = 0;
    /* Select is down when the loop opens (Select+R1 / Select+R3). */
    SDL_Event select_down = pad(SDL_CONTROLLERBUTTONDOWN, BACK);
    psx_host_input_sink_dispatch(&select_down);
    queue[queued++] = pad(SDL_CONTROLLERBUTTONUP, BACK);    /* released in the loop */
    queue[queued++] = pad(SDL_CONTROLLERBUTTONDOWN, EAST);  /* Circle closes it */
    queue[queued++] = pad(SDL_CONTROLLERBUTTONUP, EAST);
    *open = true;
    loop();
    const unsigned held_after_loop = held;
    const int toggles_in_loop = menu_toggles;
    SDL_Event l3 = pad(SDL_CONTROLLERBUTTONDOWN, L3);
    psx_host_input_sink_dispatch(&l3);
    if (held_after_loop & (1u << BACK)) {
        std::fprintf(stderr, "%s: Select release did not reach the menu provider\n", name);
        return 1;
    }
    if (toggles_in_loop || menu_toggles) {
        std::fprintf(stderr, "%s: L3 alone opened the in-game menu\n", name);
        return 1;
    }
    if (held_after_loop & (1u << EAST)) {
        std::fprintf(stderr, "%s: a press inside the loop reached the provider\n", name);
        return 1;
    }
    std::printf("%s: pad releases reach the menu provider PASS\n", name);
    return 0;
}
int main() {
    int failed = run("rewind pause", rewind_host_pause_loop, &rewind_open);
    failed |= run("save-state pause", savestate_menu_host_pause_loop, &savestate_menu_open);
    return failed;
}
"""

LOOPS = (
    "static void host_pause_forward_pad_release(const SDL_Event& ev)",
    "static void rewind_host_pause_loop(void)",
    "static void savestate_menu_host_pause_loop(void)",
)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx', required=True)
    args = parser.parse_args()
    source = (Path(__file__).resolve().parents[1] / 'src/main.cpp').read_text(encoding='utf-8')
    code = ''
    for signature in LOOPS:
        if signature not in source:
            continue
        code += signature + ' {' + function_body(source, signature) + '}\n'
    with tempfile.TemporaryDirectory() as folder:
        cpp = Path(folder) / 'pause_loop_pad_release.cpp'
        exe = Path(folder) / 'pause_loop_pad_release.exe'
        cpp.write_text(PRELUDE + code + CHECKS, encoding='utf-8')
        subprocess.run([args.cxx, '-std=c++17', str(cpp), '-o', str(exe)], check=True)
        result = subprocess.run([str(exe)], capture_output=True, text=True)
        print(result.stdout.strip())
        if result.returncode:
            raise SystemExit(result.stderr.strip())


if __name__ == '__main__':
    main()
