"""The in-game menu's launcher-Settings callbacks run on a provider's draw
thread while the game runs: they must not write runtime state (psxrecomp#674
review P1).

settings_get reads only the main-thread snapshot (mh_video_get), and the
menu's game info reads no live video globals. Neither offers recomp-ui's
fixed Internal resolution row: the internal resolution is the runtime's own
player setting (video.internal_resolution), so the Settings view never draws
that row."""
import re
from pathlib import Path
from test_netplay_load_apply_flow import function_body, require

source = (Path(__file__).resolve().parents[1] / "src/main.cpp").read_text(encoding="utf-8")
WRITE = re.compile(r"\bg_\w+\s*(?:\.\w+\s*)?(?:=(?!=)|\+\+|--|\+=|-=)")
STATEFUL = ("psx_video_current", "psx_sdl_display_pixel_height",
            "session_host_look", "session_internal_resolution", "psx_host_enh_")

for sig in ("void mh_launcher_settings_get(RecompLauncherCSettings* out)",
            "void mh_launcher_game_info(RecompLauncherCGameInfo* out)"):
    body = function_body(source, sig)
    m = WRITE.search(body)
    require(m is None, f"{sig}: writes runtime state ({m.group(0) if m else ''})")
    for name in STATEFUL:
        require(name not in body, f"{sig}: calls {name}")

gi = function_body(source, "void mh_launcher_game_info(RecompLauncherCGameInfo* out)")
require("internal_resolution" not in gi,
        "menu game info offers no fixed Internal resolution row")
require("psx_launcher_hide_mod_owned_rows(&gi);" in gi,
        "menu game info clears recomp-ui's fixed rows, Internal resolution included")
ls_get = function_body(source, "void mh_launcher_settings_get(RecompLauncherCSettings* out)")
require("internal_resolution" not in ls_get and "supersample" not in ls_get,
        "settings_get hands the Settings view no internal resolution")
print("menu launcher callbacks: draw-thread safe PASS")

# The provider may run on the draw thread. The look rows are player
# settings (settings.toml): they read the file at session start and save it on
# the main thread, never from a provider call, and a row without the file
# (no launcher build) is refused rather than posting an edit nobody saves.
FILE_IO = ("load_user_settings", "save_user_settings", "ovl_look_posted_reset", "ovl_look_save(")
for sig in ("int ovl_look_get(int setting, bool launcher, int* out)",
            "int ovl_look_set(int setting, bool launcher, int value)",
            "int mh_session_enabled(int setting)"):
    body = function_body(source, sig)
    require("ovl_look_available(setting)" in body,
            f"{sig}: missing settings.toml availability refusal")
    for name in FILE_IO:
        require(name not in body, f"{sig}: draw thread must not call {name}")
for sig in ("void ovl_look_posted_reset(void)", "void ovl_look_save(void)"):
    body = function_body(source, sig)
    require("load_user_settings" in body, f"{sig}: reads settings.toml on the main thread")
service = function_body(source, "static void host_pause_service(void) {")
require(0 <= service.find("psx_video_apply_live(&video)") < service.find("ovl_look_save()"),
        "look rows save after the menu's video change, so the row's own resolution id stays")
print("menu look rows: settings.toml on the main thread PASS")
