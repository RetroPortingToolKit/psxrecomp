// All eight controller slots must survive a settings.toml round trip.
#include "config_loader.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>

using namespace PSXRecompV4;

static int failures;

static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        ++failures;
    }
}

int main() {
    const auto path = std::filesystem::temp_directory_path() /
                      ("controller_slots_" + std::to_string(std::random_device{}()) + ".toml");
    const char* devices[] = {
        "keyboard", "none", "gamepad", "mouse", "gamepad",
        "030000004c0500006802000000000000",
        "030000004c0500006802000000000000",
        "030000005e040000ea02000000000000"
    };
    {
        std::ofstream out(path);
        out << "[controller]\n";
        for (int i = 0; i < 8; ++i) {
            const auto key = "p" + std::to_string(i + 1);
            out << key << "_device = \"" << devices[i] << "\"\n"
                << key << "_mode = \"" << (i % 2 ? "digital" : "analog") << "\"\n"
                << key << "_deadzone = " << (1000 + i) << "\n";
        }
    }

    const auto loaded = load_user_settings(path);
    check(!loaded.parse_error, "read eight controller slots");
    check(save_user_settings(path, loaded), "save eight controller slots");
    {
        std::ifstream in(path);
        const std::string text((std::istreambuf_iterator<char>(in)), {});
        for (int i = 6; i <= 8; ++i) {
            const auto key = "p" + std::to_string(i);
            check(text.find(key + "_device") != std::string::npos, "write " + key + "_device");
            check(text.find(key + "_mode") != std::string::npos, "write " + key + "_mode");
            check(text.find(key + "_deadzone") != std::string::npos, "write " + key + "_deadzone");
        }
    }
    if (UserSettings::kMaxControllerPlayers < 8) {
        check(false, "eight settings slots required");
        std::filesystem::remove(path);
        return 1;
    }
    const auto saved = load_user_settings(path);
    check(!saved.parse_error, "reload saved settings");
    for (int i = 0; i < 8; ++i) {
        const auto key = "p" + std::to_string(i + 1);
        check(saved.has_p_device[i] && saved.p_device[i] == devices[i], key + "_device");
        check(saved.has_p_mode[i] && saved.p_mode[i] == (i % 2 ? PAD_MODE_DIGITAL : PAD_MODE_ANALOG),
              key + "_mode");
        check(saved.has_p_deadzone[i] && saved.p_deadzone[i] == 1000 + i, key + "_deadzone");
    }

    // Files written for five players leave the new slots unassigned.
    {
        std::ofstream out(path);
        out << "[controller]\np5_device = \"keyboard\"\ndeadzone = 4200\n";
    }
    const auto old = load_user_settings(path);
    check(!old.parse_error && old.p_device[4] == "keyboard", "legacy p5_device");
    for (int i = 5; i < 8; ++i) {
        check(!old.has_p_device[i] && old.p_device[i] == "none", "unassigned extra slot");
        check(!old.has_p_mode[i] && old.p_mode[i] == PAD_MODE_ANALOG, "default analog mode");
        check(old.has_p_deadzone[i] && old.p_deadzone[i] == 4200, "inherit global deadzone");
    }

    // Per-slot overrides take precedence over legacy settings.
    {
        std::ofstream out(path);
        out << "[controller]\n"
               "deadzone = 4200\n"
               "p6_analog = false\n"
               "p7_analog = false\n"
               "p7_mode = \"analog\"\n"
               "p7_deadzone = 0\n"
               "p8_deadzone = 32767\n";
    }
    const auto legacy = load_user_settings(path);
    check(legacy.has_p_mode[5] && legacy.p_mode[5] == PAD_MODE_DIGITAL, "legacy p6_analog");
    check(legacy.has_p_mode[6] && legacy.p_mode[6] == PAD_MODE_ANALOG, "p7_mode overrides p7_analog");
    check(legacy.p_deadzone[5] == 4200, "global deadzone fills p6");
    check(legacy.p_deadzone[6] == 0 && legacy.p_deadzone[7] == 32767, "explicit limits win");

    // The only configured player may be beyond the original five slots.
    {
        std::ofstream out(path);
        out << "[controller]\np8_device = \"gamepad\"\n";
    }
    const auto single = load_user_settings(path);
    check(save_user_settings(path, single), "save a single high slot");
    const auto sparse = load_user_settings(path);
    check(sparse.has_p_device[7] && sparse.p_device[7] == "gamepad", "p8 alone creates controller section");
    check(!sparse.has_p_deadzone[7] && sparse.p_deadzone[7] == 3277, "default p8 deadzone");
    check(!sparse.has_p_device[0] && sparse.p_device[0] == "keyboard", "default p1");

    std::filesystem::remove(path);
    return failures ? 1 : 0;
}
