#!/usr/bin/env python3
"""The FPS counter is a mod: it drives the existing readout, and a session
without it leaves the readout exactly as the hotkey and PSX_FPS_TELEMETRY had it."""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MAIN = (ROOT / "runtime/src/main.cpp").read_text(encoding="utf-8")


def function(name: str) -> str:
    """The definition of `name`, from its own line to its closing brace."""
    match = re.search(r'^[^\n;]*\b' + name + r'\([^;{]*\)\s*\{.*?^\}\n', MAIN, re.S | re.M)
    assert match, name
    return match.group(0)


parser = argparse.ArgumentParser()
parser.add_argument("--cxx", default="g++")
args = parser.parse_args()

source = r'''
#include <cstdio>
#include <cstdlib>
#include <string>
typedef unsigned long long Uint64;
static int s_fps_telemetry_enabled = -1, s_fps_mod = 0;
static Uint64 s_fps_last_time; static unsigned long long s_fps_last_frame;
static std::string s_fps_base_title, title = "Game", status = "none";
static int window; static int *sdl_window = &window;
static void SDL_SetWindowTitle(int*, const char* t) { title = t; }
static void host_osd_set_status(const char* t) { status = t ? t : "none"; }
static void host_osd_push(const char*, int) {}
''' + function("fps_telemetry_enabled") + function("fps_readout_set") + \
    function("fps_telemetry_toggle") + function("psx_mod_set_fps_counter") + r'''
static int fails;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
static void reading() { s_fps_base_title = "Game"; title = "Game [Game 60 fps]"; status = "Game 60 FPS"; }
int main() {
    CHECK(!fps_telemetry_enabled());                 /* default: off */
    psx_mod_set_fps_counter(0);                      /* every session's reset */
    CHECK(!fps_telemetry_enabled());
    fps_telemetry_toggle(); reading();               /* the hotkey */
    psx_mod_set_fps_counter(0);                      /* next session, mod off */
    CHECK(fps_telemetry_enabled() && status == "Game 60 FPS");
    fps_telemetry_toggle();
    CHECK(!fps_telemetry_enabled() && status == "none" && title == "Game");
    psx_mod_set_fps_counter(1);                      /* the mod */
    CHECK(fps_telemetry_enabled()); reading();
    fps_telemetry_toggle();                          /* hidden for now */
    CHECK(!fps_telemetry_enabled() && status == "none");
    psx_mod_set_fps_counter(0); psx_mod_set_fps_counter(1);   /* next session */
    CHECK(fps_telemetry_enabled()); reading();
    psx_mod_set_fps_counter(0);                      /* mod switched off */
    CHECK(!fps_telemetry_enabled() && status == "none" && title == "Game");
    if (!fails) std::puts("PASS: FPS counter mod");
    return fails != 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    cpp, exe = Path(tmp) / "fps.cpp", Path(tmp) / "fps.exe"
    cpp.write_text(source, encoding="utf-8")
    subprocess.run([args.cxx, "-std=c++17", "-Wall", str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
