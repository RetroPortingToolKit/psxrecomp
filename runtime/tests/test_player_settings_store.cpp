/* The saved player settings over the title's own values, in a build without
 * RECOMP_LAUNCHER (the in-game menu of such a build shows and saves them). */
#ifdef RECOMP_LAUNCHER
#error "this test covers the build without the launcher"
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "config_loader.h"
#include "player_settings.h"
#include "psx_path_utf8.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include "../src/player_settings_store.inc"

int main() {
    const auto path = std::filesystem::temp_directory_path() /
        ("player-settings-store-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".toml");
    struct Cleanup { std::filesystem::path p; ~Cleanup() { std::error_code ec; std::filesystem::remove(p, ec); } } cleanup{path};
    const std::map<std::string, std::string> title = {
        {"video.internal_resolution", "4x"}, {"video.scanlines", "false"},
        {"video.texture_filtering", "bilinear"}, {"video.fov_scale", "1"}};

    /* No settings.toml: the title's values. */
    player_settings_configure(path, title);
    assert(s_player_setting_values == title);

    /* Saved values win, invalid ones do not. */
    { std::ofstream f(path); f << "settings_format = 2\n[video]\nscanlines = true\nfov_scale = 1.5\ntexture_filtering = \"wrong\"\n"; }
    player_settings_configure(path, title);
    assert(s_player_setting_values.at("video.scanlines") == "true");
    assert(s_player_setting_values.at("video.fov_scale") == "1.5");
    assert(s_player_setting_values.at("video.texture_filtering") == "bilinear");
    assert(s_player_setting_values.at("video.internal_resolution") == "4x");
    std::puts("player settings store: title values and saved choices without the launcher PASS");
}
