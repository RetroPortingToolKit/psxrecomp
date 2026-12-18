#include "speedrun.h"
#include "mod_plugins.h"
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include "host_osd.h"
#include "playtest_diagnostic_paths.h"
#include "replay_session.h"
#include <cstring>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <stdexcept>

char speedrun_input_path[4096]{};
int speedrun_playback;
int speedrun_show_inputs;
namespace {
std::filesystem::path folder;
std::ofstream activity;
bool failed;
SpeedrunSample last{};
uint32_t released;
SpeedrunBadge badge{};
}

static std::atomic_bool interpolate{false};
int speedrun_interpolate() { return interpolate.load(std::memory_order_relaxed); }
void speedrun_reset_display() { interpolate = false; }

static void use_resolution() {
    char value[16];
    if (psx_mod_current_option_value("height", value, sizeof value))
        psx_mod_set_internal_resolution((uint32_t)std::atoi(value));
}
static void use_interpolation() { interpolate = true; }
PSX_MOD_CONSTRUCTOR(register_speedrun_display) {
    psx_mod_register_activation_plugin("psx.speedrun.resolution", use_resolution);
    psx_mod_register_activation_plugin("psx.speedrun.interpolation", use_interpolation);
}

void speedrun_begin() {
    folder.clear();
    badge = {};
    if (activity.is_open()) activity.close();
    activity.clear();
    failed = false;
    last = {};
    released = 0;
    speedrun_playback = 0;
}

const std::filesystem::path& speedrun_directory() {
    if (!folder.empty()) return folder;
    auto root = psx_playtest_diagnostic_application_directory() / "saves" / "diagnostics";
    std::filesystem::create_directories(root);
    std::time_t now = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%SZ", &utc);
    const auto prefix = std::string(speedrun_playback ? "review-" : "run-") + stamp;
    for (unsigned n = 0; ; ++n) {
        auto path = root / (prefix + (n ? "-" + std::to_string(n) : ""));
        if (!std::filesystem::create_directory(path)) continue;
        folder = path;
        break;
    }
    return folder;
}

void speedrun_failure(const char *reason) {
    if (!failed) std::fprintf(stderr, "speedrun: %s\n", reason);
    failed = true;
}

int speedrun_badge_visible() { return badge.pixels != nullptr; }

int speedrun_badge_image(const uint32_t **pixels, int *w, int *h) {
    *pixels = badge.pixels;
    *w = badge.w;
    *h = badge.h;
    return *pixels != nullptr;
}

// Inset from the active 4:3 picture, including in pillarboxed windows.
void speedrun_badge_rect(int width, int height, int w, int h, int rect[4]) {
    const int cw = std::min(width, height * 4 / 3);
    const int ch = std::min(height, width * 3 / 4);
    // Four fifths of the menu text size, clear of the upper-right edge.
    rect[2] = w * cw * 4 / (364 * 5);
    rect[3] = h * ch * 4 / (224 * 5);
    rect[0] = (width + cw) / 2 - rect[2] - cw / 32;
    rect[1] = (height - ch) / 2 + ch / 24;
}

void speedrun_tick(uint32_t sequence, uint16_t buttons) {
    SpeedrunSample current{};
    speedrun_sample(&current);
    if (!speedrun_playback && sequence > 1 && replay_session_state() != REPLAY_RECORDING)
        speedrun_failure("playable recording stopped");
    if (!speedrun_playback && !failed) {
        // Preserve guest-frame observations, including stationary time.
        // Count Cross (the default Cancel binding), never infer a remap.
        if (!activity.is_open()) {
            activity.open(speedrun_directory() / "movement.csv");
            activity << "sequence,field,step_id,fraction,cross_down,cross_up_vblanks,step_advanced\n";
        }
        bool same = current.field && last.field && current.field_id == last.field_id;
        bool down = !(buttons & 0x4000);
        released = (!current.field || down) ? 0 : (same ? released + 1 : 1);
        if (current.field) {
            bool advance = same && uint8_t(current.step_id - last.step_id) == 2;
            activity << sequence << ',' << current.field_id << ',' << unsigned(current.step_id)
                     << ',' << unsigned(current.fraction) << ',' << down << ',' << released
                     << ',' << advance << '\n';
        }
        last = current;
        if (!activity) speedrun_failure("cannot write movement.csv");
    }
    const char *line = nullptr;
    if (failed) line = "RECORDING ERROR - RUN INCOMPLETE";
    else if (speedrun_playback) line = "PLAYBACK";
    if (!current.title) badge = {};
    else if (!badge.pixels) badge = speedrun_title_badge();
    host_osd_set_run_label(line);
}
