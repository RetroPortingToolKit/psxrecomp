// Visual Remix end to end through the real mod runtime: a data-only package
// on disk, the player's switch in state.toml, commit, plugin activation.
//
// Built twice. With the adapter (psx_remix.c + mod_builtin_visual_remix.c and
// the public sample core): disabled is nothing, enabled is active, disabled
// again is inactive, a netplay match never gets one. Without the adapter
// (PSX_REMIX_TEST_ABSENT): an enabled remix package is refused before launch,
// not silently ignored.
#include "mod_runtime.h"
#include "mod_packages.h"
#include "mod_plugins.h"
#include "psx_sha256.h"

#include "gpu.h"
#include "cpu_state.h"
#include "psx_lobby_client.h"
#include "gpu_hd_textures.h"

#ifndef PSX_REMIX_TEST_ABSENT
#include "psx_remix.h"
#endif

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

/* The host around mod_runtime.cpp: guest RAM only, no renderer, no devices. */
static std::array<uint8_t, 2 * 1024 * 1024> ram;
static int test_netplay_active = 0;
extern "C" int psx_netplay_active(void) { return test_netplay_active; }
extern "C" int psx_mod_local_view_scope(void) { return 0; }
extern "C" const PsxLobbyMatchCaps* psx_lobby_match_caps(void) { return nullptr; }
extern "C" void gpu_hd_textures_shutdown(void) {}
extern "C" void gpu_hd_textures_set_fallback(const char*) {}
extern "C" int gpu_hd_textures_active(void) { return 0; }
extern "C" int gpu_hd_textures_configure(const char*, int, int, char*, size_t) { return 0; }
extern "C" void gpu_hd_textures_get_diag(GpuHdTextureDiag* out) { *out = {}; }
extern "C" void gpu_hd_textures_set_dump_enabled(int) {}
extern "C" int gpu_hd_textures_reload(char*, size_t) { return 0; }
extern "C" int gpu_hd_textures_validate_install(const char*, const char*, char*, size_t,
                                                char*, size_t) { return 0; }
extern "C" {
uint64_t psx_cycle_count = 0, psx_next_service_cycle = 0;
int psx_in_device_service = 0, g_event_step_conservative = 0, g_ls_replay_active = 0;
uint32_t g_psx_cyc_batch = 0, g_psx_cyc_batch_limit = 0;
int g_psx_render_pass_active = 0;
void psx_devices_service_to_now(void) { std::abort(); }
void psx_advance_cycles_slow(uint32_t) { std::abort(); }
void psx_dispatch_call(CPUState*, uint32_t, uint32_t) { std::abort(); }
void spu_set_pcm_overlay(PSXModPCMCallback callback) { if (callback) std::abort(); }
}
extern "C" uint32_t psx_peek_word_untraced(uint32_t address) {
    uint32_t value;
    std::memcpy(&value, ram.data() + (address & 0x1ffffcu), sizeof value);
    return value;
}
extern "C" uint8_t psx_read_byte(uint32_t address) { return ram[address & 0x1fffffu]; }
extern "C" void psx_write_byte(uint32_t address, uint8_t value) { ram[address & 0x1fffffu] = value; }
extern "C" int psx_peek_word(uint32_t address, uint32_t* out) {
    *out = psx_peek_word_untraced(address);
    return 1;
}
extern "C" uint16_t psx_read_half(uint32_t address) {
    const uint32_t offset = address & 0x1ffffeu;
    return (uint16_t)(ram[offset] | ((uint16_t)ram[offset + 1] << 8));
}
extern "C" void psx_write_half(uint32_t address, uint16_t value) {
    const uint32_t offset = address & 0x1ffffeu;
    ram[offset] = (uint8_t)value;
    ram[offset + 1] = (uint8_t)(value >> 8);
}
extern "C" uint32_t psx_read_word(uint32_t address) { return psx_peek_word_untraced(address); }
extern "C" void psx_write_word(uint32_t address, uint32_t value) {
    std::memcpy(ram.data() + (address & 0x1ffffcu), &value, sizeof value);
}
extern "C" uint8_t psx_host_read_byte(uint32_t a) { return psx_read_byte(a); }
extern "C" uint16_t psx_host_read_half(uint32_t a) { return psx_read_half(a); }
extern "C" uint32_t psx_host_read_word(uint32_t a) { return psx_read_word(a); }
extern "C" void psx_host_write_byte(uint32_t a, uint8_t v) { psx_write_byte(a, v); }
extern "C" void psx_host_write_half(uint32_t a, uint16_t v) { psx_write_half(a, v); }
extern "C" void psx_host_write_word(uint32_t a, uint32_t v) { psx_write_word(a, v); }
extern "C" uint32_t psx_mod_memory_alloc(uint32_t, uint32_t) { return 0; }
extern "C" uint32_t psx_mod_gpu_dma_memory_alloc(uint32_t, uint32_t) { return 0; }
extern "C" void psx_ram_reset_size_request(void) {}
extern "C" {
uint32_t g_psx_ram_size = 0x200000u;
uint32_t g_psx_ram_mask = 0x1fffffu;
}
extern "C" void psx_projection_reset_session(void) {}
extern "C" int psx_ws_x_margin(void) { return 0; }
extern "C" int psx_mod_set_fixed_display_aspect(uint32_t, uint32_t) { return 1; }
extern "C" void gpu_get_display_info(GpuDisplayInfo* out) { *out = {}; }
extern "C" void dirty_ram_mark_executable_range(uint32_t, uint32_t) {}
extern "C" int fntrace_is_game_started(void) { return 1; }
extern "C" void gpu_ws_set_native_scene_predicate(int (*)(void)) {}
extern "C" void gpu_ws_set_edge_stretch(int) {}
extern "C" void gpu_ws_tag_hud_primitive(uint32_t, int) {}
extern "C" void gpu_ws_tag_hud_prim_projected(uint32_t, int) {}
extern "C" void gpu_ws_set_gte_sxy_tracking(int) {}
extern "C" int gpu_ws_gte_sxy_recent(int32_t, int32_t) { return 0; }
extern "C" void gpu_ws_set_shutter_open(uint32_t) {}
extern "C" uint32_t gpu_ws_shutter_open(void) { return 65536u; }
extern "C" void gpu_ws_set_fixed_frame(int) {}
extern "C" void gpu_ws_tag_world_primitive(uint32_t, int) {}
extern "C" void gpu_ws_tag_world_primitive_layer(uint32_t, unsigned) {}
extern "C" void gpu_ws_set_adaptive_backdrop_preload(int) {}
extern "C" int gpu_ws_configured_x_reveal(void) { return 0; }
extern "C" void gpu_ws_set_manual_view_anchor(int, int) {}
extern "C" void gpu_ws_set_view_reveal(int, int32_t, int32_t) {}
extern "C" int gpu_ws_view_reveal(int32_t*, int32_t*) { return 0; }
extern "C" void gpu_ws_tag_hud_prim(uint32_t, int) {}
extern "C" void gpu_ws_tag_screen_mask_quad(uint32_t) {}
extern "C" void gpu_ws_tag_reveal_edge_quad(uint32_t, int) {}
extern "C" void gpu_ws_tag_radial_screen_mask_quad(uint32_t, float) {}
extern "C" void gpu_ws_tag_feedback_rect(uint32_t) {}

static int failures;
static void check(bool value, const char* message) {
    if (!value) {
        std::cout << "FAIL: " << message << std::endl;   /* stderr is the captured log */
        failures++;
    }
}

static void write_text(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

static std::string g_log_file;
static std::string log_text() {
    std::fflush(stderr);
    std::ifstream in(g_log_file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
static size_t count_of(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

static constexpr char kGameId[] = "example-game-us";
static constexpr char kPlugin[] = "psxrecomp.visual_remix";

/* A data-only package: a manifest that names the trusted plugin, and the
 * public sample remix.json beside it. `netplay` adds the manifest key a
 * presentation mod would use to stay on in a match. */
static void write_package(const fs::path& mods, const std::string& id, bool netplay) {
    const fs::path dir = mods / "bundled" / id / "1.0.0";
    write_text(dir / "manifest.toml",
        "format_version = 11\n"
        "id = \"" + id + "\"\nversion = \"1.0.0\"\nname = \"Example Remix\"\n"
        "author = \"psxrecomp\"\ndescription = \"Data-only Visual Remix package.\"\n"
        "license = \"MIT\"\nresolver = \"declarative\"\nsave_compatibility = \"shared\"\n"
        "[[target]]\ngame_id = \"*\"\n"
        "[[feature]]\nid = \"visual-remix\"\nname = \"Visual Remix\"\n"
        "group = \"Visual\"\ndefault_enabled = false\n"
        "[[plugin]]\nfeature = \"visual-remix\"\nid = \"" + std::string(kPlugin) + "\"\n" +
        (netplay ? "netplay = \"host_only\"\n" : ""));
    std::error_code ec;
    fs::copy_file(fs::path(RRMX_TEST_EXAMPLES_DIR) / "sample-remix-pack" / "remix.json",
                  dir / "remix.json", fs::copy_options::overwrite_existing, ec);
    check(!ec, "copy the sample remix.json");
}

static void write_state(const fs::path& mods, const std::string& id, bool enabled) {
    write_text(mods / "state.toml",
        "format_version = 2\n"
        "[[feature]]\npackage_id = \"" + id + "\"\nid = \"visual-remix\"\nenabled = " +
        (enabled ? "true\n" : "false\n"));
}

int main() {
    const fs::path sandbox = fs::temp_directory_path() /
#ifdef PSX_REMIX_TEST_ABSENT
        "psx_visual_remix_mods_absent_test";
#else
        "psx_visual_remix_mods_test";
#endif
    fs::remove_all(sandbox);
    const fs::path mods = sandbox / "mods";
    g_log_file = (sandbox / "stderr.txt").string();
    fs::create_directories(sandbox);
    write_package(mods, "example.remix", false);
    std::string error;

#ifdef PSX_REMIX_TEST_ABSENT
    /* This executable has no adapter, so nothing registered the plugin id. */
    write_state(mods, "example.remix", false);
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit({}, &error), "an installed, disabled package is fine");
    write_state(mods, "example.remix", true);
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    error.clear();
    check(!PSXRecompV4::mod_runtime_commit({}, &error),
          "an enabled remix package is refused by an executable without the adapter");
    check(error.find(kPlugin) != std::string::npos, "the refusal names the missing plugin");
#else
    if (!std::freopen(g_log_file.c_str(), "w", stderr)) return 2;
    const int W = 320, H = 240;
    std::vector<uint32_t> picture(size_t(W) * H, 0xFF336699u);
    int w = 0, h = 0;

    /* Installed but not enabled (the default): nothing happens at all. */
    write_state(mods, "example.remix", false);
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit({}, &error), error.c_str());
    psx_remix_begin_session(0);
    mod_runtime_activate_plugins();
    check(!psx_remix_active(), "a disabled package activates nothing");
    check(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr,
          "a disabled package leaves the picture alone");
    check(count_of(log_text(), "[psx_remix]") == 0, "a disabled package logs nothing");
    char text[64] = "x";
    check(!psx_mod_current_package_root(text, sizeof text) && text[0] == '\0' &&
              !psx_mod_current_game_id(text, sizeof text),
          "the package accessors answer only inside a plugin callback");

    /* Enabled: activates from the committed package's own root. */
    write_state(mods, "example.remix", true);
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit({}, &error), error.c_str());
    psx_remix_begin_session(0);
    mod_runtime_activate_plugins();
    check(psx_remix_active(), "an enabled package activates the remix");
    check(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) != nullptr &&
              w == W * 2 && h == H * 2,
          "the sample pack doubles the picture");
    check(count_of(log_text(), "[psx_remix]") == 0, "a working package logs nothing");

    /* The next session start activates it again, once. */
    psx_remix_begin_session(0);
    check(!psx_remix_active(), "a session start drops the last session's remix");
    mod_runtime_activate_plugins();
    check(psx_remix_active(), "the plan activates it again");

    /* Disabled again: the session reset clears it and nothing re-activates. */
    write_state(mods, "example.remix", false);
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit({}, &error), error.c_str());
    mod_runtime_activate_plugins();   /* the reset callback alone must clear it */
    check(!psx_remix_active(), "a disabled package ends the remix");
    check(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr,
          "the picture is stock again");

    /* A pack made for another game is refused by the core: one line. */
    write_state(mods, "example.remix", true);
    check(PSXRecompV4::mod_runtime_initialize(mods, "another-game", 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit({}, &error), error.c_str());
    psx_remix_begin_session(0);
    mod_runtime_activate_plugins();
    check(!psx_remix_active(), "a pack for another game stays off");
    check(count_of(log_text(), "[psx_remix] package disabled: ") == 1 &&
              count_of(log_text(), "[psx_remix]") == 1,
          "a refused pack logs one line");

    /* Netplay. A plain package is cleared with the rest of the plan. */
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit_netplay_view({}, &error), error.c_str());
    psx_remix_begin_session(1);
    mod_runtime_activate_plugins();
    check(!psx_remix_active(), "a match clears a plain remix package");
    check(count_of(log_text(), "[psx_remix]") == 1, "a cleared package logs nothing");

    /* A package that asks to stay on in a match reaches the plugin, and the
     * adapter itself refuses. */
    write_package(mods, "example.remix", true);
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit_netplay_view({}, &error), error.c_str());
    psx_remix_begin_session(1);
    mod_runtime_activate_plugins();
    check(!psx_remix_active(), "a remix is never active in a match");
    check(count_of(log_text(), "[psx_remix] Visual Remix is off in netplay. Running normally.\n") == 1,
          "the refusal is logged once");
    check(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr,
          "the match shows the stock picture");
    /* The same package offline is active as usual. */
    check(PSXRecompV4::mod_runtime_clear_for_netplay(&error), error.c_str());
    check(PSXRecompV4::mod_runtime_initialize(mods, kGameId, 0x80002000u, {}, &error),
          error.c_str());
    check(PSXRecompV4::mod_runtime_commit({}, &error), error.c_str());
    psx_remix_begin_session(0);
    mod_runtime_activate_plugins();
    check(psx_remix_active(), "offline the same package is active");
    /* A match that starts while a remix is still up shows the stock picture. */
    test_netplay_active = 1;
    check(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr,
          "no remixed picture while a match runs");
    test_netplay_active = 0;
    psx_remix_shutdown();
    check(!psx_remix_active(), "shutdown ends the remix");
#endif

    std::fflush(stderr);
    std::error_code ec;
    if (!failures) fs::remove_all(sandbox, ec);
    if (failures) {
        std::cout << failures << " failure(s), log: " << g_log_file << "\n";
        return 1;
    }
    std::cout << "visual_remix_mods_test: ok\n";
    return 0;
}
