#include "psx_path_utf8.h"
#include "host_data_dir.h"
#include "mod_runtime.h"
#include "mod_command_registry.h"
#include "host_launch_timing.h"
#include "host_overlay.h"
#include "cpu_state.h"
#include "spu.h"

#include "disc_path.h"
#include "disc_content_hash.h"
#include "host_file_identity.h"
#include "func_override.h"
#include "host_sha256.h"
#include "iso_reader.h"
#include "mod_disc_read_session.h"
#include "mod_packages.h"
#include "mod_plugins.h"
#include "mod_netplay.h"
#include "mod_immediate.h"
#include "psx_netplay.h"
#include "gpu.h"
#include "gpu_hd_textures.h"
#include "psx_memory.h"
#include "psx_sha256.h"
#include "psx_sha256_file.h"
#include "cpu_state.h"
#include "psx_lobby_client.h"
#include <set>

extern "C" uint32_t host_launch_timing_snapshot(HostLaunchTimingEvent* out,
    uint32_t cap, uint64_t* total, uint64_t* overwritten) {
    return PSXRecompV4::host_launch_timing_ring().snapshot(out, cap, total, overwritten);
}

extern "C" const char* host_launch_timing_stage_name(uint32_t stage) {
    static const char* const names[] = {
        "provider_commit", "runtime_commit", "commit", "disc_hash",
        "prepare_resources", "media_provider", "resolve", "overlay_verify",
        "derived_disc", "save_state", "build_disc_index", "overlay_worker",
        "overlay_join", "plugin_activation", "plugin_callback",
        "provider_netplay_commit"
    };
    return stage < sizeof(names) / sizeof(names[0]) ? names[stage] : "unknown";
}

#if defined(RECOMP_LAUNCHER)
#include "recomp_launcher.h"
#endif

#include <algorithm>
#include <memory>
#include <recomp_mod.h>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>
#include <type_traits>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static PSXModDiscRequestProvider g_disc_request_provider;
static const PSXRecompV4::ModResolution::Plugin* g_disc_request_owner;

extern "C" uint8_t psx_host_read_byte(uint32_t addr);
extern "C" void psx_write_byte(uint32_t addr, uint8_t value);
extern "C" uint16_t psx_host_read_half(uint32_t addr);
extern "C" void psx_write_half(uint32_t addr, uint16_t value);
extern "C" uint32_t psx_host_read_word(uint32_t addr);
extern "C" void psx_write_word(uint32_t addr, uint32_t value);
extern "C" uint32_t psx_mod_memory_alloc(uint32_t size, uint32_t alignment);
extern "C" uint32_t psx_mod_gpu_dma_memory_alloc(uint32_t size,
                                                  uint32_t alignment);
extern "C" int psx_ws_x_margin(void);
extern "C" void gpu_ws_tag_hud_primitive(uint32_t primitive, int edge);
extern "C" void gpu_ws_tag_world_primitive(uint32_t primitive, int is_world);
extern "C" void gpu_ws_tag_world_primitive_layer(uint32_t primitive, unsigned layer);
extern "C" void gpu_ws_set_adaptive_backdrop_preload(int enabled);
extern "C" void dirty_ram_mark_executable_range(uint32_t phys, uint32_t len);
extern "C" int fntrace_is_game_started(void);

/* Declared in mod_plugins.h; see active_function_entry_hooks() below. */
uint32_t g_psx_mod_function_entry_hooks = 0;
uint32_t g_psx_mod_guest_functions = 0;
uint32_t g_psx_mod_instruction_hooks = 0;
/* Guest vblanks seen by the mod runtime: the plugin counters' time base. */
static uint64_t g_mod_vblanks = 0;
static void (*g_progress_hook)(void) = nullptr;

extern "C" void mod_runtime_set_progress_hook(void (*hook)(void)) {
    g_progress_hook = hook;
}

namespace PSXRecompV4 {
namespace {
thread_local const ModPrepareProgress* active_prepare_progress = nullptr;

bool preparation_continues(float fraction, const char* text, std::string* error) {
    if (!active_prepare_progress || !*active_prepare_progress ||
        (*active_prepare_progress)(fraction,text)) return true;
    if (error) *error = "Preparation canceled.";
    return false;
}

bool netplay_lobby_view;

struct RuntimeMods {
    struct DiscExtent { uint32_t lba, count; const uint8_t* data; };
    std::vector<DiscExtent> disc_extents;
    struct DerivedDiscPatch { uint64_t offset; std::vector<uint8_t> bytes; };
    std::vector<DerivedDiscPatch> derived_disc_patches;
    std::vector<std::vector<uint8_t>> derived_disc_storage;
    struct AudioTrack { uint32_t lba, count, source_lba; const uint8_t* data; };
    std::vector<AudioTrack> audio_tracks;
    uint32_t extent_start = 0;
    bool activating = false;
    ModPackageManager manager;
    ModResolution plan;
    ModResolution validation;
    std::map<uint32_t, std::vector<size_t>> raw_disc_index;
    std::map<uint32_t, std::vector<size_t>> user_disc_index;
    std::map<uint32_t, std::vector<size_t>> raw_overlay_index;
    std::map<uint32_t, std::vector<size_t>> user_overlay_index;
    std::string game_id;
    std::string error;
    std::string exe_sha256;
    std::string disc_sha256;
    std::string disc_files_source_identity;
    DiscFileIdentities disc_files;
    std::filesystem::path disc_path;
    std::filesystem::path effective_disc_path;
    uint32_t entry_phys = 0;
    uint64_t preparation_revision = 1;
    uint64_t ticket_revision = 0;
    std::map<std::filesystem::path, std::string> ticket_files;
    bool ticket_disc_independent = false;
    bool ticket_ready = false;
    bool catalog_stamped = false;
    std::map<std::filesystem::path, std::string> loaded_catalog;
    bool cached_prepare = false;
    bool provider_preparing = false;
    bool initialized = false;
    bool plan_committed = false;
    bool main_applied = false;
    bool disc_enabled = false;
    bool disc_guard_failed = false;
    /* The plan is a netplay match's own-view set: its hooks run only inside
     * psx_mod_render_local_view, its vblank/savestate callbacks not at all. */
    bool netplay_view_plan = false;
    const ModResolution::Plugin* current_plugin = nullptr;
    CPUState* current_function_cpu = nullptr;
    bool current_function_finished = false;
};

RuntimeMods& state() {
    static RuntimeMods value;
    return value;
}

std::string sha256_text(const std::string& value);
bool digest_still_describes(const std::filesystem::path& path, const std::string& digest);

// What the measured files of one image depend on: the digest of its data and,
// when a sheet maps that data, the sheet's text. Empty means not reusable.
std::string disc_files_identity(const std::filesystem::path& disc_path, const std::string& disc_sha256) {
    if (disc_path.empty() || disc_sha256.empty()) return {};
    const auto resolved = resolve_disc_path(disc_path);
    if (resolved.mount.empty()) return {};
    std::string sheet;
    if (resolved.mount != resolved.data) {
        constexpr size_t kMaxSheetBytes = 1024 * 1024;
        std::ifstream file(resolved.mount, std::ios::binary);
        if (!file) return {};
        sheet.resize(kMaxSheetBytes + 1);
        file.read(&sheet[0], (std::streamsize)sheet.size());
        sheet.resize(size_t(file.gcount()));
        if (sheet.size() > kMaxSheetBytes) return {};
        sheet = sha256_text(sheet);
    }
    return disc_sha256 + "\n" + psx_path::utf8(resolved.mount) + "\n" + sheet;
}

std::string load_disc_files_receipt(const std::string& identity);
void save_disc_files_receipt(const std::string& identity, const std::string& rows);

// Measurements belong to the exact original disc digest, never to a filename
// alone or to mod-effective bytes. Alternative targets may require different
// files, so an unavailable file is recorded and resolution chooses/fails the
// appropriate target. Disabled packages cannot require additional disc files.
// Rows measured earlier, also by another start, are reused only for the same
// image digest and mount: the identity is content, never a file time.
// cached_only fails instead of hashing.
bool measure_disc_files(const ModPackageManager& manager, RuntimeMods& s, bool cached_only = false) {
    const std::string identity = disc_files_identity(s.disc_path, s.disc_sha256);
    if (identity.empty() || s.disc_files_source_identity != identity) {
        s.disc_files.clear();
        s.disc_files_source_identity = identity;
    }
    std::set<std::string> needed;
    if (!s.disc_path.empty() && !s.disc_sha256.empty()) {
        for (const auto& [id, versions] : manager.packages()) {
            (void)versions;
            const auto* package = manager.selected_package(id);
            if (!package) continue;
            bool enabled = false;
            for (const auto& feature : package->features)
                enabled |= manager.feature_enabled(id, feature.id) ||
                           manager.feature_implicitly_enabled(id, feature.id);
            if (!enabled) continue;
            for (const auto& target : package->targets) {
                if (target.game_id != "*" && target.game_id != s.game_id) continue;
                for (const auto& [path, hash] : target.disc_files) {
                    (void)hash;
                    if (!s.disc_files.count(path)) needed.insert(path);
                }
            }
        }
    }
    if (!needed.empty() && !identity.empty()) {
        std::istringstream rows(load_disc_files_receipt(identity));
        for (std::string line; std::getline(rows, line); ) {
            const size_t first = line.find('\t');
            const size_t second = first == std::string::npos ? first : line.find('\t', first + 1);
            if (first != 64 || second == std::string::npos) continue;
            const std::string path = line.substr(second + 1);
            if (!needed.erase(path)) continue;
            s.disc_files[path] = DiscFileIdentity(line.substr(0, 64),
                std::strtoll(line.c_str() + first + 1, nullptr, 10));
        }
    }
    if (needed.empty()) return true;
    if (cached_only) return false;
    psx_mod_counter_add("startup.disc_file_hash", (uint32_t)needed.size());
    PS1::ISOReader disc;
    const bool opened = disc.Open(psx_path::utf8(resolve_disc_path(s.disc_path).mount));
    for (const auto& path : needed)
        s.disc_files[path] = opened ? measure_disc_file(disc, path) : DiscFileIdentity();
    if (!identity.empty()) {
        std::string rows;
        for (const auto& [path, file] : s.disc_files)
            if (!file.sha256.empty())
                rows += file.sha256 + "\t" + std::to_string(file.lba) + "\t" + path + "\n";
        // An image or sheet replaced since the digest makes these rows unusable.
        if (digest_still_describes(s.disc_path, s.disc_sha256) &&
            disc_files_identity(s.disc_path, s.disc_sha256) == identity)
            save_disc_files_receipt(identity, rows);
    }
    return true;
}

ModResolution resolve_with_disc_files(const ModPackageManager& manager,
                                      RuntimeMods& s, bool deferred = false) {
    measure_disc_files(manager, s);
    return manager.resolve(s.game_id, s.exe_sha256, s.disc_sha256, deferred, s.disc_files);
}

/* "package/feature" of every feature whose plugin forced driver vsync off in
 * this process (mod_runtime_note_vsync_forced_off), declared or not. The
 * launcher's mod provider reports these as forcing vsync off alongside the
 * features whose manifest says vsync = "off". */
std::map<std::string, bool>& vsync_forced_features() {
    static std::map<std::string, bool> value;
    return value;
}

std::filesystem::path media_cache_root() {
    std::filesystem::path root = psx_host_cache_dir();
    if (!root.empty()) return root / "psxrecomp/imports";
#if defined(_WIN32)
    if (const char* local = std::getenv("LOCALAPPDATA")) root = local;
#else
    if (const char* cache = std::getenv("XDG_CACHE_HOME")) root = cache;
    else if (const char* home_dir = std::getenv("HOME")) root = std::filesystem::path(home_dir) / ".cache";
#endif
    if (root.empty()) root = std::filesystem::temp_directory_path();
    return root / "psxrecomp/imports";
}

bool sha256_file(const std::filesystem::path&, std::string&, std::string*);

/* A declarative offline selection with no disc target or source-backed
 * contributions does not consume a whole-disc identity. Native plugins still
 * validate their own runtime inputs; netplay always takes the full path. */
bool offline_disc_independent(const RuntimeMods& s) {
    if (!required_disc_sha256().empty()) return false;
    for (const auto& entry : s.manager.packages()) {
        const auto& id = entry.first;
        const auto* package = s.manager.selected_package(id);
        if (!package) continue;
        bool matches_game = false;
        for (const auto& target : package->targets) {
            if (target.game_id != "*" && target.game_id != s.game_id) continue;
            if (!target.disc_sha256.empty() || !target.disc_files.empty()) return false;
            matches_game = true;
        }
        if (!matches_game) continue;
        auto active = [&](const std::string& feature) {
            return s.manager.feature_enabled(id, feature) ||
                   s.manager.feature_implicitly_enabled(id, feature);
        };
        bool enabled = false;
        for (const auto& feature : package->features) enabled |= active(feature.id);
        if (!enabled) continue;
        if (package->resolver != "declarative" || !package->prepare.empty() ||
            !package->derived_discs.empty()) return false;
        for (const auto& resource : package->resources)
            if (active(resource.feature_id) && s.manager.feature_resource_active(
                    id, resource.feature_id, resource.id)) return false;
        for (const auto& overlay : package->overlays)
            if (active(overlay.feature_id)) return false;
        for (const auto& patch : package->patches)
            if (active(patch.feature_id) && patch.target != ModPatchTarget::MainExe)
                return false;
    }
    return true;
}

bool catalog_files(RuntimeMods&, std::map<std::filesystem::path, std::string>&);

bool dependency_files(RuntimeMods& s, const std::filesystem::path& disc,
                      std::map<std::filesystem::path, std::string>& files,
                      bool disc_independent = false) {
    files.clear();
    if (disc_independent) return catalog_files(s, files);
    auto add = [&](const std::filesystem::path& path) {
        if (path.empty()) return true;
        std::string stamp;
        if (!host_file_identity(path, stamp)) return false;
        files[path] = std::move(stamp);
        return true;
    };
    const auto resolved = resolve_disc_path(disc);
    if (!add(disc) || !add(resolved.data) || !add(resolved.mount)) return false;
    std::error_code ec;
    size_t entries = 0;
    for (std::filesystem::recursive_directory_iterator it(s.manager.root(), ec), end;
         !ec && it != end; it.increment(ec)) {
        if (++entries > 4096) return false;
        if (it->is_regular_file(ec) && !add(it->path())) return false;
    }
    if (ec) return false;
    for (const auto& [id, versions] : s.manager.packages()) {
        (void)versions;
        const auto* package = s.manager.selected_package(id);
        if (!package) continue;
        for (const auto& resource : package->resources) {
            if (!s.manager.feature_enabled(id, resource.feature_id) &&
                !s.manager.feature_implicitly_enabled(id, resource.feature_id)) continue;
            if (!s.manager.feature_resource_active(id, resource.feature_id, resource.id)) continue;
            const auto path = s.manager.feature_resource_path(id, resource.feature_id, resource.id);
            if (!add(path)) return false;
        }
    }
    return add(s.effective_disc_path);
}

bool record_selection_file(RuntimeMods& s,
                           std::map<std::filesystem::path, std::string>& files) {
    const auto path = s.manager.root() / "state.toml";
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        files.erase(path);
        return !ec;
    }
    std::string hash;
    if (!sha256_file(path, hash, nullptr)) return false;
    files[path] = "sha256:" + hash;
    return true;
}

bool catalog_files(RuntimeMods& s, std::map<std::filesystem::path, std::string>& files) {
    files.clear();
    std::error_code ec;
    size_t entries = 0;
    /* Walk only the folders ModPackageManager::scan reads, and packages/, which
     * the next scan moves into installed/. What lies beside them (a texture pack
     * of thousands of pictures, made while the launcher is open) is not part of
     * the catalog and must not use up the entry limit. */
    for (const std::filesystem::path& root : {s.manager.bundled_root(), s.manager.installed_root(),
                                              s.manager.root() / "packages"}) {
        const bool present = std::filesystem::exists(root, ec);
        if (ec) return false;
        if (!present) continue;
        for (std::filesystem::recursive_directory_iterator it(root, ec), end;
             !ec && it != end; it.increment(ec)) {
            if (++entries > 4096) return false;
            if (it->path().filename() != "manifest.toml") continue;
            std::string stamp;
            if (!host_file_identity(it->path(), stamp)) {
                if (!sha256_file(it->path(), stamp, nullptr)) return false;
                stamp = "sha256:" + stamp;
            }
            files[it->path()] = std::move(stamp);
        }
        if (ec) return false;
    }
    return !ec && record_selection_file(s, files);
}

bool prepared_ticket_matches(const std::filesystem::path& disc) {
    auto& s = state();
    if (!s.ticket_ready || s.main_applied || psx_mod_netplay_is_active() ||
        !mod_runtime_session_plan_fp().empty() ||
        disc != s.disc_path || s.ticket_revision != s.preparation_revision) return false;
    std::map<std::filesystem::path, std::string> files;
    if (s.ticket_disc_independent && !offline_disc_independent(s)) return false;
    if (!dependency_files(s, disc, files, s.ticket_disc_independent) || files != s.ticket_files) return false;
    auto manager = s.manager;
    if (!manager.prepare_resources(s.game_id, disc, media_cache_root(), nullptr, true)) return false;
    for (const auto& [id, versions] : s.manager.packages()) {
        (void)versions;
        const auto* package = s.manager.selected_package(id);
        if (!package) continue;
        for (const auto& resource : package->resources)
            if (manager.feature_resource_path(id, resource.feature_id, resource.id) !=
                s.manager.feature_resource_path(id, resource.feature_id, resource.id)) return false;
    }
    return true;
}

class ScopedFlag {
    bool& flag;
    const bool previous;
public:
    explicit ScopedFlag(bool& value) : flag(value), previous(value) { flag = true; }
    ~ScopedFlag() { flag = previous; }
    ScopedFlag(const ScopedFlag&) = delete;
    ScopedFlag& operator=(const ScopedFlag&) = delete;
};

/* Guest scheduling can longjmp out of callback frames. Keep only trivial
 * saved state alive across invocation: a destructor-based owner scope makes
 * that escape undefined in C++. Normal returns and C++ exceptions restore
 * immediately; the scheduler restores its saved context after a longjmp. */
unsigned function_entry_depth;
template <typename Callback>
bool invoke_plugin_callback(RuntimeMods& s, const ModResolution::Plugin* plugin,
                            CPUState* cpu, bool entry, Callback callback) {
    static_assert(std::is_trivially_destructible<Callback>::value,
                  "escape-capable callback adapter must have no destructor");
    ModFunctionEntryContext previous;
    mod_runtime_function_entry_context_save(&previous);
    s.current_plugin = plugin;
    s.current_function_cpu = cpu;
    s.current_function_finished = false;
    if (entry) ++function_entry_depth;
    try {
        const bool result = callback();
        mod_runtime_function_entry_context_restore(&previous);
        return result;
    } catch (...) {
        mod_runtime_function_entry_context_restore(&previous);
        throw;
    }
}

/* Function-entry hooks of the ACTIVE plan, flattened at plugin activation into
 * one table sorted by code key (address with the segment bits stripped, so a
 * KUSEG or KSEG1 PC reaches the same hook as KSEG0). The interpreter consults
 * this on every entry it dispatches, so the lookup is a binary search over
 * integers, never a per-plugin string map, and an empty table short-circuits
 * in the caller via g_psx_mod_function_entry_hooks. Plugin pointers refer into
 * RuntimeMods::plan; every plan replacement clears the table first. */
struct ActiveFunctionEntryHook {
    uint32_t key = 0;
    PSXModFunctionEntryCallback callback = nullptr;
    PSXModFunctionFilterCallback filter = nullptr;
    const ModResolution::Plugin* plugin = nullptr;
};

std::vector<ActiveFunctionEntryHook>& active_function_entry_hooks() {
    static std::vector<ActiveFunctionEntryHook> value;
    return value;
}


struct ActivePCMHook {
    PSXModPCMCallback callback;
    const ModResolution::Plugin* plugin;
};
std::vector<ActivePCMHook> pcm_hooks;
void mix_plugin_pcm(int16_t* stereo, uint32_t frames) {
    for (const auto& hook : pcm_hooks) {
        invoke_plugin_callback(state(), hook.plugin, nullptr, false, [&]() {
            hook.callback(stereo, frames);
            return false;
        });
    }
}

std::vector<ActiveFunctionEntryHook>& active_guest_functions() {
    static std::vector<ActiveFunctionEntryHook> value;
    return value;
}

struct ActiveInstructionHook {
    uint32_t key, expected;
    PSXModFunctionEntryCallback callback;
    const ModResolution::Plugin* plugin;
    PSXModMemoryAddressCallback memory_address;
};
std::vector<ActiveInstructionHook>& active_instruction_hooks() {
    static std::vector<ActiveInstructionHook> value;
    return value;
}

inline uint32_t function_entry_key(uint32_t address) {
    return address & 0x1FFFFFFFu;
}

/* Game-owned netplay hooks are compiled into the executable. Keep them apart
 * from the user mod plan, which every online match clears, so clearing that
 * plan cannot disable the game's own netplay support. */
std::vector<ActiveFunctionEntryHook>& game_netplay_entry_hooks() {
    static std::vector<ActiveFunctionEntryHook> value;
    return value;
}

void update_function_entry_count() {
    g_psx_mod_function_entry_hooks = (uint32_t)(
        active_function_entry_hooks().size() + game_netplay_entry_hooks().size());
}

void clear_function_entry_hooks() {
    spu_set_pcm_overlay(nullptr);
    pcm_hooks.clear();
    active_function_entry_hooks().clear();
    update_function_entry_count();
    active_guest_functions().clear();
    g_psx_mod_guest_functions = 0;
    active_instruction_hooks().clear();
    g_psx_mod_instruction_hooks = 0;
}

void build_function_entry_hooks(const RuntimeMods& s) {
    clear_function_entry_hooks();
    if (!s.initialized || !s.plan.ok) return;
    auto& table = active_function_entry_hooks();
    for (const ModResolution::Plugin& plugin : s.plan.plugins)
        for (const ModFunctionEntryHook& hook : mod_function_entry_hooks(plugin.id))
            table.push_back({function_entry_key(hook.address), hook.callback,
                             hook.filter, &plugin});
    /* Stable: hooks sharing an address keep plan (plugin order) order. */
    std::stable_sort(table.begin(), table.end(),
                     [](const ActiveFunctionEntryHook& a,
                        const ActiveFunctionEntryHook& b) { return a.key < b.key; });
    update_function_entry_count();
    auto& functions = active_guest_functions();
    for (const auto& plugin : s.plan.plugins)
        for (const auto& function : mod_guest_functions(plugin.id))
            functions.push_back({function.address, function.callback, nullptr, &plugin});
    std::sort(functions.begin(), functions.end(),
              [](const auto& a, const auto& b) { return a.key < b.key; });
    g_psx_mod_guest_functions = (uint32_t)functions.size();
    auto& instructions = active_instruction_hooks();
    for (const auto& plugin : s.plan.plugins)
        for (const auto& hook : mod_instruction_hooks(plugin.id))
            instructions.push_back({hook.address, hook.expected, hook.callback, &plugin, hook.memory_address});
    std::stable_sort(instructions.begin(), instructions.end(),
                    [](const auto& a, const auto& b) { return a.key < b.key; });
    g_psx_mod_instruction_hooks = (uint32_t)instructions.size();
    for (const auto& plugin : s.plan.plugins)
        if (auto callback = mod_pcm_callback(plugin.id))
            pcm_hooks.push_back({callback, &plugin});
    if (!pcm_hooks.empty()) spu_set_pcm_overlay(mix_plugin_pcm);
}

/* Function overrides queue here at constructor time and are ARMED into the
 * func_override tier only for plugins the resolved package plan selects —
 * the same gating as vblank/activation callbacks. `id` is the full
 * registered name (may carry a ":label" suffix, kept for diagnostics);
 * `plugin` is the manifest-facing part gating matches on. */
struct FunctionOverridePlugin {
    std::string id;
    std::string plugin;
    uint32_t address = 0;
    PSXModFunctionOverrideFn fn = nullptr;
    uint32_t guard[FO_MAX_GUARD_WORDS] = {0, 0, 0, 0};
    int n_guard = 0;
    int32_t credit = 0;
    bool armed = false;
};

std::vector<FunctionOverridePlugin>& function_override_plugins() {
    static std::vector<FunctionOverridePlugin> value;
    return value;
}

const ModPackage* selected_package(const std::string& id) {
    return state().manager.selected_package(id);
}

bool package_has_enabled_feature(const ModPackage& package) {
    return std::any_of(
        package.features.begin(), package.features.end(),
        [&](const ModFeature& feature) {
            return state().manager.feature_enabled(package.id, feature.id);
        });
}

/* In use = enabled by the player OR activated by another feature's
 * [[requirement]]. Removal must respect both; the enabled checkbox shows only
 * the player's own choice. */
bool package_in_use(const ModPackage& package) {
    return std::any_of(
        package.features.begin(), package.features.end(),
        [&](const ModFeature& feature) {
            return state().manager.feature_enabled(package.id, feature.id) ||
                   state().manager.feature_implicitly_enabled(package.id,
                                                              feature.id);
        });
}

std::string selected_value(const ModPackage& package, const ModOption& option) {
    const auto selection = state().manager.selections().find(package.id);
    if (selection != state().manager.selections().end()) {
        const auto value = selection->second.values.find(option.id);
        if (value != selection->second.values.end()) return value->second;
    }
    return option.default_value;
}

/* Resolve the manifest's disabled_by link against the CURRENT selection: the
 * named boolean sibling being true makes this option inert. Both the launcher
 * (greys the control) and psx_mod_option_value (returns the default instead of
 * a stale value) go through this, so the UI and the plugins can never disagree
 * about whether a control counts. */
bool option_is_disabled(const ModPackage& package, const ModOption& option) {
    if (option.disabled_by.empty()) return false;
    for (const ModOption& other : package.options) {
        if (other.feature_id != option.feature_id ||
            other.id != option.disabled_by)
            continue;
        return selected_value(package, other) == "true";
    }
    return false;
}

void build_disc_index(RuntimeMods& s) {
    s.raw_disc_index.clear();
    s.user_disc_index.clear();
    s.raw_overlay_index.clear();
    s.user_overlay_index.clear();
    for (size_t i = 0; i < s.plan.writes.size(); ++i) {
        const ModResolution::Write& write = s.plan.writes[i];
        if (write.target == ModPatchTarget::DiscRaw)
            s.raw_disc_index[(uint32_t)(write.location / 2352)].push_back(i);
        else if (write.target == ModPatchTarget::DiscUser)
            s.user_disc_index[(uint32_t)(write.location / 2048)].push_back(i);
    }
    for (size_t i = 0; i < s.plan.overlays.size(); ++i) {
        const ModResolution::Overlay& overlay = s.plan.overlays[i];
        const uint64_t sector_size =
            overlay.target == ModPatchTarget::DiscRaw ? 2352 : 2048;
        auto& index = overlay.target == ModPatchTarget::DiscRaw
            ? s.raw_overlay_index : s.user_overlay_index;
        const uint64_t first = overlay.location / sector_size;
        const uint64_t last =
            (overlay.location + overlay.payload.size() - 1) / sector_size;
        for (uint64_t lba = first; lba <= last; ++lba)
            index[(uint32_t)lba].push_back(i);
    }
}

void set_error(const std::string& error) {
    state().error = error;
}

// The PSX resolver retains its manifest extensions and ordered field edits;
// the shared transaction provider owns validation, mutation and restoration.
bool apply_main_plan(RuntimeMods& s,bool restoring) {
    struct Byte { uint8_t expected,replacement; };
    std::map<uint32_t,Byte> bytes;
    for(const auto& w:s.plan.writes) {
        if(w.target!=ModPatchTarget::MainExe)continue;
        for(size_t i=0;i<w.expected.size();++i) {
            const uint32_t address=(uint32_t)w.location+(uint32_t)i;
            const uint8_t expected=restoring?psx_host_read_byte(address):w.expected[i];
            const auto inserted=bytes.emplace(address,Byte{expected,expected});
            if(!inserted.second&&inserted.first->second.expected!=expected)return false;
        }
    }
    if(bytes.empty())return true;
    for(const auto& w:s.plan.writes) {
        if(w.target!=ModPatchTarget::MainExe)continue;
        auto set=[&](size_t offset,const std::vector<uint8_t>& replacement) {
            for(size_t i=0;i<replacement.size();++i) {
                auto at=bytes.find((uint32_t)w.location+(uint32_t)offset+(uint32_t)i);
                if(at==bytes.end())return false;
                at->second.replacement=replacement[i];
            }
            return true;
        };
        if(w.fields.empty()) {if(!set(0,w.replacement))return false;}
        else for(const auto& f:w.fields)if(!set(f.offset,f.replacement))return false;
    }
    struct Extent {uint32_t address;std::vector<uint8_t> expected,replacement;};
    std::vector<Extent> extents;
    for(const auto& b:bytes) {
        if(extents.empty()||(uint64_t)extents.back().address+extents.back().expected.size()!=b.first)
            extents.push_back({b.first,{},{}});
        extents.back().expected.push_back(b.second.expected);
        extents.back().replacement.push_back(b.second.replacement);
    }
    std::vector<rmod_patch> patches;
    for(const auto& x:extents)patches.push_back({"ram",x.address,x.expected.data(),x.replacement.data(),x.expected.size()});
    std::unique_ptr<rmod_context,decltype(&rmod_destroy)> context(rmod_create(),rmod_destroy);
    if(!context){s.error="Cannot allocate shared mod transaction";return false;}
    // Packaged titles need not ship a loose PS-X EXE. The independently
    // verified original disc remains the target identity in that case.
    const std::string& original=s.exe_sha256.empty()?s.disc_sha256:s.exe_sha256;
    if(!rmod_bind_plan(context.get(),s.game_id.c_str(),original.c_str(),s.plan.fingerprint.c_str())){
        s.error=rmod_error(context.get());return false;
    }
    rmod_engine engine{};engine.game_id=s.game_id.c_str();engine.original_image_sha256=original.c_str();
    // Called only at the owner-thread dispatch/restore safe point. No hooks or
    // private state mutate within this byte transaction.
    engine.begin=[](void*){return 1;};
    engine.read=[](void*,const char* space,uint64_t a,uint8_t* out,size_t n){
        if(std::strcmp(space,"ram")||a>UINT32_MAX||n>UINT32_MAX-a)return 0;
        for(size_t i=0;i<n;++i)out[i]=psx_host_read_byte((uint32_t)(a+i));return 1;
    };
    engine.write=[](void*,const char* space,uint64_t a,const uint8_t* in,size_t n){
        if(std::strcmp(space,"ram")||a>UINT32_MAX||n>UINT32_MAX-a)return 0;
        for(size_t i=0;i<n;++i)psx_host_write_byte((uint32_t)(a+i),in[i]);
        dirty_ram_mark_executable_range((uint32_t)a&0x1FFFFFFFu,(uint32_t)n);return 1;
    };
    engine.finish=[](void*,int){};
    uint8_t identity[32];
    const int result=rmod_apply(context.get(),patches.data(),patches.size(),nullptr,0,&engine,identity);
    if(result<0){std::fputs("Shared mod transaction could not restore RAM\n",stderr);std::abort();}
    if(!result)s.error=rmod_error(context.get());
    return result==1;
}

bool restored_main_matches_plan(const RuntimeMods& s, uint32_t& failed_at) {
    std::map<uint32_t, uint8_t> desired;
    for (const ModResolution::Write& write : s.plan.writes) {
        if (write.target != ModPatchTarget::MainExe) continue;
        if (write.fields.empty()) {
            for (size_t i = 0; i < write.replacement.size(); ++i)
                desired[(uint32_t)write.location + (uint32_t)i] =
                    write.replacement[i];
        } else {
            for (const ModResolution::Write::Field& field : write.fields) {
                for (size_t i = 0; i < field.replacement.size(); ++i)
                    desired[
                        (uint32_t)write.location +
                        (uint32_t)field.offset + (uint32_t)i] =
                        field.replacement[i];
            }
        }
    }

    for (const ModResolution::Write& write : s.plan.writes) {
        if (write.target != ModPatchTarget::MainExe) continue;
        for (size_t i = 0; i < write.expected.size(); ++i) {
            const uint32_t address =
                (uint32_t)write.location + (uint32_t)i;
            const uint8_t observed = psx_host_read_byte(address);
            if (observed == write.expected[i]) continue;
            const auto replacement = desired.find(address);
            if (replacement != desired.end() &&
                observed == replacement->second)
                continue;
            failed_at = address;
            return false;
        }
    }
    return true;
}

std::string disc_data_stamp(const std::filesystem::path& path) {
    const auto data = resolve_disc_path(path).data;
    std::error_code size_error, time_error;
    const auto size = std::filesystem::file_size(data, size_error);
    const auto time = std::filesystem::last_write_time(data, time_error);
    if (size_error || time_error) return {};
    return std::to_string(size) + ":" + std::to_string((long long)time.time_since_epoch().count());
}

/* The image as it was when its digest was taken. File hashes may be kept under
 * that digest only while the image still looks the same. */
struct DigestStamp { std::filesystem::path path; std::string digest, stamp; };
DigestStamp& last_digest_stamp() {
    static DigestStamp value;
    return value;
}

bool sha256_file(const std::filesystem::path& path, std::string& out,
                 std::string* error) {
    const auto stamp = path.empty() ? std::string() : disc_data_stamp(path);
    if (!disc_content_sha256(path, out, error)) return false;
    last_digest_stamp() = {path, out, stamp};
    return true;
}

bool digest_still_describes(const std::filesystem::path& path, const std::string& digest) {
    const auto& last = last_digest_stamp();
    return last.path == path && last.digest == digest && !last.stamp.empty() &&
        disc_data_stamp(path) == last.stamp;
}

bool measured_disc_digest(const std::filesystem::path& path, std::string& digest, std::string* error) {
    HostLaunchTimingScope timing(HOST_LAUNCH_DISC_HASH);
    if (!path.empty()) psx_mod_counter_add("startup.disc_hash", 1);
    const bool ok = sha256_file(path, digest, error);
    if (ok) timing.success();
    return ok;
}

std::string sha256_text(const std::string& value) {
    psx_sha256_ctx hash; psx_sha256_init(&hash);
    psx_sha256_update(&hash, reinterpret_cast<const uint8_t*>(value.data()), value.size());
    uint8_t bytes[32]; psx_sha256_final(&hash, bytes);
    std::ostringstream text;
    for (uint8_t byte : bytes) text << std::hex << std::setw(2) << std::setfill('0') << unsigned(byte);
    return text.str();
}

/* A cache receipt is key + payload + newline, then the SHA-256 of that text.
 * The key is stored in full and compared, so a file name collision or a
 * damaged file is a miss. Only the caller's key says what the payload means. */
constexpr size_t kMaxReceiptBytes = 1024 * 1024;

bool load_receipt(const std::filesystem::path& receipt, const std::string& key, std::string& payload) {
    std::ifstream file(receipt, std::ios::binary);
    if (!file) return false;
    std::string record(kMaxReceiptBytes + 1, '\0');
    file.read(&record[0], (std::streamsize)record.size());
    record.resize(size_t(file.gcount()));
    if (!file.eof() || record.size() < key.size() + 66 || record.compare(0, key.size(), key) != 0)
        return false;
    const std::string body = record.substr(0, record.size() - 65);
    if (body.back() != '\n' || record.compare(body.size(), 65, sha256_text(body) + "\n") != 0) return false;
    payload = body.substr(key.size(), body.size() - key.size() - 1);
    return true;
}

void save_receipt(const std::filesystem::path& receipt, const std::string& key, const std::string& payload) {
    const std::string body = key + payload + "\n";
    if (body.size() + 65 > kMaxReceiptBytes) return;
    std::error_code ec;
    std::filesystem::create_directories(receipt.parent_path(), ec);
    if (ec) return;
#if defined(_WIN32)
    const auto temporary = receipt.string() + "." + std::to_string(GetCurrentProcessId()) + ".tmp";
#else
    const auto temporary = receipt.string() + "." + std::to_string(getpid()) + ".tmp";
#endif
    { std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
      if (!(file << body << sha256_text(body) << '\n')) return; }
#if defined(_WIN32)
    MoveFileExW(std::filesystem::path(temporary).c_str(), receipt.c_str(), MOVEFILE_REPLACE_EXISTING);
#else
    std::filesystem::rename(temporary, receipt, ec);
#endif
}

std::filesystem::path disc_files_receipt(const std::string& key) {
    return media_cache_root() / "disc-files-v1" / (sha256_text(key) + ".txt");
}

std::string load_disc_files_receipt(const std::string& identity) {
    const std::string key = "disc-files-v1\n" + identity + "\n";
    std::string rows;
    return load_receipt(disc_files_receipt(key), key, rows) ? rows : std::string();
}

void save_disc_files_receipt(const std::string& identity, const std::string& rows) {
    const std::string key = "disc-files-v1\n" + identity + "\n";
    if (!rows.empty()) save_receipt(disc_files_receipt(key), key, rows);
}

// Offline only: semantics match sha256_file (CUE data / CHD raw sectors).
bool offline_disc_digest(const std::filesystem::path& path, std::string& digest,
                         std::string* error, bool cached_only) {
    digest.clear();
    if (path.empty()) return true;
    const auto resolved = resolve_disc_path(path);
    std::string stamp, mount_stamp;
    const bool reliable = host_file_identity(resolved.data, stamp) &&
        host_file_identity(resolved.mount, mount_stamp);
    const std::string key = "disc-sha-v2\n" + resolved.mount.generic_string() + "\n" +
        resolved.data.generic_string() + "\n" + stamp + "\n" + mount_stamp + "\n";
    const bool cacheable = reliable && key.size() <= 4096;
    const auto receipt = media_cache_root() / "disc-digests-v2" / (sha256_text(key) + ".txt");
    if (cacheable) {
        std::string value;
        if (load_receipt(receipt, key, value) && value.size() == 64 &&
            std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) {
            digest = value;
            last_digest_stamp() = {path, digest, disc_data_stamp(path)};
            psx_mod_counter_add("startup.disc_digest_hit", 1);
            return true;
        }
    }
    if (cached_only) return false;
    if (!measured_disc_digest(path, digest, error)) return false;
    std::string after, mount_after;
    if (!cacheable || !host_file_identity(resolved.data, after) || after != stamp ||
        !host_file_identity(resolved.mount, mount_after) || mount_after != mount_stamp) return true;
    save_receipt(receipt, key, digest);
    return true;
}

std::filesystem::path raw_image_path(const std::filesystem::path& path,
                                     std::string* error) {
    std::string extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return (char)std::tolower(c); });
    if (extension != ".cue") return path;
    std::ifstream cue(path);
    if (!cue) {
        if (error) *error = "cannot open disc CUE: " + path.string();
        return {};
    }
    std::string line;
    while (std::getline(cue, line)) {
        size_t at = line.find_first_not_of(" \t");
        if (at == std::string::npos || line.size() - at < 4) continue;
        std::string keyword = line.substr(at, 4);
        std::transform(keyword.begin(), keyword.end(), keyword.begin(),
            [](unsigned char c) { return (char)std::toupper(c); });
        if (keyword != "FILE") continue;
        at = line.find_first_not_of(" \t", at + 4);
        if (at == std::string::npos) continue;
        std::string name;
        if (line[at] == '"') {
            const size_t end = line.find('"', at + 1);
            if (end == std::string::npos) continue;
            name = line.substr(at + 1, end - at - 1);
        } else {
            const size_t end = line.find_first_of(" \t", at);
            name = line.substr(at, end - at);
        }
        return (path.parent_path() / name).lexically_normal();
    }
    if (error) *error = "disc CUE has no source file: " + path.string();
    return {};
}

bool sha256_disc_range(const std::filesystem::path& image,
                       ModPatchTarget target, uint64_t location, size_t size,
                       std::string& out, std::string* error) {
    std::string extension = image.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return (char)std::tolower(c); });
    if (extension == ".chd") {
        PS1::ISOReader disc;
        if (!disc.Open(image.string())) {
            if (error) *error = "cannot open stock CHD range: " + image.string();
            return false;
        }
        psx_sha256_ctx hash;
        psx_sha256_init(&hash);
        std::array<uint8_t, 2352> sector{};
        size_t remaining = size;
        uint64_t at = location;
        const uint64_t sector_size =
            target == ModPatchTarget::DiscRaw ? 2352u : 2048u;
        while (remaining != 0) {
            const uint64_t lba64 = at / sector_size;
            if (lba64 >= disc.GetSectorCount()) {
                if (error) *error = "overlay expected range exceeds stock CHD";
                return false;
            }
            const size_t within = (size_t)(at % sector_size);
            const bool read_ok =
                target == ModPatchTarget::DiscRaw
                    ? disc.ReadRawSector((uint32_t)lba64, sector.data())
                    : disc.ReadSector((uint32_t)lba64, sector.data());
            if (!read_ok) {
                if (error) *error = "cannot decode stock CHD overlay range";
                return false;
            }
            const size_t chunk =
                std::min(remaining, (size_t)sector_size - within);
            psx_sha256_update(&hash, sector.data() + within, chunk);
            at += chunk;
            remaining -= chunk;
        }
        uint8_t digest[32];
        psx_sha256_final(&hash, digest);
        std::ostringstream text;
        for (uint8_t byte : digest)
            text << std::hex << std::setw(2) << std::setfill('0')
                 << (unsigned)byte;
        out = text.str();
        return true;
    }

    const std::filesystem::path source = raw_image_path(image, error);
    if (source.empty()) return false;
    std::ifstream file(source, std::ios::binary);
    if (!file) {
        if (error) *error = "cannot open stock image range: " + source.string();
        return false;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff file_size = file.tellg();
    if (file_size < 0) {
        if (error) *error = "cannot size stock image: " + source.string();
        return false;
    }
    psx_sha256_ctx hash;
    psx_sha256_init(&hash);
    std::array<uint8_t, 2048> bytes{};
    size_t remaining = size;
    uint64_t at = location;
    // Same geometry rule as the mount (cue TRACK mode, else sector-0 sync):
    // a raw dump whose length happens to be a multiple of 2048 is still raw.
    bool raw_source = false;
    if (target == ModPatchTarget::DiscUser &&
        !PS1::ISOReader::FirstFileIsRaw(image.string(), &raw_source)) {
        if (error) *error = "cannot determine stock image sector geometry: " + image.string();
        return false;
    }
    while (remaining != 0) {
        uint64_t physical = at;
        size_t chunk = remaining;
        if (target == ModPatchTarget::DiscUser && raw_source) {
            const uint64_t lba = at / 2048u;
            const size_t within = (size_t)(at % 2048u);
            physical = lba * 2352u + 24u + within;
            chunk = std::min(chunk, 2048u - within);
        }
        chunk = std::min(chunk, bytes.size());
        if (physical > (uint64_t)file_size ||
            chunk > (uint64_t)file_size - physical) {
            if (error) *error = "overlay expected range exceeds stock image";
            return false;
        }
        file.clear();
        file.seekg((std::streamoff)physical);
        if (!file.read((char*)bytes.data(), (std::streamsize)chunk)) {
            if (error) *error = "cannot read stock image overlay range";
            return false;
        }
        psx_sha256_update(&hash, bytes.data(), chunk);
        at += chunk;
        remaining -= chunk;
    }
    uint8_t digest[32];
    psx_sha256_final(&hash, digest);
    std::ostringstream text;
    for (uint8_t byte : digest)
        text << std::hex << std::setw(2) << std::setfill('0') << (unsigned)byte;
    out = text.str();
    return true;
}

/* A package that accepts any image with the right files has not proved the disc
 * layout by itself, so its sector-addressed operations are checked against the
 * untouched disc before the plan is installed. The guard at read time stays:
 * by then it can only disable the plan in the middle of a session. */
bool targets_files_not_image(const ModPackage& package, const std::string& game_id) {
    for (const auto& target : package.targets)
        if ((target.game_id == "*" || target.game_id == game_id) &&
            target.disc_sha256.empty() && !target.disc_files.empty()) return true;
    return false;
}

std::string describe_disc_sector(const std::filesystem::path& mount, uint64_t lba) {
    PS1::ISOReader disc;
    const std::string file = lba <= std::numeric_limits<uint32_t>::max() && disc.Open(psx_path::utf8(mount))
        ? disc_file_at(disc, (uint32_t)lba) : std::string();
    return (file.empty() ? std::string("the disc directory") : file) + " (sector " + std::to_string(lba) + ")";
}

bool verify_disc_writes(const RuntimeMods& s, const ModResolution& plan, std::string* error) {
    std::set<std::string> checked;
    for (const ModPackage* package : plan.ordered)
        if (package && targets_files_not_image(*package, s.game_id)) checked.insert(package->id);
    std::vector<const ModResolution::Write*> writes;
    for (const auto& write : plan.writes)
        if (write.target != ModPatchTarget::MainExe && checked.count(write.package_id))
            writes.push_back(&write);
    if (writes.empty()) return true;
    std::sort(writes.begin(), writes.end(), [](const auto* a, const auto* b) {
        return std::make_pair(a->target, a->location) < std::make_pair(b->target, b->location);
    });
    const auto mount = resolve_disc_path(s.disc_path).mount;
    PS1::ISOReader disc;
    const bool opened = disc.Open(psx_path::utf8(mount));
    std::array<uint8_t, 2352> sector{};
    uint64_t loaded = std::numeric_limits<uint64_t>::max();
    ModPatchTarget loaded_target = ModPatchTarget::MainExe;
    bool readable = false;
    for (const auto* write : writes) {
        const uint64_t unit = write->target == ModPatchTarget::DiscRaw ? 2352u : 2048u;
        const uint64_t lba = write->location / unit;
        if (lba != loaded || write->target != loaded_target) {
            loaded = lba;
            loaded_target = write->target;
            readable = opened && lba < disc.GetSectorCount() &&
                (unit == 2352u ? disc.ReadRawSector((uint32_t)lba, sector.data())
                               : disc.ReadSector((uint32_t)lba, sector.data()));
        }
        const size_t offset = size_t(write->location % unit);
        if (readable && offset + write->expected.size() <= unit &&
            std::equal(write->expected.begin(), write->expected.end(), sector.begin() + offset)) continue;
        if (error) *error = write->package_id + "/" + write->feature_id +
            ": your disc image has other data in " + describe_disc_sector(mount, lba);
        return false;
    }
    return true;
}

#if defined(_WIN32)
std::wstring quote_windows_argument(const std::wstring& value) {
    if (value.find_first_of(L" \t\n\v\"") == std::wstring::npos) return value;
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : value) {
        if (c == L'\\') {
            ++slashes;
        } else if (c == L'"') {
            out.append(slashes * 2 + 1, L'\\');
            out.push_back(L'"');
            slashes = 0;
        } else {
            out.append(slashes, L'\\');
            slashes = 0;
            out.push_back(c);
        }
    }
    out.append(slashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}
#endif

bool run_xdelta_decode(const std::filesystem::path& executable,
                       const std::filesystem::path& source,
                       const std::filesystem::path& patch,
                       const std::filesystem::path& output,
                       std::string* error) {
#if defined(_WIN32)
    std::wstring command =
        quote_windows_argument(executable.wstring()) + L" -f -n -d -s " +
        quote_windows_argument(source.wstring()) + L" " +
        quote_windows_argument(patch.wstring()) + L" " +
        quote_windows_argument(output.wstring());
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.wstring().c_str(), mutable_command.data(),
                        nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                        &startup, &process)) {
        if (error) *error = "cannot start trusted xdelta3 decoder (Windows error " +
            std::to_string((unsigned long)GetLastError()) + ")";
        return false;
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    if (exit_code != 0) {
        if (error) *error =
            "trusted xdelta3 decoder failed with exit code " + std::to_string(exit_code);
        return false;
    }
    return true;
#else
    const pid_t child = fork();
    if (child == 0) {
        execl(executable.c_str(), executable.c_str(), "-f", "-n", "-d", "-s",
              source.c_str(), patch.c_str(), output.c_str(), (char*)nullptr);
        _exit(127);
    }
    if (child < 0) {
        if (error) *error = "cannot start trusted xdelta3 decoder";
        return false;
    }
    int status = 0;
    if (waitpid(child, &status, 0) < 0 || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0) {
        if (error) *error = "trusted xdelta3 decoder failed";
        return false;
    }
    return true;
#endif
}

bool valid_cached_disc(const std::filesystem::path& path,
                       const ModResolution::DerivedDisc& derived) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec) &&
           std::filesystem::file_size(path, ec) == derived.output_size && !ec;
}

bool materialize_derived_disc(RuntimeMods& s, const ModResolution& plan,
                              std::filesystem::path& out, std::string* error) {
    out.clear();
    if (plan.derived_discs.empty()) return true;
    const ModResolution::DerivedDisc& derived = plan.derived_discs.front();
    std::string digest;
    if (!sha256_file(derived.patch, digest, error) ||
        digest != derived.patch_sha256) {
        if (error && error->empty())
            *error = derived.package_id + ": derived-disc patch checksum failed";
        else if (error && digest != derived.patch_sha256)
            *error = derived.package_id + ": derived-disc patch checksum failed";
        return false;
    }
    const std::filesystem::path cache_root = s.manager.root() / "cache";
    const std::filesystem::path cached = cache_root / (plan.fingerprint + ".bin");
    if (valid_cached_disc(cached, derived)) {
        out = cached;
        return true;
    }
    std::error_code ec;
    std::filesystem::create_directories(cache_root, ec);
    if (ec) {
        if (error) *error = "cannot create derived-disc cache: " + ec.message();
        return false;
    }
    const char* override_tool = std::getenv("PSXRECOMP_XDELTA3");
    const std::filesystem::path decoder =
        override_tool && override_tool[0]
            ? std::filesystem::path(override_tool)
#if defined(_WIN32)
            : s.manager.root().parent_path() / "xdelta3.exe";
#else
            : s.manager.root().parent_path() / "xdelta3";
#endif
    if (!std::filesystem::is_regular_file(decoder, ec)) {
        if (error) *error =
            "this mod needs the trusted xdelta3 decoder, but it is missing: " +
            decoder.string();
        return false;
    }
    const std::filesystem::path source = raw_image_path(s.disc_path, error);
    if (source.empty()) return false;
#if defined(_WIN32)
    const unsigned long process_id = GetCurrentProcessId();
#else
    const unsigned long process_id = (unsigned long)getpid();
#endif
    const std::filesystem::path temporary =
        cache_root / (plan.fingerprint + ".tmp." + std::to_string(process_id));
    std::filesystem::remove(temporary, ec);
    std::fprintf(stdout, "psxrecomp: building derived disc for %s...\n",
                 derived.package_id.c_str());
    if (!run_xdelta_decode(decoder, source, derived.patch, temporary, error)) {
        std::filesystem::remove(temporary, ec);
        return false;
    }
    if (!valid_cached_disc(temporary, derived)) {
        std::filesystem::remove(temporary, ec);
        if (error) *error = derived.package_id +
            ": derived disc has the wrong output size";
        return false;
    }
    if (!sha256_file(temporary, digest, error) || digest != derived.output_sha256) {
        std::filesystem::remove(temporary, ec);
        if (error && digest != derived.output_sha256)
            *error = derived.package_id + ": derived disc checksum failed";
        return false;
    }
    std::filesystem::rename(temporary, cached, ec);
    if (ec) {
        std::filesystem::remove(cached, ec);
        ec.clear();
        std::filesystem::rename(temporary, cached, ec);
    }
    if (ec) {
        std::filesystem::remove(temporary, ec);
        if (error) *error = "cannot publish derived-disc cache: " + ec.message();
        return false;
    }
    std::fprintf(stdout, "psxrecomp: cached derived disc %s\n", cached.string().c_str());
    out = cached;
    return true;
}

template <typename Callback>
int mutate(Callback callback) {
    state().ticket_ready = false;
    ++state().preparation_revision;
    std::string error;
    if (!callback(error)) {
        set_error(error);
        return 0;
    }
    /* Preferences survive closing the launcher, independently of whether the
     * selected content can be prepared or the player chooses PLAY. This saves
     * only the selection; the running simulation keeps its committed plan. */
    if (!state().manager.save_state(&error)) {
        set_error(error);
        return 0;
    }
    if (!record_selection_file(state(), state().loaded_catalog))
        state().catalog_stamped = false;
    if (!state().disc_path.empty())
        state().validation = resolve_with_disc_files(state().manager, state(), true);
    else
        state().validation = {};
    state().error.clear();
    return 1;
}

// Cache expensive image checks while drawing the launcher. Explicit folder
// selection refreshes the result; activation always validates again.
static std::map<std::string, std::pair<bool,std::string>> texture_install_status;
static bool texture_install_check(const ModPackage& package,const std::string& feature,
    std::string& error, bool fresh=false) {
    if(state().manager.feature_option_value(package.id,feature,"replacements")=="false")return true;
    for(const auto& resource:package.resources) {
        if(resource.feature_id!=feature||resource.texture_game_id.empty())continue;
        auto path=state().manager.feature_resource_path(package.id,feature,resource.id);
        char resolved[4096]{},message[1024]{};
        const std::string key=resource.texture_game_id+"\n"+psx_path::utf8(path);
        auto found=texture_install_status.find(key);
        if(fresh||found==texture_install_status.end()) {
            bool ok=gpu_hd_textures_validate_install(psx_path::utf8(path).c_str(),resource.texture_game_id.c_str(),resolved,sizeof resolved,message,sizeof message)!=0;
            found=texture_install_status.insert_or_assign(key,std::make_pair(ok,std::string(message))).first;
        }
        if(!found->second.first){error=found->second.second;return false;}
    }
    return true;
}

/* Feature switch / option edits shared by the launcher ABI provider and the
 * in-game menu host (psx_mod_feature_enable / psx_mod_feature_set_option). */
int feature_enable_impl(const char* package_id, const char* feature_id, int enabled) {
    if (!package_id || !feature_id) return 0;
    return mutate([&](std::string& error) {
        const ModFeature* feature =
            state().manager.selected_feature(package_id, feature_id);
        const auto* package=selected_package(package_id);
        if(enabled && package && !texture_install_check(*package,feature_id,error))return false;
        if (feature && feature->legacy)
            return state().manager.set_enabled(
                package_id, enabled != 0, &error);
        return state().manager.set_feature_enabled(
            package_id, feature_id, enabled != 0, &error);
    });
}

int feature_set_option_impl(const char* package_id, const char* feature_id,
                            const char* option_id, const char* value) {
    if (!package_id || !feature_id || !option_id || !value) return 0;
    return mutate([&](std::string& error) {
        const ModFeature* feature =
            state().manager.selected_feature(package_id, feature_id);
        if (feature && feature->legacy)
            return state().manager.set_option(
                package_id, option_id, value, &error);
        if(std::strcmp(option_id,"replacements")==0 && std::strcmp(value,"true")==0) {
            const auto* package=selected_package(package_id);
            if(package)for(const auto& r:package->resources)if(r.feature_id==feature_id&&!r.texture_game_id.empty()) {
                auto path=state().manager.feature_resource_path(package_id,feature_id,r.id);
                char resolved[4096]{},message[1024]{};
                if(!gpu_hd_textures_validate_install(psx_path::utf8(path).c_str(),r.texture_game_id.c_str(),resolved,sizeof resolved,message,sizeof message)){error=message;return false;}
            }
        }
        return state().manager.set_feature_option(
            package_id, feature_id, option_id, value, &error);
    });
}

#if defined(RECOMP_LAUNCHER)
void copy_text(char* out, size_t capacity, const std::string& value) {
    if (!out || capacity == 0) return;
    std::snprintf(out, capacity, "%s", value.c_str());
}

// Mirror feature visibility in the launcher inventory. Keep user-installed
// packages manageable and leave the resolver's full catalog intact.
bool provider_package_visible(const ModPackage* package) {
    return package && (package->origin != ModPackageOrigin::Bundled ||
        package->features.empty() ||
        std::any_of(package->features.begin(), package->features.end(),
                    [](const ModFeature& feature) { return !feature.hidden; }));
}

int provider_package_count(void*) {
    int count = 0;
    for (const auto& item : state().manager.packages())
        if (provider_package_visible(selected_package(item.first))) ++count;
    return count;
}

int provider_package_get(void*, int index, RecompLauncherCModPackage* out) {
    if (!out || index < 0) return 0;
    const ModPackage* package = nullptr;
    for (const auto& item : state().manager.packages()) {
        const auto* candidate = selected_package(item.first);
        if (provider_package_visible(candidate) && index-- == 0) {
            package = candidate;
            break;
        }
    }
    if (!package) return 0;
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, sizeof(out->id), package->id);
    copy_text(out->version, sizeof(out->version), package->version);
    copy_text(out->name, sizeof(out->name), package->name);
    copy_text(out->author, sizeof(out->author), package->author);
    out->author_link_count = std::min(
        (int)package->author_links.size(), RECOMP_LAUNCHER_MOD_AUTHOR_LINK_MAX);
    for (int i = 0; i < out->author_link_count; ++i) {
        copy_text(out->author_links[i].name, sizeof(out->author_links[i].name),
                  package->author_links[(size_t)i].name);
        copy_text(out->author_links[i].url, sizeof(out->author_links[i].url),
                  package->author_links[(size_t)i].url);
    }
    copy_text(out->description, sizeof(out->description), package->description);
    copy_text(out->license, sizeof(out->license), package->license);
    copy_text(out->source_name, sizeof(out->source_name), package->source_name);
    copy_text(out->source_url, sizeof(out->source_url), package->source_url);
    out->enabled = package_has_enabled_feature(*package);
    out->option_count = (int)package->options.size();
    /* A bundled package is build output. Offering to remove it would succeed
     * and then be silently undone by the next build. */
    out->removable = !package_in_use(*package) &&
                     package->origin == ModPackageOrigin::Installed;
    return 1;
}

int provider_option_get(void*, const char* package_id, int index,
                        RecompLauncherCModOption* out) {
    if (!package_id || !out || index < 0) return 0;
    const ModPackage* package = selected_package(package_id);
    if (!package || (size_t)index >= package->options.size()) return 0;
    const ModOption& option = package->options[(size_t)index];
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, sizeof(out->id), option.id);
    copy_text(out->label, sizeof(out->label), option.label);
    copy_text(out->description, sizeof(out->description), option.description);
    copy_text(out->group, sizeof(out->group), option.group);
    copy_text(out->value, sizeof(out->value), selected_value(*package, option));
    copy_text(out->default_value, sizeof(out->default_value), option.default_value);
    out->type = option.type == ModOptionType::Boolean ? RECOMP_MOD_OPTION_BOOLEAN :
                option.type == ModOptionType::Choice ? RECOMP_MOD_OPTION_CHOICE :
                option.type == ModOptionType::Binding ? RECOMP_MOD_OPTION_BINDING :
                                                       RECOMP_MOD_OPTION_INTEGER;
#ifdef RECOMP_LAUNCHER_HAS_MOD_OPTION_TEXT
    if (option.type == ModOptionType::Decimal) out->type = RECOMP_MOD_OPTION_TEXT;
#endif
    out->slider = option.slider;
    out->allow_wheel = option.allow_wheel;
    out->display_divisor = option.display_divisor;
    out->min_value = option.min_value;
    out->max_value = option.max_value;
    out->step = option.step;
    out->choice_count = (int)option.choices.size();
    out->disabled = option_is_disabled(*package, option) ? 1 : 0;
    return 1;
}

int provider_choice_get(void*, const char* package_id, const char* option_id,
                        int index, RecompLauncherCModChoice* out) {
    if (!package_id || !option_id || !out || index < 0) return 0;
    const ModPackage* package = selected_package(package_id);
    if (!package) return 0;
    const auto option = std::find_if(package->options.begin(), package->options.end(),
        [&](const ModOption& value) { return value.id == option_id; });
    if (option == package->options.end() || (size_t)index >= option->choices.size()) return 0;
    std::memset(out, 0, sizeof(*out));
    copy_text(out->value, sizeof(out->value), option->choices[(size_t)index].value);
    copy_text(out->label, sizeof(out->label), option->choices[(size_t)index].label);
    return 1;
}

template <typename Callback>
int mutate(Callback callback);

bool title_lobby_feature(const std::string& package, const std::string& feature) {
    const auto* profile = psx_mod_netplay_profile();
    return !netplay_lobby_view || !profile || !profile->loading_plugin_id ||
        psx_mod_netplay_loading_feature(package.c_str(), feature.c_str());
}

bool provider_feature_at(int index, const ModPackage*& package,
                         const ModFeature*& feature) {
    if (index < 0) return false;
    for (const auto& [package_id, versions] : state().manager.packages()) {
        (void)versions;
        const ModPackage* selected = selected_package(package_id);
        if (!selected) continue;
        for (const ModFeature& candidate : selected->features) {
            if (!title_lobby_feature(package_id, candidate.id)) continue;
            if (index-- == 0) {
                package = selected;
                feature = &candidate;
                return true;
            }
        }
    }
    return false;
}

std::vector<const ModOption*> provider_feature_options(
    const ModPackage& package, const std::string& feature_id) {
    std::vector<const ModOption*> out;
    for (const ModOption& option : package.options)
        if (option.feature_id == feature_id) out.push_back(&option);
    return out;
}

bool diagnostic_matches(const ModResolution::Diagnostic& diagnostic,
                        const std::string& package_id,
                        const std::string& feature_id) {
    return (diagnostic.package_id == package_id &&
            diagnostic.feature_id == feature_id) ||
           (diagnostic.other_package_id == package_id &&
            diagnostic.other_feature_id == feature_id);
}

int provider_feature_count(void*) {
    int count = 0;
    for (const auto& [package_id, versions] : state().manager.packages()) {
        (void)versions;
        const ModPackage* package = selected_package(package_id);
        if (package) for (const auto& feature : package->features)
            if (title_lobby_feature(package_id, feature.id)) ++count;
    }
    return count;
}

int provider_feature_get(void*, int index, RecompLauncherCModFeature* out) {
    if (!out) return 0;
    const ModPackage* package = nullptr;
    const ModFeature* feature = nullptr;
    if (!provider_feature_at(index, package, feature)) return 0;
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, sizeof(out->id), feature->id);
    copy_text(out->package_id, sizeof(out->package_id), package->id);
    copy_text(out->package_version, sizeof(out->package_version), package->version);
    copy_text(out->package_name, sizeof(out->package_name), package->name);
    copy_text(out->name, sizeof(out->name), feature->name);
    copy_text(out->author, sizeof(out->author),
              feature->author.empty() ? package->author : feature->author);
    out->author_link_count = std::min(
        (int)package->author_links.size(), RECOMP_LAUNCHER_MOD_AUTHOR_LINK_MAX);
    for (int i = 0; i < out->author_link_count; ++i) {
        copy_text(out->author_links[i].name, sizeof(out->author_links[i].name),
                  package->author_links[(size_t)i].name);
        copy_text(out->author_links[i].url, sizeof(out->author_links[i].url),
                  package->author_links[(size_t)i].url);
    }
    copy_text(out->description, sizeof(out->description), feature->description);
    copy_text(out->source_name, sizeof(out->source_name), package->source_name);
    copy_text(out->source_url, sizeof(out->source_url), package->source_url);
    copy_text(out->group, sizeof(out->group), feature->group);
    out->hidden = feature->hidden ? 1 : 0;
#if defined(RECOMP_LAUNCHER_HAS_QUICK_MODS)
    out->quick = state().manager.quick_visible(package->id, feature->id) ? 1 : 0;
#endif
    switch (feature->channel) {
        case ModChannel::Experimental:
            out->channel = RECOMP_MOD_CHANNEL_EXPERIMENTAL;
            break;
        case ModChannel::Developer:
            /* Only reachable on a local developer build: a shipped catalog
             * carries no developer-channel feature to report. */
            out->channel = RECOMP_MOD_CHANNEL_DEVELOPER;
            break;
        case ModChannel::Stable:
            out->channel = RECOMP_MOD_CHANNEL_STABLE;
            break;
    }
    out->enabled =
        state().manager.feature_enabled(package->id, feature->id) ? 1 : 0;
#if defined(RECOMP_LAUNCHER_HAS_MOD_VSYNC_OFF)
    out->forces_vsync_off =
        (feature->vsync_off ||
         vsync_forced_features().count(package->id + "/" + feature->id)) ? 1 : 0;
#endif
    out->option_count =
        (int)provider_feature_options(*package, feature->id).size();
    for (const ModResolution::Diagnostic& diagnostic :
         state().validation.diagnostics) {
        if (!diagnostic_matches(diagnostic, package->id, feature->id)) continue;
        out->has_error = 1;
        copy_text(out->status, sizeof(out->status), diagnostic.message);
        break;
    }
    /* A switched-off feature's status file may be stale ("active"), so only
     * an enabled feature without a validation error shows it. */
    if (!out->has_error && out->enabled && !feature->status_file.empty())
        copy_text(out->status, sizeof(out->status),
                  mod_feature_status_text(state().manager.root().parent_path(),
                                          feature->status_file));
    return 1;
}

int provider_feature_option_get(void*, const char* package_id,
                                const char* feature_id, int index,
                                RecompLauncherCModOption* out) {
    if (!package_id || !feature_id || !out || index < 0) return 0;
    const ModPackage* package = selected_package(package_id);
    if (!package) return 0;
    const auto options = provider_feature_options(*package, feature_id);
    if ((size_t)index >= options.size()) return 0;
    const ModOption& option = *options[(size_t)index];
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, sizeof(out->id), option.id);
    copy_text(out->label, sizeof(out->label), option.label);
    copy_text(out->description, sizeof(out->description), option.description);
    copy_text(out->group, sizeof(out->group), option.group);
    copy_text(out->value, sizeof(out->value),
              state().manager.feature_option_value(
                  package_id, feature_id, option.id));
    copy_text(out->default_value, sizeof(out->default_value),
              option.default_value);
    out->type = option.type == ModOptionType::Boolean
        ? RECOMP_MOD_OPTION_BOOLEAN
        : option.type == ModOptionType::Choice
            ? RECOMP_MOD_OPTION_CHOICE : option.type == ModOptionType::Binding
                ? RECOMP_MOD_OPTION_BINDING : RECOMP_MOD_OPTION_INTEGER;
#ifdef RECOMP_LAUNCHER_HAS_MOD_OPTION_TEXT
    if (option.type == ModOptionType::Decimal) out->type = RECOMP_MOD_OPTION_TEXT;
#endif
    out->slider = option.slider;
    out->allow_wheel = option.allow_wheel;
    out->display_divisor = option.display_divisor;
    out->min_value = option.min_value;
    out->max_value = option.max_value;
    out->step = option.step;
    out->choice_count = (int)option.choices.size();
    out->disabled = option_is_disabled(*package, option) ? 1 : 0;
    return 1;
}

int provider_feature_choice_get(void*, const char* package_id,
                                const char* feature_id,
                                const char* option_id, int index,
                                RecompLauncherCModChoice* out) {
    if (!package_id || !feature_id || !option_id || !out || index < 0)
        return 0;
    const ModPackage* package = selected_package(package_id);
    if (!package) return 0;
    const auto option = std::find_if(
        package->options.begin(), package->options.end(),
        [&](const ModOption& value) {
            return value.feature_id == feature_id && value.id == option_id;
        });
    if (option == package->options.end() ||
        (size_t)index >= option->choices.size()) return 0;
    std::memset(out, 0, sizeof(*out));
    copy_text(out->value, sizeof(out->value),
              option->choices[(size_t)index].value);
    copy_text(out->label, sizeof(out->label),
              option->choices[(size_t)index].label);
    return 1;
}

int provider_feature_enable(void*, const char* package_id,
                            const char* feature_id, int enabled) {
    return feature_enable_impl(package_id, feature_id, enabled);
}

int provider_feature_set_option(void*, const char* package_id,
                                const char* feature_id,
                                const char* option_id,
                                const char* value) {
    return feature_set_option_impl(package_id, feature_id, option_id, value);
}

#if defined(RECOMP_LAUNCHER_HAS_QUICK_MODS)
/* Quick Mods card membership only: saved to state.toml without touching
 * activation, the preparation ticket or the execution fingerprint. */
int provider_feature_set_quick(void*, const char* package_id,
                               const char* feature_id, int quick) {
    if (!package_id || !feature_id) return 0;
    std::string error;
    if (!state().manager.set_quick_visible(package_id, feature_id, quick != 0, &error)) {
        set_error(error);
        return 0;
    }
    return 1;
}
#endif

int provider_feature_resource_count(void*, const char* package_id,
                                    const char* feature_id) {
    if (!package_id || !feature_id) return 0;
    const ModPackage* package = selected_package(package_id);
    if (!package) return 0;
    return (int)std::count_if(
        package->resources.begin(), package->resources.end(),
        [&](const ModResource& resource) {
            return resource.feature_id == feature_id && !resource.hidden &&
                state().manager.feature_resource_active(package_id, feature_id, resource.id);
        });
}

int provider_feature_resource_get(void*, const char* package_id,
                                  const char* feature_id, int index,
                                  RecompLauncherCModResource* out) {
    if (!package_id || !feature_id || !out || index < 0) return 0;
    const ModPackage* package = selected_package(package_id);
    if (!package) return 0;
    for (const ModResource& resource : package->resources) {
        if (resource.feature_id != feature_id || resource.hidden ||
            !state().manager.feature_resource_active(package_id, feature_id, resource.id)) continue;
        if (index-- != 0) continue;
        const std::filesystem::path path =
            state().manager.feature_resource_path(
                package_id, feature_id, resource.id);
        std::error_code ec;
        const bool directory =
            resource.format == "directory" || resource.format == "folder";
        bool verified = !path.empty() &&
            (directory ? std::filesystem::is_directory(path, ec)
                       : std::filesystem::is_regular_file(path, ec));
        std::memset(out, 0, sizeof(*out));
        copy_text(out->id, sizeof(out->id), resource.id);
        copy_text(out->label, sizeof(out->label), resource.label);
        copy_text(out->description, sizeof(out->description),
                  resource.description);
        copy_text(out->path, sizeof(out->path), psx_path::utf8(path));
        copy_text(out->status, sizeof(out->status),
                  path.empty() ? "Not selected" :
                      (verified ? "Selected" : "Selected path is missing"));
        copy_text(out->file_patterns, sizeof(out->file_patterns),
                  resource.file_patterns);
        copy_text(out->file_description, sizeof(out->file_description),
                  resource.file_description);
        if(!resource.texture_game_id.empty()) {
            const std::string key=resource.texture_game_id+"\n"+psx_path::utf8(path);
            auto found=texture_install_status.find(key);
            if(found==texture_install_status.end()) {
                char resolved[4096]{},message[1024]{};
                bool ok=gpu_hd_textures_validate_install(psx_path::utf8(path).c_str(),resource.texture_game_id.c_str(),resolved,sizeof resolved,message,sizeof message)!=0;
                found=texture_install_status.emplace(key,std::make_pair(ok,std::string(message))).first;
            }
            verified=found->second.first;
            copy_text(out->status,sizeof(out->status),found->second.second);
        }
        out->required = resource.required ? 1 : 0;
        out->verified = verified ? 1 : 0;
        copy_text(out->format, sizeof(out->format), resource.format);
        return 1;
    }
    return 0;
}

int provider_feature_resource_set_path(void*, const char* package_id,
                                       const char* feature_id,
                                       const char* resource_id,
                                       const char* path) {
    if (!package_id || !feature_id || !resource_id || !path) return 0;
    return mutate([&](std::string& error) {
        std::string selected=path;
        const auto* package=selected_package(package_id);
        if(package && path[0])for(const auto& resource:package->resources) {
            if(resource.feature_id!=feature_id||resource.id!=resource_id||resource.texture_game_id.empty())continue;
            texture_install_status.clear();
            if(state().manager.feature_option_value(package_id,feature_id,"replacements")=="false")continue;
            char resolved[4096]{},message[1024]{};
            if(!gpu_hd_textures_validate_install(path,resource.texture_game_id.c_str(),resolved,sizeof resolved,message,sizeof message)){error=message;return false;}
            selected=resolved;
        }
        return state().manager.set_feature_resource_path(
            package_id, feature_id, resource_id,
            std::filesystem::u8path(selected), &error);
    });
}

int provider_diagnostic_count(void*, const char* package_id,
                              const char* feature_id) {
    if (!package_id || !feature_id) return 0;
    return (int)std::count_if(
        state().validation.diagnostics.begin(),
        state().validation.diagnostics.end(),
        [&](const ModResolution::Diagnostic& diagnostic) {
            return diagnostic_matches(diagnostic, package_id, feature_id);
        });
}

int provider_diagnostic_get(void*, const char* package_id,
                            const char* feature_id, int index,
                            RecompLauncherCModDiagnostic* out) {
    if (!package_id || !feature_id || !out || index < 0) return 0;
    for (const ModResolution::Diagnostic& diagnostic :
         state().validation.diagnostics) {
        if (!diagnostic_matches(diagnostic, package_id, feature_id)) continue;
        if (index-- != 0) continue;
        std::memset(out, 0, sizeof(*out));
        out->severity = 2;
        copy_text(out->resource, sizeof(out->resource), diagnostic.resource);
        copy_text(out->message, sizeof(out->message), diagnostic.message);
        const bool primary = diagnostic.package_id == package_id &&
                             diagnostic.feature_id == feature_id;
        copy_text(out->related_package_id, sizeof(out->related_package_id),
                  primary ? diagnostic.other_package_id :
                            diagnostic.package_id);
        copy_text(out->related_feature_id, sizeof(out->related_feature_id),
                  primary ? diagnostic.other_feature_id :
                            diagnostic.feature_id);
        return 1;
    }
    return 0;
}

int provider_version_count(void*, const char* package_id) {
    if (!package_id) return 0;
    const auto package = state().manager.packages().find(package_id);
    return package == state().manager.packages().end() ? 0 : (int)package->second.size();
}

int provider_version_get(void*, const char* package_id, int index,
                         RecompLauncherCModVersion* out) {
    if (!package_id || !out || index < 0) return 0;
    const auto package = state().manager.packages().find(package_id);
    if (package == state().manager.packages().end() ||
        (size_t)index >= package->second.size()) return 0;
    auto version = package->second.begin();
    std::advance(version, index);
    std::memset(out, 0, sizeof(*out));
    copy_text(out->version, sizeof(out->version), version->first);
    const ModPackage* selected = selected_package(package_id);
    out->selected = selected && selected->version == version->first;
    out->removable = (!out->selected || !selected ||
                      !package_in_use(*selected)) &&
                     version->second.origin == ModPackageOrigin::Installed;
    return 1;
}


int provider_install(void*, const char* path) {
    if (!path) return 0;
    return mutate([&](std::string& error) {
        std::string id, version;
        if (!state().manager.install_archive(path, &id, &version, &error)) return false;
        if (!state().manager.scan(&error)) return false;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
        state().catalog_stamped = catalog_files(state(), state().loaded_catalog);
#endif
        return state().manager.select_version(id, version, &error);
    });
}

int provider_remove(void*, const char* id, const char* version) {
    if (!id || !version) return 0;
    return mutate([&](std::string& error) {
        if (!state().manager.remove_version(id, version, &error)) return false;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
        state().catalog_stamped = catalog_files(state(), state().loaded_catalog);
#endif
        return true;
    });
}

int provider_enable(void*, const char* id, int enabled) {
    if (!id) return 0;
    return mutate([&](std::string& error) {
        return state().manager.set_enabled(id, enabled != 0, &error);
    });
}

int provider_select(void*, const char* id, const char* version) {
    if (!id || !version) return 0;
    return mutate([&](std::string& error) {
        return state().manager.select_version(id, version, &error);
    });
}

int provider_set_option(void*, const char* id, const char* option, const char* value) {
    if (!id || !option || !value) return 0;
    return mutate([&](std::string& error) {
        return state().manager.set_option(id, option, value, &error);
    });
}

int provider_commit(void*, const char* image_path) {
    HostLaunchTimingScope timing(HOST_LAUNCH_PROVIDER_COMMIT);
    std::string error;
    const bool ok = mod_runtime_prepare_for_launcher(
        image_path ? std::filesystem::path(image_path) : std::filesystem::path(), &error);
    if (!ok) {
        set_error(error);
        return 0;
    }
    state().error.clear();
    timing.success();
    return 1;
}

int provider_commit_netplay(void*, const char* image_path) {
    HostLaunchTimingScope timing(HOST_LAUNCH_PROVIDER_NETPLAY_COMMIT);
    std::string error;
    if (!required_original_disc_matches(image_path ? std::filesystem::path(image_path) :
            std::filesystem::path(), &error)) {
        set_error(error);
        return 0;
    }
    /* Trusted title profiles take precedence over optional package negotiation. */
    if (!(psx_mod_netplay_profile()
            ? mod_runtime_commit_netplay(image_path ? std::filesystem::path(image_path) :
                                         std::filesystem::path(), &error)
            : mod_runtime_netplay_content_negotiation()
            ? mod_runtime_commit_for_netplay(image_path ? std::filesystem::path(image_path) :
                                             std::filesystem::path(), &error)
            : mod_runtime_clear_for_netplay(&error))) {
        set_error(error);
        return 0;
    }
    state().error.clear();
    timing.success();
    return 1;
}

const char* provider_error(void*) {
    return state().error.c_str();
}

RecompLauncherCModProvider provider = {
    nullptr,
    provider_package_count,
    provider_package_get,
    provider_option_get,
    provider_choice_get,
    provider_version_count,
    provider_version_get,
#ifdef PSX_SPEEDRUN
    nullptr, nullptr,
#else
    provider_install,
    provider_remove,
#endif
    provider_enable,
    provider_select,
    provider_set_option,
    provider_commit,
    provider_error,
    provider_feature_count,
    provider_feature_get,
    provider_feature_option_get,
    provider_feature_choice_get,
    provider_feature_enable,
    provider_feature_set_option,
    provider_diagnostic_count,
    provider_diagnostic_get,
    nullptr, /* archive_extension — PSX defaults */
    nullptr, /* archive_description */
    provider_commit_netplay,
    provider_feature_resource_count,
    provider_feature_resource_get,
    provider_feature_resource_set_path,
};
#endif

} // namespace

static std::optional<ModPackageManager> offline_manager_before_netplay;
static bool netplay_content_negotiation_enabled = false;

void mod_runtime_set_netplay_lobby_view(bool active) { netplay_lobby_view = active; }

static ModPackageManager title_loading_selection(const ModPackageManager& source) {
    auto selected = source;
    const auto* profile = psx_mod_netplay_profile();
    for (const auto& [id, versions] : source.packages()) {
        (void)versions;
        const auto* package = source.selected_package(id);
        if (!package) continue;
        if (!profile || id != profile->loading_package_id) selected.set_enabled(id, false);
        for (const auto& feature : package->features)
            if (!psx_mod_netplay_loading_feature(id.c_str(), feature.id.c_str()))
                selected.set_feature_enabled(id, feature.id, false);
    }
    return selected;
}

static bool verify_title_loading_disc(RuntimeMods& s,
                                      const std::filesystem::path& disc_path,
                                      std::string* error) {
    s.disc_path = disc_path;
    s.disc_sha256.clear();
    return measured_disc_digest(disc_path, s.disc_sha256, error);
}

void mod_runtime_set_netplay_content_negotiation(bool enabled) {
    netplay_content_negotiation_enabled = enabled;
}

bool mod_runtime_netplay_content_negotiation() {
    return netplay_content_negotiation_enabled;
}

/* Live option overrides (psx_mod_set_option_live) belong to one session's
 * plan: initialising the runtime, committing a plan or switching to the
 * netplay plan drops them, so a new plan's committed values are what the
 * API answers (defined with the overrides below). */
void reset_live_option_overrides();

bool mod_runtime_initialize(const std::filesystem::path& root,
                            const std::string& game_id,
                            uint32_t game_entry_pc,
                            const std::filesystem::path& exe_path,
                            std::string* error) {
    psx_mod_set_disc_request_provider(nullptr);
    mod_runtime_set_mounted_disc_resolver(nullptr, nullptr);
    psx_mod_netplay_set_active(0);
    (void)psx_mod_netplay_set_options_identity("");
    RuntimeMods& s = state();
    s.ticket_ready = false;
    ++s.preparation_revision;
    offline_manager_before_netplay.reset();
    mod_runtime_set_session_plan_fp({});
    s.manager.set_root({});
    clear_function_entry_hooks();
    s.disc_extents.clear();
    s.derived_disc_patches.clear();
    s.derived_disc_storage.clear();
    s.audio_tracks.clear();
    s.extent_start = 0;
    psx_mod_clear_function_replacements();
    s.plan = {};
    s.plan_committed = false;
    reset_live_option_overrides();  /* a new plan ends the last session's live values */
    s.validation = {};
    s.raw_disc_index.clear();
    s.user_disc_index.clear();
    s.raw_overlay_index.clear();
    s.user_overlay_index.clear();
    s.game_id.clear();
    s.error.clear();
    s.exe_sha256.clear();
    s.disc_sha256.clear();
    s.disc_files_source_identity.clear();
    s.disc_files.clear();
    s.disc_path.clear();
    s.effective_disc_path.clear();
    s.entry_phys = 0;
    s.initialized = false;
    s.main_applied = false;
    s.disc_enabled = false;
    s.disc_guard_failed = false;
    s.manager.set_root(root);
    // Optional comma-separated trusted title policy, stronger than omitting
    // bundled manifests: stale/installed copies cannot reactivate these ids.
#ifdef PSX_MOD_DISABLED_PACKAGES
    std::vector<std::string> disabled_packages;
    std::istringstream disabled_stream(PSX_MOD_DISABLED_PACKAGES);
    for (std::string id; std::getline(disabled_stream, id, ','); )
        if (!id.empty()) disabled_packages.push_back(id);
    s.manager.set_disabled_packages(std::move(disabled_packages));
#else
    s.manager.set_disabled_packages({});
#endif
    s.game_id = game_id;
    s.entry_phys = game_entry_pc & 0x1FFFFFFFu;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    std::map<std::filesystem::path, std::string> catalog_before;
    const bool catalog_before_stamped = catalog_files(s, catalog_before);
#endif
    if (!s.manager.scan(&s.error) || !s.manager.load_state(&s.error)) {
        if (error) *error = s.error;
        return false;
    }
    /* A manifest that fails to parse used to be skipped in silence, so a mod
     * author's typo produced a mod that simply did not exist. Name every one. */
    for (const std::string& scan_error : s.manager.scan_errors())
        std::fprintf(stderr, "psxrecomp: mod manifest ignored: %s\n",
                     scan_error.c_str());
    /* state.toml may name a package this catalog does not hold (removed,
     * stripped from a release, or a builtin the title excludes). resolve()
     * never visits it and save_state() keeps it; say so once. The former
     * built-in setting mods are player settings now (settings.toml); their
     * saved choices were preserved into absent Settings keys before startup
     * applied player preferences; these retired packages stay inactive. */
    static const char* const kFormerSettingMods[] = {
        "psx.enhancement.internal-resolution", "psx.enhancement.crt-filter",
        "psx.enhancement.image-filtering",     "psx.enhancement.enhanced-audio",
        "psx.enhancement.post-processing",     "psx.enhancement.pgxp",
        "psx.feature.rewind",
    };
    for (const std::string& dormant : s.manager.dormant_selections()) {
        bool former_setting = false;
        for (const char* id : kFormerSettingMods)
            if (dormant == id) former_setting = true;
        if (former_setting)
            std::fprintf(stdout,
                         "psxrecomp: retired mod selection kept inactive: %s "
                         "is now controlled by Settings\n",
                         dormant.c_str());
        else
            std::fprintf(stdout,
                         "psxrecomp: mod selection kept but inactive: %s is not "
                         "in this build's mod catalog\n",
                         dormant.c_str());
    }
    /* psx.hd-textures has a shared directory-resource contract, independent of
     * the title package id. Keep owner files outside the build-owned bundled
     * tree, and give the launcher a useful Open folder action on first use. */
    std::string texture_game_id = game_id;
    for (char& c : texture_game_id)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_')
            c = '_';
    if (texture_game_id.empty()) texture_game_id = "game";
    for (const auto& entry : s.manager.packages()) {
        const ModPackage* package = s.manager.selected_package(entry.first);
        if (!package || !std::any_of(package->targets.begin(), package->targets.end(),
                [&](const ModTarget& target) {
                    return target.game_id == game_id || target.game_id == "*";
                })) continue;
        for (const ModPlugin& plugin : package->plugins) {
            if (plugin.id != "psx.hd-textures" ||
                !s.manager.feature_resource_path(package->id, plugin.feature_id, "pack").empty())
                continue;
            const auto resource = std::find_if(package->resources.begin(), package->resources.end(),
                [&](const ModResource& r) {
                    return r.feature_id == plugin.feature_id && r.id == "pack" &&
                        (r.format == "directory" || r.format == "folder");
                });
            if (resource == package->resources.end()) continue;
            std::error_code ec;
            std::string directory_error;
            if (!s.manager.set_generated_feature_resource_default(package->id,
                    plugin.feature_id, "pack", std::filesystem::path("texture-packs") / texture_game_id,
                    &directory_error)) {
                std::fprintf(stderr, "psxrecomp: texture pack folder: %s\n", directory_error.c_str());
                continue;
            }
            const auto pack = s.manager.feature_resource_path(package->id, plugin.feature_id, "pack");
            if (!ec) std::filesystem::create_directories(pack / "replacements", ec);
            if (!ec) std::filesystem::create_directories(pack / "dumps", ec);
            if (ec) {
                std::fprintf(stderr, "psxrecomp: texture pack folder: %s\n",
                    ec.message().c_str());
            }
        }
    }
    if (!sha256_file(exe_path, s.exe_sha256, &s.error)) {
        /* Release installs commonly do not carry a loose PS-X EXE; game-id and
         * expected-byte guards remain available in that case. */
        s.exe_sha256.clear();
        s.error.clear();
    }
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    s.catalog_stamped = catalog_before_stamped && catalog_files(s, s.loaded_catalog) &&
        catalog_before == s.loaded_catalog;
#endif
    s.initialized = true;
    return true;
}

/* Drop the session's mod plan before a netplay commit installs its own, or
 * when a netplay session ends. Silent: only the caller knows whether the
 * session it leaves behind is vanilla. */
static void clear_session_plan(std::string* error) {
    mod_reset_plugin_sessions();
    psx_mod_netplay_set_active(0);
    psx_mod_netplay_set_loading(0);
    (void)psx_mod_netplay_set_options_identity("");
    state().ticket_ready = false;
    ++state().preparation_revision;
    RuntimeMods& s = state();
    if (!s.initialized) {
        if (error) error->clear();
        return;
    }
    clear_function_entry_hooks();
    s.disc_extents.clear();
    s.derived_disc_patches.clear();
    s.derived_disc_storage.clear();
    s.audio_tracks.clear();
    s.extent_start = 0;
    s.plan = {};
    s.plan_committed = true; // Explicit vanilla session, not unresolved preparation.
    reset_live_option_overrides();  /* a new plan ends the last session's live values */
    psx_mod_clear_function_replacements();
    s.validation = {};
    s.raw_disc_index.clear();
    s.user_disc_index.clear();
    s.raw_overlay_index.clear();
    s.user_overlay_index.clear();
    s.effective_disc_path.clear();
    s.main_applied = false;
    s.disc_enabled = false;
    s.disc_guard_failed = false;
    s.netplay_view_plan = false;
    s.error.clear();
    /* Clearing s.plan is enough for activation/vblank callbacks — they only
     * run while something iterates the plan. Function overrides are armed
     * into func_override.c's own table with the dispatcher hook installed,
     * so they survive a cleared plan and keep firing unless explicitly
     * disarmed. That matters most on the rematch path (main.cpp jumps to
     * session_reboot, which is PAST mod_runtime_activate_plugins and
     * func_override_install), where a modded session entering netplay would
     * otherwise print the vanilla banner and still run its overrides —
     * diverging from a peer without the mod. Also re-arm-able: dropping the
     * armed flag lets a later plan register the same override again. */
    const int disarmed = func_override_reset_package_armed();
    (void)disarmed;
    for (FunctionOverridePlugin& pending : function_override_plugins())
            pending.armed = false;
    if (error) error->clear();
}

/* Say so only for a session that really runs no mods: a title profile or the
 * player's own-view features, installed after the clear, announce
 * themselves. A runtime without a mod catalog has nothing to clear. */
static void announce_vanilla_netplay() {
    if (state().initialized)
        std::fprintf(stdout, "psxrecomp: mods cleared for netplay (vanilla session)\n");
}

bool mod_runtime_clear_for_netplay(std::string* error) {
    clear_session_plan(error);
    announce_vanilla_netplay();
    return true;
}

static void feat_token_split(const std::string& token, std::string& name,
                             std::string& opts);
static bool feat_csv_apply_options(ModPackageManager& mgr,
                                   const std::string& package_id,
                                   const std::string& feature_id,
                                   const char* csv, std::string* error);

static bool prepare_profile_settings(const PSXModNetplayProfile* profile,
                                      const PsxLobbyMatchCaps* caps,
                                      ModResolution& plan,
                                      std::string& options_identity,
                                      std::string* error) {
    RuntimeMods& s = state();
    if (!s.initialized) {
        if (error) *error = "Title netplay settings catalog is not initialized";
        return false;
    }
    options_identity.clear();
    if (profile->settings_package_id) {
        const ModPackage* package = s.manager.selected_package(profile->settings_package_id);
        if (!package || std::none_of(package->features.begin(), package->features.end(),
                [&](const ModFeature& feature) { return feature.id == profile->settings_feature_id; })) {
            if (error) *error = "Title netplay settings feature is not installed";
            return false;
        }
        ModPackageManager settings = s.manager;
        if (!settings.set_feature_enabled(package->id, profile->settings_feature_id, true, error))
            return false;
        const bool host_options = caps && caps->valid && caps->mod_count != 0;
        if (host_options) {
            if (caps->mod_count != 1 || package->id != caps->mods[0].id ||
                package->version != caps->mods[0].ver) {
                if (error) *error = "Title netplay profile accepts only its declared settings package";
                return false;
            }
            std::string feature, options;
            const std::string token = caps->mods[0].feats;
            feat_token_split(token, feature, options);
            if (feature != profile->settings_feature_id || token.find(',') != std::string::npos) {
                if (error) *error = "Title netplay profile accepts only its declared settings feature";
                return false;
            }
        }
        for (const ModOption& option : package->options) {
            if (option.feature_id != profile->settings_feature_id) continue;
            const std::string value = host_options ? option.default_value :
                s.manager.feature_option_value(package->id, option.feature_id, option.id);
            if (!settings.set_feature_option(package->id, option.feature_id, option.id, value, error))
                return false;
        }
        if (host_options && !feat_csv_apply_options(settings, package->id,
                profile->settings_feature_id, caps->mods[0].feats, error)) return false;
        ModSelection selection;
        selection.version = package->version;
        ModFeatureSelection& feature = selection.features[profile->settings_feature_id];
        feature.enabled = feature.has_enabled = true;
        for (const ModOption& option : package->options)
            if (option.feature_id == profile->settings_feature_id)
                feature.values[option.id] = settings.feature_option_value(
                    package->id, option.feature_id, option.id);
        plan.selections[package->id] = std::move(selection);
        std::string identity = "psx-trusted-settings-v1\n" + package->id + "\n" +
            package->version + "\n" + profile->settings_feature_id + "\n";
        for (const auto& value : plan.selections[package->id].features[profile->settings_feature_id].values)
            identity += value.first + "=" + value.second + "\n";
        uint8_t digest[32];
        psx_sha256_compute(reinterpret_cast<const uint8_t*>(identity.data()), identity.size(), digest);
        static const char hex[] = "0123456789abcdef";
        for (uint8_t value : digest) {
            options_identity += hex[value >> 4];
            options_identity += hex[value & 15];
        }
    }
    return true;
}

static bool prepare_resources(const std::filesystem::path& disc_path, std::string* error,
                              bool require_disc_identity, ModPackageManager* selection);
static bool netplay_resources_verified(const ModResolution& plan, std::string* error);

/* Loading profiles use the existing lobby's one optional package offer.
 * Settings-only profiles below retain their established canonical codec. */
static bool prepare_profile_loader(const PSXModNetplayProfile* profile,
                                    const PsxLobbyMatchCaps* caps,
                                    const std::filesystem::path& disc_path,
                                    ModResolution& plan, std::string& identity,
                                    ModPackageManager& selected, bool& loading,
                                    std::string* error) {
    RuntimeMods& s = state();
    selected = title_loading_selection(s.manager);
    if (caps && caps->valid) {
        if (caps->mod_count < 0 || caps->mod_count > 1 ||
            (caps->mod_count == 1 &&
             (std::strcmp(caps->mods[0].id, profile->loading_package_id) ||
              std::strcmp(caps->mods[0].feats, profile->loading_feature_id)))) {
            if (error) *error = "Unsupported mod in the title netplay loading plan";
            return false;
        }
        if (caps->mod_count == 1 && !selected.select_version(profile->loading_package_id,
                caps->mods[0].ver, error)) return false;
        if (!selected.set_feature_enabled(profile->loading_package_id,
                profile->loading_feature_id, caps->mod_count == 1, error)) return false;
    }
    loading = selected.feature_enabled(profile->loading_package_id, profile->loading_feature_id);
    if (!verify_title_loading_disc(s, disc_path, error)) return false;
    if (!prepare_resources(disc_path, error, true, &selected)) return false;
    plan = resolve_with_disc_files(selected, s);
    if (!plan.ok) {
        if (error) *error = plan.errors.empty() ? "Invalid title loading plan" : plan.errors.front();
        return false;
    }
    if (plan.plugins.size() != (loading ? 1u : 0u) ||
        (loading && (plan.plugins[0].id != profile->loading_plugin_id ||
                     !mod_plugin_registered(profile->loading_plugin_id)))) {
        if (error) *error = "Title loading provider is unavailable or differs from the profile";
        return false;
    }
    if (!netplay_resources_verified(plan, error)) return false;
    if (caps && caps->valid && caps->mod_count == 1 && plan.fingerprint != caps->mod_plan_fp) {
        if (error) *error = "Title loading option differs from the host's verified plan";
        return false;
    }
    identity = plan.fingerprint;
    return true;
}

bool mod_runtime_netplay_settings_fingerprint(const PsxLobbyMatchCaps& caps,
                                               std::string& fingerprint,
                                               std::string* error) {
    fingerprint.clear();
    const PSXModNetplayProfile* profile = psx_mod_netplay_profile();
    if (!profile || !profile->settings_package_id || !caps.valid || caps.mod_count != 1) {
        if (error) *error = "Title netplay settings offer is missing";
        return false;
    }
    ModResolution plan;
    return prepare_profile_settings(profile, &caps, plan, fingerprint, error);
}

static bool prepare_profile_content(const PSXModNetplayProfile* profile,
                                    const PsxLobbyMatchCaps* caps,
                                    const std::filesystem::path& disc_path,
                                    ModResolution& plan, std::string& options_identity,
                                    std::string& offer_identity,
                                    std::optional<ModPackageManager>& selection,
                                    std::string* error);
struct PreparedPlanInputs;
static bool install_plan(RuntimeMods& s, ModResolution plan,
                         bool save_selection, bool verify_netplay,
                         std::string* error, const PreparedPlanInputs* inputs);

bool mod_runtime_commit_netplay(const std::filesystem::path& disc_path,
                                std::string* error) {
    const PSXModNetplayProfile* profile = psx_mod_netplay_profile();
    if (!profile) return mod_runtime_clear_for_netplay(error);
    clear_session_plan(error);
    RuntimeMods& s = state();
    if (!s.initialized || !mod_plugin_registered(profile->plugin_id)) {
        if (error) *error = "Title netplay simulation plugin is not registered";
        return false;
    }
    ModResolution plan;
    std::string options_identity;
    const PsxLobbyMatchCaps* caps = psx_lobby_match_caps();
    ModPackageManager loader_selection;
    std::optional<ModPackageManager> content_selection;
    std::string content_identity;
    bool loading = false;
    if (profile->loading_plugin_id) {
        if (!prepare_profile_loader(profile, caps, disc_path, plan, options_identity,
                                    loader_selection, loading, error)) return false;
    } else if (profile->content_feature_count) {
        if (!prepare_profile_content(profile, caps, disc_path, plan, options_identity,
                                     content_identity, content_selection, error)) return false;
    } else if (!prepare_profile_settings(profile, caps, plan, options_identity, error)) return false;
    const std::string& offer_identity = content_identity.empty() ? options_identity : content_identity;
    if (profile->settings_package_id && caps && caps->valid && caps->mod_count != 0 &&
        offer_identity != caps->mod_plan_fp) {
        if (error) *error = profile->content_feature_count
            ? "Title netplay settings or verified content differs from the host offer"
            : "Title netplay settings fingerprint does not match the host offer";
        return false;
    }
    const bool option_renderer = profile->renderer_option_id &&
        s.manager.feature_option_value(plan, profile->settings_package_id,
            profile->settings_feature_id, profile->renderer_option_id) == profile->renderer_option_value;
    const char* renderer = psx_mod_netplay_aspect() || option_renderer
        ? profile->widescreen_plugin_id : nullptr;
    if (renderer && !mod_plugin_registered(renderer)) {
        if (error) *error = "Title netplay renderer plugin is not registered";
        return false;
    }
    if (!profile->settings_package_id && !profile->loading_plugin_id &&
        caps && caps->valid && caps->mod_count != 0) {
        if (error) *error = "Title netplay profile does not accept package mod plans";
        return false;
    }
    if (!psx_mod_netplay_set_options_identity(options_identity.c_str())) {
        if (error) *error = "Title netplay settings identity is invalid";
        return false;
    }
    if (profile->loading_plugin_id) psx_mod_netplay_set_loading(loading);
    plan.ok = true;
    plan.fingerprint = profile->compatibility_id;
    if (content_selection) {
        plan.fingerprint = content_identity;
    } else if (!options_identity.empty()) {
        char identity[65];
        if (!psx_mod_netplay_content_identity("", identity)) return false;
        plan.fingerprint = identity;
    }
    plan.plugins.push_back({profile->plugin_id,
        profile->settings_package_id ? profile->settings_package_id : "",
        profile->settings_feature_id ? profile->settings_feature_id : ""});
    if (renderer) plan.plugins.push_back({renderer, "", ""});
    s.disc_path = disc_path;
    // Use the normal guarded installer for writes, overlays, imported media
    // and derived discs; profile ownership does not change those capabilities.
    if (!install_plan(s, std::move(plan), false, true, error, nullptr)) {
        // The failed temporary selection owns plan.ordered. Keep the error,
        // not pointers into that selection after it leaves this scope.
        const std::string why = error ? *error : s.error;
        s.validation = {};
        if (!why.empty()) s.validation.errors.push_back(why);
        psx_mod_netplay_set_options_identity("");
        psx_mod_netplay_set_loading(0);
        return false;
    }
    if (profile->loading_plugin_id) {
        if (!offline_manager_before_netplay) offline_manager_before_netplay = s.manager;
        s.manager = std::move(loader_selection);
        mod_runtime_set_session_plan_fp(options_identity);
        std::fprintf(stdout, "psxrecomp: title netplay loading = %s\n",
                     loading ? "resident assets" : "original disc loader");
    } else if (content_selection) {
        if (!offline_manager_before_netplay) offline_manager_before_netplay = std::move(s.manager);
        s.manager = std::move(*content_selection);
        mod_runtime_set_session_plan_fp(content_identity);
        std::fprintf(stdout, "psxrecomp: verified title netplay content %s\n",
                     content_identity.c_str());
    } else mod_runtime_set_session_plan_fp({});
    psx_mod_netplay_set_active(1);
    std::fprintf(stdout, "psxrecomp: title netplay profile %s (%s)\n",
                 profile->compatibility_id, profile->plugin_id);
    return true;
}


/* One CSV element is "<feature>" or "<feature>=<opt>~<val>[+<opt>~<val>]". */
static void feat_token_split(const std::string& token, std::string& name,
                             std::string& opts) {
    const size_t eq = token.find('=');
    if (eq == std::string::npos) {
        name = token;
        opts.clear();
    } else {
        name = token.substr(0, eq);
        opts = token.substr(eq + 1);
    }
}

static bool feat_csv_wants(const char* csv, const std::string& id) {
    if (!csv || !csv[0]) return true;
    const char* q = csv;
    while (*q) {
        const char* start = q;
        while (*q && *q != ',') ++q;
        std::string name, opts;
        feat_token_split(std::string(start, q), name, opts);
        if (name == id) return true;
        if (*q == ',') ++q;
    }
    return false;
}

static bool feat_csv_apply_options(ModPackageManager& mgr,
                                   const std::string& package_id,
                                   const std::string& feature_id,
                                   const char* csv,
                                   std::string* error) {
    if (!csv || !csv[0]) return true;
    const char* q = csv;
    while (*q) {
        const char* start = q;
        while (*q && *q != ',') ++q;
        std::string name, opts;
        feat_token_split(std::string(start, q), name, opts);
        if (*q == ',') ++q;
        if (name != feature_id || opts.empty()) continue;
        size_t pos = 0;
        while (pos < opts.size()) {
            size_t end = opts.find('+', pos);
            if (end == std::string::npos) end = opts.size();
            const std::string kv = opts.substr(pos, end - pos);
            pos = end + 1;
            const size_t tilde = kv.find('~');
            if (tilde == std::string::npos || tilde == 0) {
                if (error) *error = package_id + "/" + feature_id +
                    ": malformed option in netplay mod plan";
                return false;
            }
            const std::string key = kv.substr(0, tilde);
            const std::string val = kv.substr(tilde + 1);
            std::string err;
            if (!mgr.set_feature_option(package_id, feature_id, key, val, &err)) {
                if (error) *error = err.empty()
                    ? (package_id + "/" + feature_id +
                       ": unsupported netplay option " + key)
                    : err;
                return false;
            }
        }
        return true;
    }
    return true;
}

static bool feat_csv_all_known(const ModPackage& package, const char* csv,
                               std::string* error) {
    if (!csv || !csv[0]) return true;
    const char* q = csv;
    while (*q) {
        const char* start = q;
        while (*q && *q != ',') ++q;
        std::string name, opts;
        feat_token_split(std::string(start, q), name, opts);
        bool found = false;
        for (const ModFeature& feature : package.features) {
            if (feature.id == name) {
                found = true;
                break;
            }
        }
        if (!found) {
            if (error) *error = package.id + ": unknown netplay feature " + name;
            return false;
        }
        if (*q == ',') ++q;
    }
    return true;
}

static bool apply_host_mod_plan(ModPackageManager& manager, const PsxLobbyMatchCaps& caps,
                                std::string* error) {
    for (int i = 0; i < caps.mod_count; ++i) {
        const PsxLobbyModPkg& pkg = caps.mods[i];
        if (!pkg.id[0]) continue;
        std::string err;
        if (pkg.ver[0] && !manager.select_version(pkg.id, pkg.ver, &err)) {
            if (error) *error = err.empty()
                ? (std::string(pkg.id) + " " + pkg.ver + " is not installed")
                : err;
            return false;
        }
    }
    for (int pass = 0; pass < 8; ++pass) {
        bool changed = false;
        for (const auto& item : manager.packages()) {
            const std::string& package_id = item.first;
            const ModPackage* package = manager.selected_package(package_id);
            if (!package) continue;
            int required = -1;
            for (int i = 0; i < caps.mod_count; ++i) {
                if (package_id == caps.mods[i].id) {
                    required = i;
                    break;
                }
            }
            const bool legacy = package->features.size() == 1 &&
                                package->features.front().legacy;
            if (legacy) {
                const bool want = required >= 0;
                const bool have = package_has_enabled_feature(*package);
                if (want == have) continue;
                std::string err;
                if (!manager.set_enabled(package_id, want, &err) && want) {
                    if (error) *error = err;
                    return false;
                }
                changed = true;
                continue;
            }
            for (const ModFeature& feature : package->features) {
                /* The player's own, in every netplay mode: a host's plan
                 * neither carries nor switches it. */
                if (feature.host_only) continue;
                const bool want = required >= 0 &&
                    feat_csv_wants(caps.mods[required].feats, feature.id);
                const bool have = manager.feature_enabled(package_id, feature.id);
                if (want == have) continue;
                std::string err;
                if (!manager.set_feature_enabled(package_id, feature.id, want, &err)) {
                    if (want) {
                        if (error) *error = err;
                        return false;
                    }
                    continue;
                }
                changed = true;
            }
        }
        if (!changed) break;
    }
    for (int i = 0; i < caps.mod_count; ++i) {
        const PsxLobbyModPkg& pkg = caps.mods[i];
        if (!pkg.id[0]) continue;
        const ModPackage* package = manager.selected_package(pkg.id);
        if (!package) {
            if (error) *error = std::string(pkg.id) + " is not installed";
            return false;
        }
        const bool legacy = package->features.size() == 1 &&
                            package->features.front().legacy;
        if (!legacy && !feat_csv_all_known(*package, pkg.feats, error))
            return false;
        std::string err;
        if (legacy) {
            if (!manager.set_enabled(pkg.id, true, &err)) {
                if (error) *error = err;
                return false;
            }
            continue;
        }
        for (const ModFeature& feature : package->features) {
            if (feature.host_only) continue;
            const bool want = feat_csv_wants(pkg.feats, feature.id);
            if (!manager.set_feature_enabled(pkg.id, feature.id, want, &err) && want) {
                if (error) *error = err;
                return false;
            }
            if (want && !feat_csv_apply_options(manager, pkg.id, feature.id,
                                                  pkg.feats, error))
                return false;
        }
    }
    return true;
}

static std::string& session_plan_fp() {
    static std::string fp;
    return fp;
}

/* resolve() hashes and snapshots declared media before returning it. Only
 * that form has a path-independent identity; loose folders/files do not. */
static bool netplay_resources_verified(const ModResolution& plan,
                                       std::string* error = nullptr) {
    for (const auto& resource : plan.resources) {
        if (resource.bytes && resource.sha256.size() == 64) continue;
        if (error) *error = resource.package_id + "/" + resource.feature_id +
            ": netplay requires a verified size and SHA-256 for resource " +
            resource.id;
        return false;
    }
    return true;
}

static bool prepare_resources(const std::filesystem::path& disc_path, std::string* error,
                              bool require_disc_identity, ModPackageManager* selection = nullptr) {
    HostLaunchTimingScope timing(HOST_LAUNCH_PREPARE_RESOURCES);
    RuntimeMods& s = state();
    if (!s.initialized) { timing.success(); return true; }
    // Cold lobby offers prepare without committing a plan. Establish their
    // selected disc identity too; final commit independently revalidates it.
    if (require_disc_identity && !disc_path.empty() &&
        (disc_path != s.disc_path || s.disc_sha256.empty())) {
        std::string digest;
        if (!measured_disc_digest(disc_path, digest, &s.error)) {
            if (error) *error = s.error;
            return false;
        }
        s.disc_path = disc_path;
        s.disc_sha256 = std::move(digest);
    }
    const auto media_cache = media_cache_root();
    auto& manager = selection ? *selection : s.manager;
    if (!manager.prepare_resources(s.game_id, disc_path, media_cache, &s.error, s.cached_prepare,
            active_prepare_progress ? *active_prepare_progress : ModPrepareProgress{})) {
        if (error) *error = s.error;
        return false;
    }
    timing.success();
    return true;
}

bool mod_runtime_prepare_resources(const std::filesystem::path& disc_path, std::string* error) {
    return prepare_resources(disc_path, error, true);
}

/* The settings package keeps its existing codec. The remaining entries use
 * the portable package plan, restricted to features named by the title. */
static bool split_profile_offer(const PSXModNetplayProfile* profile, const PsxLobbyMatchCaps& caps,
                                PsxLobbyMatchCaps& settings, PsxLobbyMatchCaps& content,
                                std::string* error) {
    if (caps.mod_count < 1 || caps.mod_count > PSX_LOBBY_MAX_MODS) {
        if (error) *error = "Title netplay settings offer is missing or invalid";
        return false;
    }
    settings.valid = content.valid = 1;
    for (int i = 0; i < caps.mod_count; ++i) {
        const auto& item = caps.mods[i];
        if (!std::strcmp(item.id, profile->settings_package_id)) {
            if (settings.mod_count) {
                if (error) *error = "Title netplay offer repeats its settings package";
                return false;
            }
            settings.mods[settings.mod_count++] = item;
            continue;
        }
        if (std::any_of(content.mods, content.mods + content.mod_count,
                [&](const PsxLobbyModPkg& existing) { return !std::strcmp(item.id, existing.id); })) {
            if (error) *error = "Title netplay offer repeats content package " + std::string(item.id);
            return false;
        }
        const std::string tokens = item.feats;
        if (tokens.empty() || !item.ver[0]) {
            if (error) *error = "Title netplay content requires a version and declared features";
            return false;
        }
        std::istringstream features(tokens);
        for (std::string token; std::getline(features, token, ',');) {
            std::string feature, options;
            feat_token_split(token, feature, options);
            if (psx_mod_netplay_content_feature(item.id, feature.c_str())) continue;
            if (error) *error = std::string(item.id) + "/" + feature +
                ": feature is not declared for this title's netplay";
            return false;
        }
        content.mods[content.mod_count++] = item;
    }
    if (settings.mod_count == 1) return true;
    if (error) *error = "Title netplay settings offer is missing";
    return false;
}

static bool prepare_profile_content(const PSXModNetplayProfile* profile,
                                    const PsxLobbyMatchCaps* caps,
                                    const std::filesystem::path& disc_path,
                                    ModResolution& plan, std::string& options_identity,
                                    std::string& offer_identity,
                                    std::optional<ModPackageManager>& selection,
                                    std::string* error) {
    const bool published = caps && caps->valid;
    PsxLobbyMatchCaps settings{}, content{};
    if (published && !split_profile_offer(profile, *caps, settings, content, error)) return false;
    if (!prepare_profile_settings(profile, published ? &settings : nullptr, plan,
                                  options_identity, error)) return false;
    offer_identity = options_identity;

    RuntimeMods& s = state();
    const ModPackageManager& offline = offline_manager_before_netplay
        ? *offline_manager_before_netplay : s.manager;
    if (published && !content.mod_count) return true;
    if (!published && std::none_of(profile->content_features,
            profile->content_features + profile->content_feature_count,
            [&](const PSXModNetplayContentFeature& feature) {
                return offline.feature_enabled(feature.package_id, feature.feature_id);
            })) return true;

    ModPackageManager selected = offline;
    if (published && !apply_host_mod_plan(selected, content, error)) return false;
    for (const auto& [id, versions] : selected.packages()) {
        const auto* package = selected.selected_package(id);
        if (!package) continue;
        for (const auto& feature : package->features) {
            if (!selected.feature_enabled(id, feature.id) ||
                psx_mod_netplay_content_feature(id.c_str(), feature.id.c_str())) continue;
            if (feature.legacy) {
                if (!selected.set_enabled(id, false, error)) return false;
            } else if (!selected.set_feature_enabled(id, feature.id, false, error)) return false;
        }
    }
    for (const auto& feature : selected.implicit_features()) {
        if (psx_mod_netplay_content_feature(feature.package_id.c_str(), feature.feature_id.c_str()))
            continue;
        if (error) *error = feature.package_id + "/" + feature.feature_id +
            ": title netplay content depends on an undeclared feature";
        return false;
    }
    if (!prepare_resources(disc_path, error, true, &selected)) return false;
    ModResolution shared = resolve_with_disc_files(selected, s);
    if (!shared.ok) {
        if (error) *error = shared.errors.empty() ? "Invalid title netplay content" : shared.errors.front();
        return false;
    }
    if (!netplay_resources_verified(shared, error)) return false;
    offer_identity = sha256_text("psx-trusted-profile-content-v1\n" + options_identity + "\n" +
                                 shared.fingerprint);
    shared.selections[profile->settings_package_id] =
        std::move(plan.selections.at(profile->settings_package_id));
    plan = std::move(shared);
    selection.emplace(std::move(selected));
    return true;
}

bool mod_runtime_netplay_profile_content_fingerprint(const PsxLobbyMatchCaps& caps,
                                                     const std::filesystem::path& disc_path,
                                                     std::string& fingerprint,
                                                     std::string* error) {
    const auto* profile = psx_mod_netplay_profile();
    if (!profile || !profile->content_feature_count || !caps.valid) return false;
    ModResolution plan;
    std::string options_identity;
    std::optional<ModPackageManager> selection;
    return prepare_profile_content(profile, &caps, disc_path, plan, options_identity,
                                   fingerprint, selection, error);
}

bool mod_runtime_verify_session_plan_fp(std::string* error);

static void note_disc(RuntimeMods& s, const std::filesystem::path& disc_path) {
    if (disc_path == s.disc_path && !s.disc_sha256.empty()) return;
    std::string hash_error, digest;
    if (!sha256_file(disc_path, digest, &hash_error)) digest.clear();
    s.disc_path = disc_path;
    s.disc_sha256 = std::move(digest);
}

/* Capture before resolution: a resolver may mutate a resource while running. */
struct PreparedPlanInputs {
    std::filesystem::path disc_path;
    std::string disc_identity, data_identity;
    std::map<std::filesystem::path, std::string> dependencies;
    bool disc_stamped = false, stable = false;
    bool disc_independent = false;
};

static bool install_plan(RuntimeMods& s, ModResolution plan,
                         bool save_selection, bool verify_netplay,
                         std::string* error,
                         const PreparedPlanInputs* inputs = nullptr) {
    s.validation = plan;
    /* A derived activation is not in state.toml, so name it: a player (or a
     * test) reading the log can see why a hidden feature is running. */
    for (const ModResolution::ImplicitFeature& item : plan.implicit_features)
        std::fprintf(stdout,
                     "psxrecomp: mod feature %s/%s activated implicitly "
                     "(required by %s/%s)\n",
                     item.package_id.c_str(), item.feature_id.c_str(),
                     item.required_by_package_id.c_str(),
                     item.required_by_feature_id.c_str());
    if (!plan.ok) {
        s.error.clear();
        for (const std::string& item : plan.errors) {
            if (!s.error.empty()) s.error += "\n";
            s.error += item;
        }
        if (error) *error = s.error;
        return false;
    }
    for(const auto& plugin:plan.plugins) {
        if(plugin.id!="psx.hd-textures")continue;
        const auto selected=std::find_if(plan.ordered.begin(),plan.ordered.end(),
            [&](const ModPackage* package) { return package && package->id==plugin.package_id; });
        const auto* package=selected==plan.ordered.end()?nullptr:*selected;
        if(package&&!texture_install_check(*package,plugin.feature_id,s.error,true)) {
            if(error)*error=s.error;return false;
        }
    }
    if (verify_netplay && (!netplay_resources_verified(plan, &s.error) ||
                           !mod_runtime_verify_session_plan_fp(&s.error))) {
        if (error) *error = s.error;
        return false;
    }
    {
        HostLaunchTimingScope overlay_timing(HOST_LAUNCH_OVERLAY_VERIFY);
        s.error.clear();
        if (!verify_disc_writes(s, plan, &s.error)) {
            if (error) *error = s.error;
            return false;
        }
        for (const ModResolution::Overlay& overlay : plan.overlays) {
            if (overlay.expected_sha256.empty()) continue;
            std::string actual;
            if (!sha256_disc_range(
                    s.disc_path, overlay.target, overlay.location,
                    overlay.payload.size(), actual, &s.error) ||
                actual != overlay.expected_sha256) {
                if (s.error.empty())
                    s.error = overlay.package_id + "/" + overlay.feature_id +
                        ": stock overlay range checksum failed; your disc image has other data in " +
                        describe_disc_sector(resolve_disc_path(s.disc_path).mount, overlay.location /
                            (overlay.target == ModPatchTarget::DiscRaw ? 2352u : 2048u));
                if (error) *error = s.error;
                return false;
            }
        }
        overlay_timing.success();
    }
    std::filesystem::path effective_disc;
    {
        HostLaunchTimingScope derived_timing(HOST_LAUNCH_DERIVED_DISC);
        if (!materialize_derived_disc(s, plan, effective_disc, &s.error)) {
            if (error) *error = s.error;
            return false;
        }
        derived_timing.success();
    }
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    std::map<std::filesystem::path, std::string> after_resolve;
    std::string disc_after, data_after;
    const bool unchanged_disc = inputs && (inputs->disc_independent || inputs->disc_path.empty() ||
        (inputs->disc_stamped && host_file_identity(inputs->disc_path, disc_after) &&
         inputs->disc_identity == disc_after &&
         host_file_identity(resolve_disc_path(inputs->disc_path).data, data_after) &&
         inputs->data_identity == data_after));
    const bool unchanged_inputs = unchanged_disc && inputs->stable &&
        dependency_files(s, inputs->disc_path, after_resolve, inputs->disc_independent) &&
        inputs->dependencies == after_resolve;
#endif
    if (!preparation_continues(1.0f,"Content ready",&s.error)) {
        if (error) *error = s.error;
        return false;
    }
    if (save_selection) {
        HostLaunchTimingScope save_timing(HOST_LAUNCH_SAVE_STATE);
        if (!s.manager.save_state(&s.error)) {
            if (error) *error = s.error;
            return false;
        }
        if (!record_selection_file(s, s.loaded_catalog)) s.catalog_stamped = false;
        save_timing.success();
    }
    psx_mod_set_disc_request_provider(nullptr);
    /* Hooks follow activation, never a bare commit: a new plan runs none of
     * its function-entry hooks until mod_runtime_activate_plugins(). */
    clear_function_entry_hooks();
    s.disc_extents.clear();
    s.derived_disc_patches.clear();
    s.derived_disc_storage.clear();
    s.audio_tracks.clear();
    s.extent_start = 0;
    s.plan = std::move(plan);
    s.plan_committed = true;
    reset_live_option_overrides();  /* a new plan ends the last session's live values */
    psx_mod_clear_function_replacements();
    {
        HostLaunchTimingScope index_timing(HOST_LAUNCH_BUILD_DISC_INDEX);
        build_disc_index(s);
        index_timing.success();
    }
    s.effective_disc_path = std::move(effective_disc);
    s.main_applied = false;
    s.error.clear();
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    if (save_selection && (s.provider_preparing || s.cached_prepare) &&
        s.catalog_stamped && unchanged_inputs && session_plan_fp().empty()) {
        s.ticket_revision = s.preparation_revision;
        s.ticket_disc_independent = inputs->disc_independent;
        s.ticket_ready = dependency_files(s, inputs->disc_path, s.ticket_files,
                                         s.ticket_disc_independent);
    }
#endif
    return true;
}

bool mod_runtime_commit(const std::filesystem::path& disc_path, std::string* error, bool save_selection) {
    HostLaunchTimingScope timing(HOST_LAUNCH_COMMIT);
    RuntimeMods& s = state();
    // Base-disc policy cannot be bypassed by disabling every package.
    if (!required_original_disc_matches(disc_path, error)) return false;
    s.netplay_view_plan = false;
    if (!s.initialized) { timing.success(); return true; }
    if (!preparation_continues(-1.0f,"Checking selected content",error)) return false;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    std::map<std::filesystem::path, std::string> catalog;
    if (s.catalog_stamped && (!catalog_files(s, catalog) || catalog != s.loaded_catalog)) {
        s.ticket_ready = false;
        s.error = "Mod catalog or saved selections changed after loading; reopen the launcher to reload them.";
        if (error) *error = s.error;
        return false;
    }
    if (save_selection && prepared_ticket_matches(disc_path)) {
        if (!s.provider_preparing) s.ticket_ready = false;
        clear_function_entry_hooks();
        s.disc_extents.clear();
        s.derived_disc_patches.clear();
        s.derived_disc_storage.clear();
        s.audio_tracks.clear();
        s.extent_start = 0;
        s.main_applied = false;
        s.error.clear();
        psx_mod_counter_add("startup.plan_reuse", 1);
        timing.success();
        return true;
    }
#endif
    s.ticket_ready = false;
    PreparedPlanInputs inputs;
    inputs.disc_path = disc_path;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    inputs.disc_independent = save_selection && !psx_mod_netplay_is_active() &&
        session_plan_fp().empty() && offline_disc_independent(s);
    inputs.disc_stamped = disc_path.empty() ||
        (host_file_identity(disc_path, inputs.disc_identity) &&
         host_file_identity(resolve_disc_path(disc_path).data, inputs.data_identity));
#endif
#if !defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    // Offline legacy commits retain path-based digest reuse. A netplay commit
    // must remeasure even after a same-path lobby offer was prepared.
    const bool need_hash = !save_selection || disc_path != s.disc_path;
#else
    const bool need_hash = !inputs.disc_independent;
#endif
    if (need_hash) {
        std::string hash_error, digest;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
        const bool hashed = save_selection
            ? offline_disc_digest(disc_path, digest, &hash_error, s.cached_prepare)
            : measured_disc_digest(disc_path, digest, &hash_error);
#else
        const bool hashed = measured_disc_digest(disc_path, digest, &hash_error);
#endif
        if (!hashed && s.cached_prepare) return false;
        if (!hashed) digest.clear();
        s.disc_path = disc_path;
        s.disc_sha256 = std::move(digest);
    } else if (inputs.disc_independent) {
        s.disc_path = disc_path;
        s.disc_sha256.clear();
    }
    if (!prepare_resources(disc_path, error, !inputs.disc_independent)) return false;
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    inputs.stable = dependency_files(s, disc_path, inputs.dependencies, inputs.disc_independent);
#else
    inputs.stable = false;
#endif
    // The preload before the launcher only reuses earlier measurements.
    if (s.cached_prepare && !measure_disc_files(s.manager, s, true)) return false;
    ModResolution plan;
    {
        HostLaunchTimingScope resolve_timing(HOST_LAUNCH_RESOLVE);
        plan = resolve_with_disc_files(s.manager, s);
        if (plan.ok) resolve_timing.success();
    }
    const bool ok = install_plan(s, std::move(plan), save_selection,
                                 !save_selection, error, &inputs);
    if (ok) timing.success();
    return ok;
}

bool mod_runtime_prepare_for_launcher(const std::filesystem::path& disc_path, std::string* error,
                                      const ModPrepareProgress& progress) {
    struct Scope {
        const ModPrepareProgress* previous;
        explicit Scope(const ModPrepareProgress& current) : previous(active_prepare_progress) {
            active_prepare_progress = &current;
        }
        ~Scope() { active_prepare_progress = previous; }
    } scope(progress);
    ScopedFlag flag(state().provider_preparing);
    return mod_runtime_commit(disc_path, error, true);
}

bool mod_runtime_try_prepare_cached(const std::filesystem::path& disc_path) {
#if defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    try {
        auto& s = state();
        if (!s.initialized || s.main_applied || psx_mod_netplay_is_active() ||
            !session_plan_fp().empty()) return false;
        auto probe = s.manager;
        if (!probe.prepare_resources(s.game_id, disc_path, media_cache_root(), nullptr, true)) return false;
        ScopedFlag flag(s.cached_prepare);
        const bool ok = mod_runtime_commit(disc_path, nullptr, true);
        if (ok && s.ticket_ready) psx_mod_counter_add("startup.preload_hit", 1);
        return ok && s.ticket_ready;
    } catch (...) {
        // Preload is best effort before the launcher exists. The ordinary
        // provider path reports full-preparation errors once UI is available.
        state().ticket_ready = false;
        return false;
    }
#else
    (void)disc_path;
    return false;
#endif
}

void mod_runtime_set_session_plan_fp(const std::string& fp) {
    state().ticket_ready = false;
    ++state().preparation_revision;
    session_plan_fp() = fp;
}

const std::string& mod_runtime_session_plan_fp() {
    return session_plan_fp();
}

std::string mod_runtime_plan_fingerprint_portable(const std::filesystem::path& disc_path,
                                                 std::string* error) {
    RuntimeMods& s = state();
    if (!s.initialized) return {};
    // Portable means path-independent, never independent of exact disc identity.
    const auto* profile = psx_mod_netplay_profile();
    const bool title_loading = profile && profile->loading_plugin_id;
    if (title_loading && !verify_title_loading_disc(s, disc_path, error)) return {};
    // An offline disc-independent plan deliberately has no whole-disc hash.
    // A requested portable/netplay fingerprint still binds the actual disc.
    if (!title_loading && !disc_path.empty() &&
        (s.disc_path != disc_path || s.disc_sha256.empty())) {
        std::string digest;
        if (!measured_disc_digest(disc_path, digest, error)) return {};
        s.disc_path = disc_path;
        s.disc_sha256 = std::move(digest);
    }
    auto manager = title_loading ? title_loading_selection(s.manager) : s.manager;
    if (title_loading && !prepare_resources(disc_path, error, true, &manager)) return {};
    ModResolution plan = resolve_with_disc_files(manager, s);
    if (!plan.ok || !netplay_resources_verified(plan)) return {};
    return plan.fingerprint;
}

std::string mod_runtime_plan_fingerprint_portable() {
    return mod_runtime_plan_fingerprint_portable(state().disc_path);
}

bool mod_runtime_verify_session_plan_fp(std::string* error) {
    const std::string& want = session_plan_fp();
    if (want.empty()) return true;
    const std::string got = mod_runtime_plan_fingerprint_portable();
    if (!got.empty() && got == want) return true;
    if (error) {
        *error = "this machine resolves the session's mods differently from the host";
        if (!got.empty()) *error += " (host " + want.substr(0, 16) + ", here " + got.substr(0, 16) + ")";
    }
    return false;
}

static bool commit_netplay_own_features(const std::filesystem::path& disc_path,
                                        std::string* error, bool host_only_features);

bool mod_runtime_commit_for_netplay(const std::filesystem::path& disc_path,
                                    std::string* error) {
    if (psx_mod_netplay_profile()) return mod_runtime_commit_netplay(disc_path, error);
    RuntimeMods& s = state();
    const PsxLobbyMatchCaps* caps = psx_lobby_match_caps();
    if (!caps || !caps->valid)
        return mod_runtime_commit_for_direct_netplay(disc_path, error);
    if (caps->mod_count <= 0) {
        session_plan_fp().clear();
        /* The host published no mods: the shared game is vanilla. The
         * player's host-only features (presentation, audio output, host
         * tools) are no part of it and stay theirs, as in every mode. */
        return commit_netplay_own_features(disc_path, error, true);
    }
    if (!caps->mod_plan_fp[0]) {
        if (error) *error = "Netplay mod plan is missing its fingerprint.";
        return false;
    }
    ModPackageManager prior_manager = s.manager;
    const std::string prior_fp = session_plan_fp();
    mod_runtime_set_session_plan_fp(caps->mod_plan_fp);
    if ((s.initialized && !apply_host_mod_plan(s.manager, *caps, error)) ||
        !mod_runtime_commit(disc_path, error, false)) {
        s.manager = std::move(prior_manager);
        mod_runtime_set_session_plan_fp(prior_fp);
        return false;
    }
    if (!offline_manager_before_netplay)
        offline_manager_before_netplay = std::move(prior_manager);
    return true;
}

bool mod_runtime_commit_for_direct_netplay(const std::filesystem::path& disc_path,
                                           std::string* error) {
    if (psx_mod_netplay_profile()) return mod_runtime_commit_netplay(disc_path, error);
    RuntimeMods& s = state();
    /* No mod runtime (no mods root): vanilla on every peer, no content gate. */
    if (!s.initialized) {
        session_plan_fp().clear();
        return true;
    }
    ModPackageManager prior_manager = s.manager;
    const std::string prior_fp = session_plan_fp();
    session_plan_fp().clear();
    // Resource preparation and immutable-byte verification are shared with
    // online sessions. No host selection or generated paths are saved offline.
    if (!mod_runtime_commit(disc_path, error, false)) {
        s.manager = std::move(prior_manager);
        session_plan_fp() = prior_fp;
        return false;
    }
    const std::string fp = mod_runtime_plan_fingerprint_portable();
    if (fp.size() != 64) {
        if (error) *error = "LAN mods did not produce a verified content fingerprint.";
        s.manager = std::move(prior_manager);
        session_plan_fp() = prior_fp;
        return false;
    }
    session_plan_fp() = fp;
    if (!offline_manager_before_netplay)
        offline_manager_before_netplay = std::move(prior_manager);
    return true;
}

void mod_runtime_end_netplay() {
    if (psx_mod_netplay_is_active()) clear_session_plan(nullptr);
    if (!offline_manager_before_netplay) return;
    RuntimeMods& s = state();
    clear_session_plan(nullptr);
    s.manager = std::move(*offline_manager_before_netplay);
    offline_manager_before_netplay.reset();
    session_plan_fp().clear();
    s.validation = resolve_with_disc_files(s.manager, s, true);
}

bool mod_runtime_feature_host_only(const std::string& package_id,
                                   const std::string& feature_id) {
    const RuntimeMods& s = state();
    if (!s.initialized) return false;
    const ModPackage* package = s.manager.selected_package(package_id);
    if (!package) return false;
    for (const ModFeature& feature : package->features)
        if (feature.id == feature_id) return feature.host_only;
    return false;
}

bool mod_runtime_local_feature_enabled(const std::string& package_id,
                                       const std::string& feature_id) {
    return mod_runtime_feature_host_only(package_id, feature_id) &&
           state().manager.feature_enabled(package_id, feature_id);
}

std::vector<std::string> mod_runtime_netplay_view_features(const ModResolution& plan) {
    /* A feature stays on online only when everything it contributes is a
     * local-view plugin: no EXE/disc write, overlay or derived disc (those
     * change the shared game) and no plugin without netplay = "local_view". */
    std::map<std::string, bool> ok;
    for (const ModResolution::Plugin& p : plan.plugins) {
        const std::string key = p.package_id + "/" + p.feature_id;
        auto it = ok.find(key);
        const bool good = p.netplay_local_view || p.netplay_input ||
                          p.netplay_host_output || p.netplay_host_only;
        ok[key] = it == ok.end() ? good : (it->second && good);
    }
    for (const ModResolution::Write& w : plan.writes)
        ok[w.package_id + "/" + w.feature_id] = false;
    for (const ModResolution::Overlay& o : plan.overlays)
        ok[o.package_id + "/" + o.feature_id] = false;
    for (const ModResolution::DerivedDisc& d : plan.derived_discs)
        ok[d.package_id + "/*"] = false;
    std::vector<std::string> out;
    for (const auto& [key, good] : ok) {
        if (!good) continue;
        const std::string pkg = key.substr(0, key.find('/'));
        if (ok.count(pkg + "/*")) continue;
        out.push_back(key);
    }
    return out;
}

bool mod_runtime_netplay_input_active() {
    const RuntimeMods& s = state();
    if (!s.netplay_view_plan || !s.plan.ok) return false;
    for (const ModResolution::Plugin& p : s.plan.plugins)
        if (p.netplay_input) return true;
    return false;
}

bool mod_runtime_netplay_view_active() {
    const RuntimeMods& s = state();
    return s.netplay_view_plan && s.plan.ok && !s.plan.plugins.empty();
}

/* Netplay with the shared game vanilla: install the player's own selection
 * reduced to the features that stay per player -- every own-view feature
 * (mod_runtime_netplay_view_features), or with host_only_features only the
 * host-only ones (ModFeature::host_only). */
static bool commit_netplay_own_features(const std::filesystem::path& disc_path,
                                        std::string* error, bool host_only_features) {
    RuntimeMods& s = state();
    std::string why;
    clear_session_plan(&why);
    if (!s.initialized) return true;
    note_disc(s, disc_path);
    const ModResolution full =
        resolve_with_disc_files(s.manager, s);
    if (!full.ok) { /* the player's set does not resolve: vanilla */
        announce_vanilla_netplay();
        return true;
    }
    std::vector<std::string> keep = mod_runtime_netplay_view_features(full);
    if (host_only_features)
        keep.erase(std::remove_if(keep.begin(), keep.end(), [](const std::string& key) {
            const size_t slash = key.find('/');
            return !mod_runtime_feature_host_only(key.substr(0, slash), key.substr(slash + 1));
        }), keep.end());
    if (keep.empty()) {
        announce_vanilla_netplay();
        return true;
    }
    /* The player's selection with every other feature off. */
    std::map<std::string, ModSelection> reduced = s.manager.selections();
    for (const auto& [id, versions] : s.manager.packages()) {
        (void)versions;
        const ModPackage* package = s.manager.selected_package(id);
        if (!package) continue;
        for (const ModFeature& f : package->features) {
            if (f.legacy) continue;
            const bool on = std::find(keep.begin(), keep.end(),
                                      id + "/" + f.id) != keep.end();
            ModFeatureSelection& fs = reduced[id].features[f.id];
            if (!on) { fs.enabled = false; fs.has_enabled = true; }
        }
    }
    std::map<std::string, ModSelection> player =
        s.manager.exchange_selections(std::move(reduced));
    ModResolution plan = resolve_with_disc_files(s.manager, s);
    (void)s.manager.exchange_selections(std::move(player));
    if (!install_plan(s, std::move(plan), /*save*/ false, /*verify_netplay*/ false, &why)) {
        std::fprintf(stderr, "psxrecomp: netplay own-view mods unavailable (%s)\n",
                     why.c_str());
        return mod_runtime_clear_for_netplay(error);
    }
    s.netplay_view_plan = true;
    for (const std::string& k : keep)
        std::fprintf(stdout, "psxrecomp: netplay keeps %s for this player's own "
                     "view only\n", k.c_str());
    if (error) error->clear();
    return true;
}

bool mod_runtime_commit_netplay_view(const std::filesystem::path& disc_path,
                                     std::string* error) {
    if (psx_mod_netplay_profile()) return mod_runtime_commit_netplay(disc_path, error);
    return commit_netplay_own_features(disc_path, error, false);
}
const std::string& mod_runtime_fingerprint() {
    return state().plan.fingerprint;
}

bool mod_runtime_savestate_scope(std::string& scope, std::string* error) {
    scope.clear();
    if (error) error->clear();
    const RuntimeMods& s = state();
    if (!s.initialized) {
        if (s.manager.root().empty()) return true;
        if (error) *error = "Save-state mod catalog is unavailable";
        return false;
    }
    if (!s.plan_committed) {
        if (error) *error = "Save-state content plan has not been committed";
        return false;
    }
    const bool isolated = std::any_of(s.plan.ordered.begin(), s.plan.ordered.end(),
        [](const ModPackage* package) { return package->save_compatibility == "isolated"; });
    if (isolated) {
        const std::string& fingerprint = s.plan.fingerprint;
        if (!s.plan.ok || fingerprint.size() != 64 ||
            !std::all_of(fingerprint.begin(), fingerprint.end(), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            }) || !netplay_resources_verified(s.plan)) {
            if (error && error->empty()) *error = "Isolated save states require a verified content plan";
            return false;
        }
        scope = fingerprint;
    }
    if (g_psx_mod_immediate_live) {
        std::string identity = "psxrecomp/fixed-immediates/v1\n" + scope + "\n";
        for (uint32_t group = 0; group < PSX_MOD_IMMEDIATE_GROUPS; ++group)
            identity += std::to_string(psx_mod_immediate_select(group)) + ",";
        scope = sha256_text(identity);
    }
    return true;
}

const std::filesystem::path& mod_runtime_root() {
    return state().manager.root();
}

const std::filesystem::path& mod_runtime_effective_disc_path() {
    return state().effective_disc_path;
}

#if defined(RECOMP_LAUNCHER)
const RecompLauncherCModProvider* mod_runtime_launcher_provider() {
#if defined(RECOMP_LAUNCHER_HAS_QUICK_MODS)
    provider.feature_set_quick = provider_feature_set_quick;
#endif
#if defined(RECOMP_LAUNCHER_HAS_WORKER_MOD_COMMIT) && defined(PSX_LAUNCHER_MOD_COMMIT_WORKER_SAFE)
    provider.commit_worker_safe = 1;
#if defined(RECOMP_LAUNCHER_HAS_PREPARED_MOD_COMMIT)
    provider.try_commit = [](void*, const char* path) -> int {
        return prepared_ticket_matches(path ? std::filesystem::path(path) : std::filesystem::path()) ? 1 : 0;
    };
    provider.preparation_revision = [](void*) -> unsigned long long { return state().preparation_revision; };
#endif
#if defined(RECOMP_LAUNCHER_HAS_MOD_PREPARATION_PROGRESS)
    provider.commit_with_progress = [](void*, const char* path,
        int (*report)(void*,float,const char*), void* ctx) -> int {
        ModPrepareProgress progress;
        if (report) progress=[=](float fraction,const std::string& text) {
            return report(ctx,fraction,text.c_str())!=0;
        };
        std::string reason;
        if (!mod_runtime_prepare_for_launcher(path ? std::filesystem::path(path) :
                std::filesystem::path(), &reason, progress)) {
            set_error(reason); return 0;
        }
        state().error.clear(); return 1;
    };
#endif
#endif
    return &provider;
}

void mod_runtime_set_hide_hidden_features(bool hide) {
#ifdef PSX_SPEEDRUN
    hide = true;
#endif
    provider.hide_hidden_features = hide ? 1 : 0;
}
#endif

} // namespace PSXRecompV4

extern "C" void mod_runtime_on_dispatch(uint32_t target) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    if (!s.initialized || s.main_applied ||
        (target & 0x1FFFFFFFu) != s.entry_phys) return;

    if(!apply_main_plan(s,false)) {
        std::fprintf(stderr,"psxrecomp: guarded mod transaction rejected: %s\n",s.error.c_str());
        s.main_applied=true;return;
    }
    s.main_applied = true;
    if (!s.plan.writes.empty())
        std::fprintf(stdout, "psxrecomp: applied mod plan %s\n",
                     s.plan.fingerprint.c_str());
}

extern "C" int mod_runtime_snapshot_package_active(const char *package_id) {
    using namespace PSXRecompV4;
    const RuntimeMods& s = state();
    if (!package_id || !s.initialized || !s.plan.ok || s.netplay_view_plan) return 0;
    /* A forced executable-owned netplay profile need not have a catalog
     * package in plan.ordered. Its host state still belongs in the initial
     * complete-machine transfer, independently of user-save permissions. */
    const PSXModNetplayProfile *profile = psx_mod_netplay_profile();
    if (psx_mod_netplay_is_active() && profile)
        return profile->plugin_id && !std::strcmp(profile->plugin_id, package_id);
    for (const ModPackage *package : s.plan.ordered)
        if (package && package->id == package_id) return 1;
    return 0;
}

extern "C" void mod_runtime_on_savestate_loaded(void) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok || s.netplay_view_plan) return;

    if (!s.main_applied) {
        uint32_t failed_at = 0;
        if (!restored_main_matches_plan(s, failed_at)) {
            std::fprintf(stderr,
                "psxrecomp: mod plan %s rejected after savestate restore at "
                "0x%08X (expected-byte guard failed)\n",
                s.plan.fingerprint.c_str(), (unsigned)failed_at);
            return;
        }
    }

    bool applied=false;
    for(const auto& write:s.plan.writes)if(write.target==ModPatchTarget::MainExe)applied=true;
    if(!apply_main_plan(s,true)) {
        std::fprintf(stderr,"psxrecomp: restored mod transaction rejected: %s\n",s.error.c_str());return;
    }
    s.main_applied = true;
    for (const ModResolution::Plugin& plugin : s.plan.plugins) {
        s.current_plugin = &plugin;
        mod_invoke_savestate_plugin(plugin.id);
        s.current_plugin = nullptr;
    }
    if (applied)
        std::fprintf(stdout,
            "psxrecomp: reapplied mod plan %s after savestate restore\n",
            s.plan.fingerprint.c_str());
}

extern "C" void mod_runtime_enable_disc_patches(void) {
    PSXRecompV4::state().disc_enabled = true;
}

extern "C" int psx_mod_append_disc_extent(const char* resource_id,
        uint64_t byte_offset, uint32_t sector_count, uint32_t* first_lba) {
    using namespace PSXRecompV4;
    if (first_lba) *first_lba = 0;
    auto& s = state();
    const uint8_t* data = nullptr;
    uint64_t size = 0;
    if (!s.activating || !first_lba || !sector_count ||
        !psx_mod_current_resource_bytes(resource_id, &data, &size) ||
        byte_offset > size || uint64_t(sector_count)*2336 > size-byte_offset) return 0;
    try {
        uint32_t start = s.extent_start;
        if (s.disc_extents.empty()) {
            PS1::ISOReader reader;
            const auto& mount = s.effective_disc_path.empty() ? s.disc_path : s.effective_disc_path;
            if (mount.empty() || !reader.Open(mount.string()) || reader.TrackCount() >= 99) return 0;
            start = reader.GetSectorCount();
            if (!start) return 0;
        }
        const uint32_t lba = s.disc_extents.empty() ? start :
            s.disc_extents.back().lba + s.disc_extents.back().count;
        if (uint64_t(lba)+sector_count+150 > 450000) return 0;
        // Mode-2's duplicated subheader is part of the format contract.
        for (uint32_t i=0; i<sector_count; ++i) {
            const auto* sector = data+byte_offset+uint64_t(i)*2336;
            if (std::memcmp(sector,sector+4,4)) return 0;
        }
        s.disc_extents.push_back({lba,sector_count,data+byte_offset});
        s.extent_start = start;
        *first_lba = lba;
        return 1;
    } catch (...) { return 0; }
}

extern "C" uint32_t mod_runtime_disc_extent_start(void) {
    const auto& s=PSXRecompV4::state();
    return s.disc_enabled && !s.disc_extents.empty() ? s.extent_start : 0;
}

static int append_audio_track(uint32_t count, uint32_t source,
        const uint8_t* data, uint32_t* first_lba) {
    auto& s=PSXRecompV4::state();
    if(first_lba) *first_lba=0;
    if(!s.activating || !first_lba || !count || s.audio_tracks.size()>=98) return 0;
    const uint32_t start=s.audio_tracks.empty()?150:
        s.audio_tracks.back().lba+s.audio_tracks.back().count;
    if(uint64_t(start)+count+150>=450000) return 0;
    s.audio_tracks.push_back({start,count,source,data});
    *first_lba=start;
    return 1;
}
static int append_resource_audio_track(const char* resource_id,
        uint64_t offset, uint32_t count, uint32_t* first_lba) {
    if(first_lba) *first_lba=0;
    const uint8_t* data=nullptr; uint64_t size=0;
    if(!PSXRecompV4::state().activating || !first_lba || !count ||
       !psx_mod_current_resource_bytes(resource_id,&data,&size) ||
       offset>size || uint64_t(count)*2352>size-offset) return 0;
    return append_audio_track(count,0,data+offset,first_lba);
}
static int append_disc_audio_track(uint32_t track,
        uint32_t* first_lba, uint32_t* sector_count) {
    if(first_lba) *first_lba=0;
    if(sector_count) *sector_count=0;
    auto& s=PSXRecompV4::state();
    if(!s.activating || !first_lba || !sector_count) return 0;
    try {
        PS1::ISOReader reader;
        const auto& mount=s.effective_disc_path.empty()?s.disc_path:s.effective_disc_path;
        if(!reader.Open(mount.string()) || track<1 || track>uint32_t(reader.TrackCount()) ||
           !reader.TrackIsAudio(track)) return 0;
        const auto start=reader.TrackStartLBA(track);
        const auto end=track<uint32_t(reader.TrackCount())?
            reader.TrackPregapLBA(track+1):reader.GetSectorCount();
        if(end<=start || !append_audio_track(end-start,start,nullptr,first_lba)) return 0;
        *sector_count=end-start; return 1;
    } catch(...) { return 0; }
}
extern "C" int psx_mod_append_cdda_tracks(const PSXModCDDATrack* tracks,
        uint32_t count, uint32_t* first_lbas, uint32_t* sector_counts) {
    if(!count || count>98 || !first_lbas || !sector_counts) return 0;
    std::fill_n(first_lbas,count,0);std::fill_n(sector_counts,count,0);
    auto& s=PSXRecompV4::state();
    if(!s.activating || !tracks || s.audio_tracks.size()+count>98) return 0;
    const auto previous=s.audio_tracks.size();
    bool success=true;
    try {
        for(uint32_t i=0;i<count && success;++i) {
            const auto& t=tracks[i];
            if(t.resource_id) {
                success=!t.disc_track && append_resource_audio_track(t.resource_id,
                    t.byte_offset,t.sector_count,&first_lbas[i]);
                if(success)sector_counts[i]=t.sector_count;
            }else success=!t.byte_offset && !t.sector_count &&
                append_disc_audio_track(t.disc_track,&first_lbas[i],&sector_counts[i]);
        }
    }catch(...){success=false;}
    if(!success){
        s.audio_tracks.resize(previous);
        std::fill_n(first_lbas,count,0);std::fill_n(sector_counts,count,0);
    }
    return success;
}
extern "C" int mod_runtime_cdda_track_count(void) {
    const auto& s=PSXRecompV4::state();
    return s.disc_enabled && !s.audio_tracks.empty()?int(s.audio_tracks.size()+1):0;
}
extern "C" uint32_t mod_runtime_cdda_track_start(int track) {
    if(!mod_runtime_cdda_track_count()) return 0;
    const auto& tracks=PSXRecompV4::state().audio_tracks;
    if(track==0) return tracks.back().lba+tracks.back().count;
    return track>=2 && size_t(track-2)<tracks.size()?tracks[track-2].lba:0;
}
extern "C" int mod_runtime_read_cdda_sector(uint32_t lba, uint8_t* bytes,
        uint32_t size, uint32_t* source_lba) {
    if(!bytes || size<2352 || !source_lba || !mod_runtime_cdda_track_count()) return 0;
    for(const auto& t:PSXRecompV4::state().audio_tracks) if(lba>=t.lba && lba-t.lba<t.count) {
        if(t.data) { std::memcpy(bytes,t.data+uint64_t(lba-t.lba)*2352,2352); return 1; }
        *source_lba=t.source_lba+lba-t.lba; return 2;
    }
    return 0;
}
extern "C" uint32_t mod_runtime_disc_sector_count(uint32_t base_count) {
    const auto& s=PSXRecompV4::state();
    return mod_runtime_disc_extent_start() ?
        std::max(base_count,s.disc_extents.back().lba+s.disc_extents.back().count) : base_count;
}
extern "C" int mod_runtime_read_disc_extent(uint32_t lba, int raw,
        uint8_t* bytes, uint32_t size) {
    if (!bytes || size < (raw ? 2352u : 2048u) || !mod_runtime_disc_extent_start()) return 0;
    const auto& extents=PSXRecompV4::state().disc_extents;
    for (const auto& e:extents) if (lba>=e.lba && lba-e.lba<e.count) {
        const auto* sector=e.data+uint64_t(lba-e.lba)*2336;
        if (raw) {
            std::memset(bytes,0,16);std::memset(bytes+1,0xff,10);
            const uint32_t msf=lba+150;
            const auto bcd=[](uint32_t v) {return uint8_t((v/10)*16+v%10);};
            bytes[12]=bcd(msf/4500);bytes[13]=bcd(msf/75%60);bytes[14]=bcd(msf%75);bytes[15]=2;
            std::memcpy(bytes+16,sector,2336);
        } else std::memcpy(bytes,sector+8,2048);
        return 1;
    }
    return 0;
}

static void patch_committed_disc_sector(uint32_t lba, int raw_sector,
                                        uint8_t* bytes, uint32_t size);

/* The largest file a CD can hold (80-minute disc, 360,000 sectors). Mods may
 * grow an archive past its original extent, e.g. into a padding file. */
static constexpr uint32_t kMaxDiscFileBytes = 360000u * 2048u;

/* One 2048-byte user-data sector of the effective disc: the committed plan's
 * raw and user-data writes/overlays applied. Form 2 (XA) sectors are refused. */
static bool read_effective_user_sector(PS1::ISOReader& reader, uint32_t lba,
                                       uint8_t* sector) {
    for (const auto& extent : PSXRecompV4::state().disc_extents)
        if (lba >= extent.lba && lba-extent.lba < extent.count) {
            std::memcpy(sector, extent.data+uint64_t(lba-extent.lba)*2336+8, 2048);
            patch_committed_disc_sector(lba, 0, sector, 2048);
            return !PSXRecompV4::state().disc_guard_failed;
        }
    uint8_t raw[2352];
    if (reader.ReadRawSector(lba, raw)) {
        if (raw[15] != 1 && (raw[15] != 2 || (raw[18] & 0x20u))) return false;
        patch_committed_disc_sector(lba, 1, raw, sizeof raw);
        std::memcpy(sector, raw + (raw[15] == 1 ? 16 : 24), 2048);
        if (raw[15] == 1) patch_committed_disc_sector(lba, 0, sector, 2048);
    } else {
        if (!reader.ReadSector(lba, sector)) return false;
        patch_committed_disc_sector(lba, 0, sector, 2048);
    }
    return !PSXRecompV4::state().disc_guard_failed;
}

/* ISO 9660 path lookup through the effective directory records. Mods may
 * relocate or grow a file by patching its directory record (e.g. an archive
 * extended into the following padding file); the emulated drive serves those
 * patched records, so host reads must resolve paths through them too. Names
 * compare case-insensitively without the ";1" version suffix. */
static bool find_effective_file(PS1::ISOReader& reader, const std::string& path,
                                uint32_t& lba, uint32_t& bytes, bool& directory,
                                uint64_t* record_offset = nullptr) {
    uint8_t sector[2048];
    auto le32 = [](const uint8_t* p) {
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
               ((uint32_t)p[3] << 24);
    };
    if (!read_effective_user_sector(reader, 16, sector) || sector[0] != 1 ||
        std::memcmp(sector + 1, "CD001", 5) != 0) return false;
    lba = le32(sector + 156 + 2);
    bytes = le32(sector + 156 + 10);
    directory = true;
    size_t at = 0;
    while (at < path.size()) {
        size_t next = path.find_first_of("/\\", at);
        if (next == std::string::npos) next = path.size();
        std::string want = path.substr(at, next - at);
        at = next + 1;
        if (want.empty()) continue;
        if (!directory) return false;
        std::transform(want.begin(), want.end(), want.begin(),
                       [](unsigned char c) { return (char)std::toupper(c); });
        bool found = false;
        const uint32_t sectors = (bytes + 2047u) / 2048u;
        for (uint32_t i = 0; i < sectors && !found; ++i) {
            if (!read_effective_user_sector(reader, lba + i, sector)) return false;
            for (uint32_t p = 0; p < 2048u && sector[p] && !found;) {
                const uint32_t length = sector[p];
                if (length < 34 || p + length > 2048u ||
                    33u + sector[p + 32] > length) return false;
                std::string name(reinterpret_cast<const char*>(sector + p + 33),
                                 sector[p + 32]);
                name = name.substr(0, name.find(';'));
                std::transform(name.begin(), name.end(), name.begin(),
                               [](unsigned char c) { return (char)std::toupper(c); });
                if (sector[p + 32] == 1 && (sector[p + 33] == 0 || sector[p + 33] == 1))
                    name.clear();
                if (!name.empty() && name == want) {
                    if (record_offset) *record_offset = uint64_t(lba+i)*2048+p;
                    lba = le32(sector + p + 2);
                    bytes = le32(sector + p + 10);
                    directory = (sector[p + 25] & 2u) != 0;
                    found = true;
                }
                p += length;
            }
        }
        if (!found) return false;
    }
    return true;
}

/* Host queries are installed after mounting and cleared at session teardown.
 * A mounted drive with no readable image must never fall back to the boot CD. */
static const char* (*g_mounted_disc_path)(void) = nullptr;
static int (*g_mounted_disc_index)(void) = nullptr;
extern "C" void mod_runtime_set_mounted_disc_resolver(const char* (*path)(void),
                                                      int (*index)(void)) {
    g_mounted_disc_path = path;
    g_mounted_disc_index = index;
}
extern "C" int psx_mod_mounted_disc(void) {
    return g_mounted_disc_index ? g_mounted_disc_index() : 0;
}
static std::filesystem::path mounted_disc_path(const PSXRecompV4::RuntimeMods& s) {
    if (g_mounted_disc_path) {
        const char* p = g_mounted_disc_path();
        if (!p || !*p) return {};
        // Keep the prepared boot image only while that disc is still mounted.
        std::error_code ec;
        if (!s.effective_disc_path.empty() && std::filesystem::equivalent(p, s.disc_path, ec))
            return s.effective_disc_path;
        return p;
    }
    return s.effective_disc_path.empty() ? s.disc_path : s.effective_disc_path;
}

std::string PSXRecompV4::mod_runtime_mounted_disc_digest() {
    const auto& s = state();
    if (s.disc_sha256.empty() || s.disc_path.empty()) return {};
    const auto mount = mounted_disc_path(s);
    const auto& expected = s.effective_disc_path.empty() ? s.disc_path : s.effective_disc_path;
    std::error_code ec;
    // Another roster member may have exactly the same directory layout.
    // Never attach the boot digest to an unverified replacement mount.
    if (mount.empty() || (mount != expected && !std::filesystem::equivalent(mount, expected, ec)))
        return {};
    return s.disc_sha256;
}

extern "C" int psx_mod_replace_disc_file(const char* path, const void* bytes,
                                         uint32_t size, uint32_t* first_lba) {
    using namespace PSXRecompV4;
    if (first_lba) *first_lba=0;
    auto& s=state();
    if (!s.activating || !s.current_plugin || !path || !*path || !bytes ||
        !size || size>kMaxDiscFileBytes || !first_lba) return 0;
    try {
        PS1::ISOReader reader;
        const auto& mount=s.effective_disc_path.empty()?s.disc_path:s.effective_disc_path;
        uint32_t old_lba=0, old_size=0; bool directory=false; uint64_t record=0;
        if (mount.empty() || !reader.Open(mount.string()) ||
            !find_effective_file(reader,path,old_lba,old_size,directory,&record) || directory) return 0;
        const uint32_t start=s.disc_extents.empty()?reader.GetSectorCount():s.extent_start;
        const uint32_t lba=s.disc_extents.empty()?start:s.disc_extents.back().lba+s.disc_extents.back().count;
        const uint32_t count=(size+2047u)/2048u;
        if (!start || uint64_t(lba)+count+150>450000) return 0;
        size_t existing=s.derived_disc_patches.size();
        for (size_t i=0;i<s.derived_disc_patches.size();++i) {
            const auto& p=s.derived_disc_patches[i];
            if (record+2 < p.offset+p.bytes.size() && p.offset < record+18) {
                if(p.offset!=record+2 || p.bytes.size()!=16)return 0;
                existing=i;
            }
        }
        std::vector<uint8_t> sectors(size_t(count)*2336,0);
        for (uint32_t i=0;i<count;++i) {
            auto* sector=sectors.data()+size_t(i)*2336;
            sector[2]=sector[6]=8;
            const uint32_t n=std::min(2048u,size-i*2048u);
            std::memcpy(sector+8,static_cast<const uint8_t*>(bytes)+size_t(i)*2048,n);
            uint32_t edc=0;
            for (unsigned j=0;j<2056;++j) {
                edc^=sector[j];
                for(unsigned bit=0;bit<8;++bit) edc=(edc>>1)^((edc&1)?0xd8018001u:0);
            }
            for(unsigned j=0;j<4;++j) sector[2056+j]=uint8_t(edc>>(j*8));
        }
        RuntimeMods::DerivedDiscPatch patch{record+2,std::vector<uint8_t>(16)};
        for(unsigned j=0;j<4;++j) {
            patch.bytes[j]=uint8_t(lba>>(j*8)); patch.bytes[7-j]=uint8_t(lba>>(j*8));
            patch.bytes[8+j]=uint8_t(size>>(j*8)); patch.bytes[15-j]=uint8_t(size>>(j*8));
        }
        s.derived_disc_storage.reserve(s.derived_disc_storage.size()+1);
        s.disc_extents.reserve(s.disc_extents.size()+1);
        s.derived_disc_patches.reserve(s.derived_disc_patches.size()+1);
        s.derived_disc_storage.push_back(std::move(sectors));
        s.disc_extents.push_back({lba,count,s.derived_disc_storage.back().data()});
        if(existing<s.derived_disc_patches.size())s.derived_disc_patches[existing]=std::move(patch);
        else s.derived_disc_patches.push_back(std::move(patch));
        s.extent_start=start; *first_lba=lba;
        return 1;
    } catch(...) { return 0; }
}

extern "C" int psx_mod_read_disc_file(const char* path, void* buffer,
                                      uint32_t capacity, uint32_t* size) {
    using namespace PSXRecompV4;
    if (size) *size = 0;
    if (!path || !*path || !size || (!buffer && capacity)) return 0;
    try {
        const auto& s = state();
        const auto mount = mounted_disc_path(s);
        if (mount.empty()) return 0;
        PS1::ISOReader fresh;
        PS1::ISOReader* shared = mod_disc_read_reader(mount.string(), fresh);
        if (!shared) return 0;
        PS1::ISOReader& reader = *shared;
        uint32_t lba = 0, bytes = 0;
        bool directory = false;
        if (!find_effective_file(reader, path, lba, bytes, directory) ||
            directory || !bytes || bytes > kMaxDiscFileBytes)
            return 0;
        if (!buffer) { *size = bytes; return 1; }
        if (capacity < bytes) return 0;
        uint8_t sector[2048];
        for (uint32_t offset = 0; offset < bytes; offset += 2048u) {
            /* Plugin callbacks may read a large archive during gameplay.
             * Account for host I/O just as the resident-sector reader does;
             * otherwise its first guest instruction can trip the watchdog. */
            if (g_progress_hook && !(offset & ((2048u * 1024u) - 1u))) g_progress_hook();
            if (!read_effective_user_sector(reader, lba + offset / 2048u, sector)) return 0;
            const uint32_t count = std::min(2048u, bytes - offset);
            std::memcpy(static_cast<uint8_t*>(buffer) + offset, sector, count);
        }
        if (g_progress_hook) g_progress_hook();
        *size = bytes;
        return 1;
    } catch (...) { return 0; }
}

extern "C" int psx_mod_read_disc_file_span(const char* path, uint32_t lba,
                                             void* buffer, uint32_t bytes) {
    using namespace PSXRecompV4;
    if (!path || !*path || !buffer || !bytes || bytes % 2048u) return 0;
    try {
        const auto mount = mounted_disc_path(state());
        if (mount.empty()) return 0;
        PS1::ISOReader fresh;
        auto* reader = mod_disc_read_reader(mount.string(), fresh);
        uint32_t first = 0, size = 0;
        bool directory = false;
        if (!reader || !find_effective_file(*reader, path, first, size, directory) ||
            directory || lba < first || uint64_t(lba - first) * 2048u + bytes > size ||
            uint64_t(lba) + bytes / 2048u - 1u > UINT32_MAX) return 0;

        auto* out = static_cast<uint8_t*>(buffer);
        for (uint32_t offset = 0; offset < bytes; offset += 2048u) {
            if (g_progress_hook && !(offset % (1024u * 1024u))) g_progress_hook();
            if (!read_effective_user_sector(*reader, lba + offset / 2048u, out + offset))
                return 0;
        }
        if (g_progress_hook) g_progress_hook();
        return 1;
    } catch (...) { return 0; }
}

extern "C" int psx_mod_disc_file_extent(const char* path, uint32_t* lba,
                                        uint32_t* size) {
    using namespace PSXRecompV4;
    if (lba) *lba = 0;
    if (size) *size = 0;
    if (!path || !*path || !lba || !size) return 0;
    try {
        const auto& s = state();
        const auto mount = mounted_disc_path(s);
        if (mount.empty()) return 0;
        PS1::ISOReader fresh;
        PS1::ISOReader* shared = mod_disc_read_reader(mount.string(), fresh);
        if (!shared) return 0;
        PS1::ISOReader& reader = *shared;
        uint32_t first = 0, bytes = 0;
        bool directory = false;
        if (!find_effective_file(reader, path, first, bytes, directory) ||
            directory || !bytes || bytes > kMaxDiscFileBytes)
            return 0;
        *lba = first;
        *size = bytes;
        return 1;
    } catch (...) { return 0; }
}

namespace PSXRecompV4 {
/* Whole effective sectors, including the bytes after end-of-file in the last
 * sector: a sector-granular read by the game receives exactly these. */
bool mod_runtime_read_disc_file_sectors(const std::string& path, uint32_t max_bytes,
                                        std::vector<uint8_t>& padded, uint32_t& lba,
                                        uint32_t& size, std::string* error) {
    padded.clear();
    lba = size = 0;
    auto fail = [&](const std::string& why) {
        if (error) *error = path + ": " + why;
        padded.clear();
        return false;
    };
    try {
        const auto& s = state();
        const auto mount = mounted_disc_path(s);
        if (mount.empty()) return fail("no disc mounted");
        PS1::ISOReader fresh;
        PS1::ISOReader* shared = mod_disc_read_reader(mount.string(), fresh);
        if (!shared) return fail("cannot open disc");
        PS1::ISOReader& reader = *shared;
        bool directory = false;
        if (!find_effective_file(reader, path, lba, size, directory) || directory)
            return fail("not found on the disc");
        if (!size || size > kMaxDiscFileBytes || (max_bytes && size > max_bytes))
            return fail("unsupported size " + std::to_string(size));
        const uint32_t sectors = (size + 2047u) / 2048u;
        padded.resize(size_t(sectors) * 2048u);
        for (uint32_t i = 0; i < sectors; ++i)
            if (!read_effective_user_sector(reader, lba + i, padded.data() + size_t(i) * 2048u))
                return fail("unreadable sector " + std::to_string(lba + i));
        return true;
    } catch (const std::exception& e) {
        return fail(e.what());
    }
}
} // namespace PSXRecompV4

static std::string s_override_activation_error;
extern "C" const char* mod_runtime_activation_error(void) {
    return s_override_activation_error.empty() ? nullptr : s_override_activation_error.c_str();
}

static int invoke_package_override(CPUState* cpu, FuncOverrideFn fn, const void* context) {
    using namespace PSXRecompV4;
    return invoke_plugin_callback(state(),static_cast<const ModResolution::Plugin*>(context),
                                  cpu,false,[&]() { return fn(cpu) != 0; });
}

extern "C" void mod_runtime_activate_plugins(void) {
    using namespace PSXRecompV4;
    HostLaunchTimingScope timing(HOST_LAUNCH_PLUGIN_ACTIVATION);
    /* Drain session-owned presentation callbacks before their contexts reset. */
    psx_host_set_hud_draw_cb(nullptr, nullptr);
    mod_reset_plugin_sessions();
    RuntimeMods& s = state();
    s_override_activation_error.clear();
    func_override_reset_package_armed();
    for (auto& pending : function_override_plugins()) pending.armed = false;
    s.ticket_ready = false;
    psx_mod_set_disc_request_provider(nullptr);
    gpu_ws_set_native_scene_predicate(nullptr);
    gpu_ws_set_shutter_open(65536u);
    gpu_ws_set_fixed_frame(0);
    gpu_ws_set_view_reveal(0, 0, 0);
    gpu_ws_set_edge_stretch(0);
    psx_ram_reset_size_request();
    psx_mod_clear_function_replacements();
    gpu_hd_textures_shutdown();
    if (!s.initialized || !s.plan.ok) { timing.success(); return; }
    s.disc_extents.clear();
    s.derived_disc_patches.clear();
    s.derived_disc_storage.clear();
    s.audio_tracks.clear();
    s.extent_start = 0;
    /* Arm the entire tier before activation callbacks change host state. */
    for (auto& pending : function_override_plugins()) {
        const auto owner = std::find_if(s.plan.plugins.begin(),s.plan.plugins.end(),
            [&](const ModResolution::Plugin& p) { return p.id == pending.plugin; });
        if (owner == s.plan.plugins.end()) continue;
        const int rc = s.netplay_view_plan ? FO_ERR_ARGS : func_override_add_package_scoped(
            pending.id.c_str(),pending.address,pending.fn,
            pending.n_guard ? pending.guard : nullptr,pending.n_guard,pending.credit,
            invoke_package_override,&*owner);
        if (rc != FO_OK) {
            s_override_activation_error = "Cannot arm function override " + pending.id +
                " (registration error " + std::to_string(rc) + ")";
            s.error = s_override_activation_error;
            s.plan.ok = false;
            func_override_reset_package_armed();
            for (auto& item : function_override_plugins()) item.armed = false;
            clear_function_entry_hooks();
            return;
        }
        pending.armed = true;
    }
    func_override_install();
    s.activating = true;
    psx_mod_immediate_begin_activation();
    for (const ModResolution::Plugin& plugin : s.plan.plugins) {
        HostLaunchTimingScope plugin_timing(HOST_LAUNCH_PLUGIN_CALLBACK,
            plugin.package_id.c_str(), plugin.feature_id.c_str());
        invoke_plugin_callback(s, &plugin, nullptr, false, [&]() {
            mod_invoke_activation_plugin(plugin.id);
            /* The standard aspect option also works with a title's existing
             * geometry/HUD plugin. Keep its hooks, then apply the chosen fixed
             * ratio instead of duplicating those hooks for every preset. */
            {
                char aspect[16] = {};
                if (psx_mod_option_value(plugin.package_id.c_str(), plugin.feature_id.c_str(),
                                         "aspect", aspect, sizeof(aspect))) {
                    if (std::string(aspect) == "16:9")
                        (void)psx_mod_set_fixed_display_aspect(16u, 9u);
                    else if (std::string(aspect) == "21:9")
                        (void)psx_mod_set_fixed_display_aspect(21u, 9u);
                    else if (std::string(aspect) == "32:9")
                        (void)psx_mod_set_fixed_display_aspect(32u, 9u);
                }
            }
            return false;
        });
        plugin_timing.success();
    }
    psx_mod_immediate_end_activation();
    s.activating = false;
    build_function_entry_hooks(s);
    timing.success();
}

extern "C" void psx_mod_set_disc_request_provider(PSXModDiscRequestProvider provider) {
    using namespace PSXRecompV4;
    if (!provider) {
        g_disc_request_provider = nullptr;
        g_disc_request_owner = nullptr;
        return;
    }
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok || !s.activating || !s.current_plugin ||
        s.netplay_view_plan || psx_netplay_active()) return;
    g_disc_request_provider = provider;
    g_disc_request_owner = s.current_plugin;
}

extern "C" int mod_runtime_disc_request(int *ready) {
    using namespace PSXRecompV4;
    if (!ready) return 0;
    *ready = 0;
    RuntimeMods& s = state();
    if (!g_disc_request_provider || !s.initialized || !s.plan.ok ||
        s.netplay_view_plan || psx_netplay_active() || !psx_mod_game_started()) return 0;
    int result = 0;
    invoke_plugin_callback(s,g_disc_request_owner,nullptr,false,[&]() {
        result = g_disc_request_provider(ready);
        return false;
    });
    return result;
}

extern "C" void mod_runtime_on_vblank(void) {
    using namespace PSXRecompV4;
    ++g_mod_vblanks;
    RuntimeMods& s = state();
    /* An own-view plan never touches the shared simulation. */
    if (!s.initialized || !s.plan.ok || s.netplay_view_plan) return;
    for (const ModResolution::Plugin& plugin : s.plan.plugins) {
        invoke_plugin_callback(s, &plugin, nullptr, false, [&]() {
            mod_invoke_vblank_plugin(plugin.id);
            return false;
        });
    }
}

extern "C" int psx_mod_game_started(void) {
    return fntrace_is_game_started();
}

/* ---- Live option overrides (in-game overlay P5) ------------------------- */
namespace {
std::map<std::string, std::string>& live_option_values() {
    static std::map<std::string, std::string> m;
    return m;
}
std::map<std::string, PSXModOptionChangedCallback>& option_changed_plugins() {
    static std::map<std::string, PSXModOptionChangedCallback> m;
    return m;
}
std::string live_option_key(const char* p, const char* f, const char* o) {
    return std::string(p) + '\x1f' + f + '\x1f' + o;
}
}  // namespace

extern "C" int psx_mod_register_option_changed_plugin(const char* id,
                                                      PSXModOptionChangedCallback cb) {
    if (!id || !*id || !cb) return 0;
    option_changed_plugins()[id] = cb;
    return 1;
}

extern "C" void mod_runtime_note_vsync_forced_off(void) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    const ModResolution::Plugin* plugin = s.current_plugin;
    if (!plugin || plugin->package_id.empty() || plugin->feature_id.empty()) return;
    const std::string key = plugin->package_id + "/" + plugin->feature_id;
    auto& seen = vsync_forced_features();
    if (seen.count(key)) return;
    seen[key] = true;
    bool declared = false;
    if (const ModPackage* package = s.manager.selected_package(plugin->package_id))
        for (const ModFeature& feature : package->features)
            if (feature.id == plugin->feature_id) declared = feature.vsync_off;
    if (!declared)
        std::fprintf(stdout,
            "psxrecomp: mod %s forces vsync off but its manifest does not declare "
            "[[feature]] vsync = \"off\"; the launcher can show that only from "
            "now on, not before the first session\n", key.c_str());
}

extern "C" int psx_mod_option_live_capable(const char* package_id, const char* feature_id) {
    using namespace PSXRecompV4;
    if (!package_id || !feature_id) return 0;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok) return 0;
    for (const ModResolution::Plugin& plugin : s.plan.plugins)
        if (plugin.package_id == package_id && plugin.feature_id == feature_id &&
            option_changed_plugins().count(plugin.id))
            return 1;
    return 0;
}

extern "C" int psx_mod_option_live_host_only(const char* package_id, const char* feature_id) {
    using namespace PSXRecompV4;
    if (!package_id || !feature_id) return 0;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok) return 0;
    bool any = false;
    for (const ModResolution::Plugin& plugin : s.plan.plugins) {
        if (plugin.package_id != package_id || plugin.feature_id != feature_id) continue;
        if (!plugin.netplay_host_only) return 0;
        any = true;
    }
    return any ? 1 : 0;
}

extern "C" int psx_mod_save_selection(void) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    if (!s.initialized) return 0;
    std::string error;
    if (!s.manager.save_state(&error)) {
        std::fprintf(stderr, "psxrecomp: mods: could not save state.toml: %s\n", error.c_str());
        return 0;
    }
    if (!record_selection_file(s, s.loaded_catalog)) s.catalog_stamped = false;
    return 1;
}

namespace PSXRecompV4 {
void reset_live_option_overrides() { live_option_values().clear(); }
}  // namespace PSXRecompV4

extern "C" int psx_mod_set_option_live(const char* package_id, const char* feature_id,
                                       const char* option_id, const char* value) {
    using namespace PSXRecompV4;
    if (!package_id || !feature_id || !option_id || !value) return 0;
    /* A host-only feature is the player's own in a match (nothing to
     * negotiate); every other feature's plan is fixed with the peers. */
    if (psx_netplay_active() && !mod_runtime_feature_host_only(package_id, feature_id))
        return -1;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok) return 0;
    bool in_plan = false;
    for (const ModResolution::Plugin& plugin : s.plan.plugins)
        if (plugin.package_id == package_id && plugin.feature_id == feature_id) in_plan = true;
    if (!in_plan || !psx_mod_option_live_capable(package_id, feature_id)) return 0;
    /* The value is visible to the callbacks while they run (a plugin may
     * re-read it through psx_mod_current_option_value), but it is kept only
     * if one of them accepts. Refused by all = nothing changes this session:
     * the previous value (live or committed) is restored. */
    auto& values = live_option_values();
    const std::string key = live_option_key(package_id, feature_id, option_id);
    auto prev_it = values.find(key);
    const bool had_prev = prev_it != values.end();
    const std::string prev = had_prev ? prev_it->second : std::string();
    values[key] = value;
    int live = 0;
    for (const ModResolution::Plugin& plugin : s.plan.plugins) {
        if (plugin.package_id != package_id || plugin.feature_id != feature_id) continue;
        auto it = option_changed_plugins().find(plugin.id);
        if (it == option_changed_plugins().end()) continue;
        if (invoke_plugin_callback(s,&plugin,nullptr,false,[&]() {
                return it->second(option_id,value) != 0;
            })) live = 1;
    }
    if (!live) {
        if (had_prev) values[key] = prev;
        else values.erase(key);
    }
    return live;
}

extern "C" int psx_mod_option_value(const char* package_id,
                                    const char* feature_id,
                                    const char* option_id,
                                    char* out, uint32_t out_size) {
    using namespace PSXRecompV4;
    if (out && out_size) out[0] = '\0';
    if (!package_id || !feature_id || !option_id || !out || out_size == 0)
        return 0;
    RuntimeMods& s = state();
    /* Activation runs after the final plan commit, so a committed plan is the
     * precondition for a meaningful answer. Without one there is no selection
     * to read and the caller must fall back to its own default rather than
     * treat an empty string as a value. */
    if (!s.initialized || !s.plan.ok) return 0;
    /* Read the committed plan's selection, which includes features its
     * [[requirement]]s activated, not live launcher state -- unless the
     * in-game menu changed it this session (psx_mod_set_option_live). */
    auto live = live_option_values().find(live_option_key(package_id, feature_id, option_id));
    const std::string value = live != live_option_values().end() ? live->second :
        s.manager.feature_option_value(s.plan, package_id, feature_id, option_id);
    if (value.empty()) return 0;
    if (value.size() + 1 > (size_t)out_size) return 0;
    std::memcpy(out, value.c_str(), value.size() + 1);
    return 1;
}

extern "C" int psx_mod_current_resource_path(const char* resource_id,
                                             char* out, uint32_t out_size) {
    using namespace PSXRecompV4;
    if (out && out_size) out[0] = '\0';
    if (!resource_id || !resource_id[0] || !out || out_size == 0)
        return 0;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok || !s.current_plugin) return 0;
    for (const ModResolution::Resource& resource : s.plan.resources) {
        if (resource.package_id != s.current_plugin->package_id ||
            resource.feature_id != s.current_plugin->feature_id ||
            resource.id != resource_id)
            continue;
        const std::string text = psx_path::utf8(resource.path);
        if (text.empty() || text.size() + 1 > (size_t)out_size) return 0;
        std::memcpy(out, text.c_str(), text.size() + 1);
        return 1;
    }
    return 0;
}

extern "C" int psx_mod_current_package_root(char* out, uint32_t out_size) {
    using namespace PSXRecompV4;
    if (out && out_size) out[0] = '\0';
    if (!out || out_size == 0) return 0;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok || !s.current_plugin) return 0;
    const ModPackage* package = s.manager.selected_package(s.current_plugin->package_id);
    if (!package || package->root.empty()) return 0;
    const std::string text = psx_path::utf8(package->root);
    if (text.empty() || text.size() + 1 > (size_t)out_size) return 0;
    std::memcpy(out, text.c_str(), text.size() + 1);
    return 1;
}

extern "C" int psx_mod_current_game_id(char* out, uint32_t out_size) {
    using namespace PSXRecompV4;
    if (out && out_size) out[0] = '\0';
    if (!out || out_size == 0) return 0;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok || !s.current_plugin) return 0;
    if (s.game_id.size() + 1 > (size_t)out_size) return 0;
    std::memcpy(out, s.game_id.c_str(), s.game_id.size() + 1);
    return 1;
}

extern "C" int psx_mod_current_option_value(const char* option_id,
                                             char* out, uint32_t out_size) {
    using namespace PSXRecompV4;
    if (out && out_size) out[0] = '\0';
    const auto* plugin = state().current_plugin;
    if (!plugin) return 0;
    return psx_mod_option_value(plugin->package_id.c_str(), plugin->feature_id.c_str(),
                               option_id, out, out_size);
}

extern "C" int psx_mod_set_hd_texture_pack(const char* resource_id,
                                           int replacements_enabled, int dump_enabled) {
    char root[4096] = "";
    char error[512] = "";
    if (!psx_mod_current_resource_path(resource_id, root, sizeof(root))) {
        std::fprintf(stderr, "psxrecomp: HD textures require a selected pack folder\n");
        return 0;
    }
    if (!gpu_hd_textures_configure(root, replacements_enabled, dump_enabled,
                                  error, sizeof(error))) {
        std::fprintf(stderr, "psxrecomp: HD textures: %s\n", error);
        return 0;
    }
    std::fprintf(stdout, "psxrecomp: HD textures: %s (replacements %s, dumping %s)\n",
                 root, replacements_enabled ? "on" : "off", dump_enabled ? "on" : "off");
    return 1;
}

extern "C" int psx_mod_set_hd_texture_fallback(const char* path) {
    using namespace PSXRecompV4;
    if (!path || !path[0]) return 0;
    char error[512] = "";
    gpu_hd_textures_set_fallback(path);
    const auto& plugins = state().plan.plugins;
    const bool selected_pack = std::any_of(plugins.begin(), plugins.end(),
        [](const ModResolution::Plugin& plugin) { return plugin.id == "psx.hd-textures"; });
    int ok = 1;
    if (gpu_hd_textures_active())
        ok = gpu_hd_textures_reload(error, sizeof(error));
    else if (!selected_pack) /* otherwise its own activation reads the fallback */
        ok = gpu_hd_textures_configure(path, 1, 0, error, sizeof(error));
    if (!ok) std::fprintf(stderr, "psxrecomp: HD textures: %s\n", error);
    return ok;
}

extern "C" int psx_mod_set_hd_texture_dump(int enabled) {
    GpuHdTextureDiag info{};
    gpu_hd_textures_get_diag(&info);
    if (!info.root || !info.root[0]) return 0;
    gpu_hd_textures_set_dump_enabled(enabled);
    return 1;
}

extern "C" int psx_mod_reload_hd_texture_pack(void) {
    char error[512] = "";
    const int ok = gpu_hd_textures_reload(error, sizeof(error));
    if (!ok) std::fprintf(stderr, "psxrecomp: HD textures: %s\n", error);
    return ok;
}

/* Host-output observation reads: side-effect-free peeks of RAM, scratchpad
 * and BIOS ROM (psx_peek_word); MMIO and anything else reads 0, because a bus
 * read of a device register can change the device (SIO data pops the RX FIFO,
 * SIO_STAT ages the ACK). A misaligned halfword or word takes each byte at
 * its own address, as psx_read_* does outside this scope (memory.c
 * access_is_split). */
extern "C" int psx_mod_host_output_scope(void);
static uint32_t ho_peek_aligned_word(uint32_t address) {
    uint32_t v = 0;
    return psx_peek_word(address & ~3u, &v) ? v : 0u;
}
static uint8_t ho_peek_byte(uint32_t address) {
    return (uint8_t)(ho_peek_aligned_word(address) >> ((address & 3u) * 8u));
}
static uint32_t ho_peek_bytes(uint32_t address, uint32_t width) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < width; i++)
        v |= (uint32_t)ho_peek_byte(address + i) << (8u * i);
    return v;
}
static uint32_t ho_peek_word(uint32_t address) {
    return (address & 3u) ? ho_peek_bytes(address, 4u) : ho_peek_aligned_word(address);
}
static uint16_t ho_peek_half(uint32_t address) {
    if (address & 1u) return (uint16_t)ho_peek_bytes(address, 2u);
    return (uint16_t)(ho_peek_aligned_word(address) >> ((address & 2u) * 8u));
}
static void ho_drop_word(uint32_t, uint32_t) {}
static void ho_drop_half(uint32_t, uint16_t) {}
static void ho_drop_byte(uint32_t, uint8_t) {}

extern "C" uint8_t psx_mod_read_byte(uint32_t address) {
    if (psx_mod_host_output_scope()) return ho_peek_byte(address);
    return psx_host_read_byte(address);
}

extern "C" int psx_mod_current_resource_bytes(const char* resource_id,
                                               const uint8_t** bytes,
                                               uint64_t* size) {
    using namespace PSXRecompV4;
    if (bytes) *bytes = nullptr;
    if (size) *size = 0;
    if (!resource_id || !*resource_id || !bytes || !size) return 0;
    const auto& s = state();
    if (!s.initialized || !s.plan.ok || !s.current_plugin) return 0;
    for (const auto& resource : s.plan.resources) {
        if (resource.package_id == s.current_plugin->package_id &&
            resource.feature_id == s.current_plugin->feature_id &&
            resource.id == resource_id && resource.bytes) {
            *bytes = resource.bytes->data();
            *size = resource.bytes->size();
            return 1;
        }
    }
    return 0;
}

static bool mod_host_output_write_blocked(void);
extern "C" void psx_mod_write_byte(uint32_t address, uint8_t value) {
    if (mod_host_output_write_blocked()) return;
    psx_host_write_byte(address, value);
}

extern "C" uint16_t psx_mod_read_half(uint32_t address) {
    if (psx_mod_host_output_scope()) return ho_peek_half(address);
    return psx_host_read_half(address);
}

static bool mod_host_output_write_blocked(void);
extern "C" void psx_mod_write_half(uint32_t address, uint16_t value) {
    if (mod_host_output_write_blocked()) return;
    psx_host_write_half(address, value);
}

extern "C" uint32_t psx_mod_read_word(uint32_t address) {
    if (psx_mod_host_output_scope()) return ho_peek_word(address);
    return psx_host_read_word(address);
}

static bool mod_host_output_write_blocked(void);
extern "C" void psx_mod_write_word(uint32_t address, uint32_t value) {
    if (mod_host_output_write_blocked()) return;
    psx_host_write_word(address, value);
}

extern "C" void psx_mod_write_code_word(uint32_t address, uint32_t value) {
    if (mod_host_output_write_blocked()) return;
    psx_host_write_word(address, value);
    dirty_ram_mark_executable_range(address & 0x1FFFFFFFu, 4u);
}

extern "C" int psx_mod_host_output_scope(void);
extern "C" uint32_t psx_mod_alloc_guest_memory(uint32_t size,
                                                uint32_t alignment) {
    if (psx_mod_host_output_scope()) return 0;
    return psx_mod_memory_alloc(size, alignment);
}

extern "C" uint32_t psx_mod_alloc_gpu_dma_memory(uint32_t size,
                                                  uint32_t alignment) {
    if (psx_mod_host_output_scope()) return 0;
    return psx_mod_gpu_dma_memory_alloc(size, alignment);
}

namespace {
struct ModCounter {
    const char* name = nullptr;   /* caller literal; compared by content */
    uint64_t count = 0;
    uint64_t last_frame = 0;
};
constexpr size_t kModCounterCap = 128;
ModCounter g_mod_counters[kModCounterCap];
size_t g_mod_counter_count = 0;
uint64_t g_mod_counter_overflow = 0;
}  // namespace

extern "C" int psx_mod_register_command(const char* name, PSXModCommandFn fn) {
    return psx::mod_command_registry().add(name, fn);
}

extern "C" int psx_mod_run_command(const char* name, const char* args, char* reply, int cap) {
    return psx::mod_command_registry().run(name, args, reply, cap);
}

extern "C" void psx_mod_counter_add(const char* name, uint32_t delta) {
    if (!name || !name[0]) return;
    for (size_t i = 0; i < g_mod_counter_count; i++) {
        ModCounter& c = g_mod_counters[i];
        if (c.name == name || std::strcmp(c.name, name) == 0) {
            c.count += delta;
            c.last_frame = g_mod_vblanks;
            return;
        }
    }
    if (g_mod_counter_count == kModCounterCap) {
        g_mod_counter_overflow += delta;
        return;
    }
    ModCounter& c = g_mod_counters[g_mod_counter_count++];
    c.name = name;
    c.count = delta;
    c.last_frame = g_mod_vblanks;
}

/* Debug-server accessor: copies up to `cap` entries; returns the total count
 * of distinct counters and writes the overflow bucket. */
extern "C" int psx_mod_counters_snapshot(const char** names, uint64_t* counts,
                                         uint64_t* last_frames, int cap,
                                         uint64_t* overflow) {
    const int n = (int)g_mod_counter_count;
    for (int i = 0; i < n && i < cap; i++) {
        names[i] = g_mod_counters[i].name;
        counts[i] = g_mod_counters[i].count;
        last_frames[i] = g_mod_counters[i].last_frame;
    }
    if (overflow) *overflow = g_mod_counter_overflow;
    return n;
}

extern "C" int32_t psx_mod_widescreen_x_margin(void) {
    return (int32_t)psx_ws_x_margin();
}
extern "C" int32_t psx_mod_widescreen_view_x_margin(void) {
    return (int32_t)gpu_ws_configured_x_reveal();
}
extern "C" void psx_mod_set_widescreen_view_anchor(int enabled, int32_t shift) {
    gpu_ws_set_manual_view_anchor(enabled, shift);
}
extern "C" void psx_mod_set_widescreen_edge_stretch(int enabled) {
    gpu_ws_set_edge_stretch(enabled);
}
extern "C" void psx_mod_set_widescreen_view_reveal(int enabled, int32_t avail_left,
                                                   int32_t avail_right) {
    gpu_ws_set_view_reveal(enabled, avail_left, avail_right);
}
extern "C" int psx_mod_widescreen_view_reveal(int32_t *avail_left, int32_t *avail_right) {
    return gpu_ws_view_reveal(avail_left, avail_right);
}
extern "C" void psx_mod_set_widescreen_shutter(uint32_t open_q16) {
    gpu_ws_set_shutter_open(open_q16);
}
extern "C" uint32_t psx_mod_widescreen_shutter(void) {
    return gpu_ws_shutter_open();
}
extern "C" void psx_mod_set_widescreen_fixed_frame(int enabled) {
    gpu_ws_set_fixed_frame(enabled);
}

extern "C" void psx_mod_tag_hud_primitive(uint32_t primitive, int edge) {
    gpu_ws_tag_hud_primitive(primitive, edge);
}
extern "C" void psx_mod_anchor_hud_primitive(uint32_t primitive, int edge) {
    gpu_ws_tag_hud_prim(primitive, edge);
}
extern "C" void psx_mod_set_gte_sxy_tracking(int enabled) {
    gpu_ws_set_gte_sxy_tracking(enabled);
}
extern "C" int psx_mod_gte_sxy_recent(int32_t x, int32_t y) {
    return gpu_ws_gte_sxy_recent(x, y);
}
extern "C" void psx_mod_anchor_hud_primitive_projected(uint32_t primitive, int edge) {
    gpu_ws_tag_hud_prim_projected(primitive, edge);
}
extern "C" void psx_mod_tag_screen_mask_quad(uint32_t primitive) {
    gpu_ws_tag_screen_mask_quad(primitive);
}
extern "C" void psx_mod_tag_reveal_edge_quad(uint32_t primitive, int edges) {
    gpu_ws_tag_reveal_edge_quad(primitive, edges);
}
extern "C" void psx_mod_tag_radial_screen_mask_quad(uint32_t primitive, float scale) {
    gpu_ws_tag_radial_screen_mask_quad(primitive, scale);
}

extern "C" void psx_mod_tag_world_primitive(uint32_t primitive, int is_world) {
    gpu_ws_tag_world_primitive(primitive, is_world);
}
extern "C" void psx_mod_tag_world_primitive_layer(uint32_t primitive, unsigned layer) {
    gpu_ws_tag_world_primitive_layer(primitive, layer);
}
extern "C" void psx_mod_tag_feedback_rect(uint32_t primitive) {
    gpu_ws_tag_feedback_rect(primitive);
}

extern "C" void psx_mod_set_adaptive_backdrop_preload(int enabled) {
    gpu_ws_set_adaptive_backdrop_preload(enabled);
}

/*
 * The presenter's own view of the scanned-out picture. Plugins that draw
 * overlay primitives need the real edge, and the visible width depends on the
 * GP1(06h) horizontal range, which GPUSTAT does not carry -- so a plugin
 * cannot derive this itself. Zero means "not established yet"; the header
 * tells callers to skip drawing rather than guess.
 */
extern "C" uint32_t psx_mod_display_width(void) {
    GpuDisplayInfo info;
    std::memset(&info, 0, sizeof(info));
    gpu_get_display_info(&info);
    return info.width;
}

extern "C" uint32_t psx_mod_display_height(void) {
    GpuDisplayInfo info;
    std::memset(&info, 0, sizeof(info));
    gpu_get_display_info(&info);
    return info.height;
}

extern "C" int psx_mod_register_function_entry_plugin(
    const char* id, uint32_t address, PSXModFunctionEntryCallback callback) {
    using namespace PSXRecompV4;
    if (!id || !address || !callback) return 0;
    return mod_register_function_entry_plugin(id, address, callback) ? 1 : 0;
}

extern "C" int psx_mod_register_function_filter_plugin(
    const char* id, uint32_t address, PSXModFunctionFilterCallback callback) {
    using namespace PSXRecompV4;
    if (!id || !address || !callback) return 0;
    return mod_register_function_filter_plugin(id, address, callback) ? 1 : 0;
}

extern "C" int psx_mod_finish_function(CPUState* cpu) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    if (psx_mod_host_output_scope()) return 0;
    if (!cpu || s.current_function_cpu != cpu || !s.current_plugin) return 0;
    s.current_function_finished = true;
    return 1;
}

extern "C" int psx_mod_register_guest_function_plugin(
    const char* id, uint32_t address, PSXModFunctionEntryCallback callback) {
    return id && PSXRecompV4::mod_register_guest_function_plugin(id, address, callback);
}

extern "C" int psx_mod_local_view_scope(void);
/* A netplay own-view plan's hooks wait for the sandboxed own-view render; the
 * shared simulation never runs them. */
static int mod_plan_hooks_parked(void) {
    return PSXRecompV4::state().netplay_view_plan && !psx_mod_local_view_scope();
}

extern "C" int psx_mod_register_function_override(
    const char* id, uint32_t address, PSXModFunctionOverrideFn fn,
    const uint32_t* expected_words, int n_words, int32_t credit) {
    using namespace PSXRecompV4;
    if (!id || !*id || !(address & 0x1fffffffu) || (address & 3u) || !fn) return 0;
    if (n_words < 0 || n_words > FO_MAX_GUARD_WORDS) return 0;
    if (n_words > 0 && !expected_words) return 0;
    if (credit < FO_CREDIT_SELF) return 0;
    /* An optional ":label" suffix names this override in diagnostics (the
     * `func_override` TCP command) without multiplying manifest plugin ids —
     * gating and resolver availability use only the part before the ':'.
     * "pkg.feature:aim" and "pkg.feature:fire" are two overrides under the
     * one manifest plugin "pkg.feature". */
    const char* colon = strchr(id, ':');
    const std::string plugin_id = colon ? std::string(id, colon - id)
                                        : std::string(id);
    if (plugin_id.empty() || (colon && !colon[1])) return 0;
    auto& plugins = function_override_plugins();
    const auto duplicate = std::find_if(
        plugins.begin(), plugins.end(),
        [&](const FunctionOverridePlugin& item) {
            return item.id == id && item.address == address;
        });
    if (duplicate != plugins.end()) return 0;
    FunctionOverridePlugin plugin;
    plugin.id = id;
    plugin.plugin = plugin_id;
    plugin.address = address;
    plugin.fn = fn;
    for (int i = 0; i < n_words; ++i) plugin.guard[i] = expected_words[i];
    plugin.n_guard = n_words;
    plugin.credit = credit;
    plugins.push_back(plugin);
    /* Mark the plugin id available to the package resolver so a manifest can
     * gate an override-only plugin (multiple overrides may share one). */
    mod_register_function_override_marker(plugin_id);
    return 1;
}

extern "C" int psx_mod_dispatch_guest_function(CPUState* cpu, uint32_t address) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_guest_functions || !cpu || address >= 0xC0000000u) return 0;
    if (mod_plan_hooks_parked()) return 0;
    const auto& functions = active_guest_functions();
    const uint32_t key = function_entry_key(address);
    auto it = std::lower_bound(functions.begin(), functions.end(), key,
        [](const auto& function, uint32_t k) { return function.key < k; });
    if (it == functions.end() || it->key != key) return 0;
    invoke_plugin_callback(state(), it->plugin, cpu, false, [&]() {
        it->callback(cpu, address);
        return false;
    });
    cpu->pc = cpu->gpr[31];
    return 1;
}

extern "C" int psx_mod_register_instruction_plugin(const char* id, uint32_t address,
                                                    uint32_t expected, PSXModFunctionEntryCallback callback) {
    return id && PSXRecompV4::mod_register_instruction_plugin(id, address, expected, callback);
}

extern "C" void psx_mod_instruction(CPUState* cpu, uint32_t address, uint32_t instruction) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_instruction_hooks || !cpu || address >= 0xC0000000u) return;
    if (mod_plan_hooks_parked()) return;
    const auto& hooks = active_instruction_hooks();
    const auto key = function_entry_key(address);
    auto it = std::lower_bound(hooks.begin(), hooks.end(), key,
                              [](const auto& h, uint32_t k) { return h.key < k; });
    for (; it != hooks.end() && it->key == key; ++it) {
        if (!it->callback || it->expected != instruction || psx_mod_read_word(address) != instruction) continue;
        const uint32_t pc = cpu->pc;
        invoke_plugin_callback(state(), it->plugin, nullptr, false, [&]() {
            it->callback(cpu, address);
            return false;
        });
        if (cpu->pc != pc) std::abort();
        cpu->gpr[0] = 0;
    }
}

extern "C" int psx_mod_instruction_range_has_hook(uint32_t begin, uint32_t end) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_instruction_hooks || mod_plan_hooks_parked()) return 0;
    if (begin >= 0xC0000000u || end <= begin || end > 0xC0000000u) return 1;
    const uint32_t low = function_entry_key(begin);
    const uint64_t high = uint64_t(low) + (end - begin);
    if (high > 0x20000000u) return 1;
    const auto& hooks = active_instruction_hooks();
    auto it = std::lower_bound(hooks.begin(), hooks.end(), low,
                              [](const auto& h, uint32_t k) { return h.key < k; });
    for (; it != hooks.end() && it->key < high; ++it)
        if (it->callback || it->memory_address) return 1;
    return 0;
}

extern "C" int psx_mod_instruction_range_has_unhandled_hook(uint32_t begin, uint32_t end,
    const PSXModNativeInstructionAdapter *handled, uint32_t count) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_instruction_hooks || mod_plan_hooks_parked()) return 0;
    if (begin >= 0xC0000000u || end <= begin || end > 0xC0000000u ||
        (count && !handled)) return 1;
    const uint32_t low = function_entry_key(begin);
    const uint64_t high = uint64_t(low) + (end - begin);
    if (high > 0x20000000u) return 1;
    const auto& hooks = active_instruction_hooks();
    auto it = std::lower_bound(hooks.begin(), hooks.end(), low,
                              [](const auto& h, uint32_t k) { return h.key < k; });
    for (; it != hooks.end() && it->key < high; ++it) {
        if (it->memory_address) return 1;
        if (!it->callback) continue;
        bool matched = false;
        for (uint32_t i = 0; i < count; ++i)
            if (handled[i].address < 0xC0000000u && handled[i].callback &&
                function_entry_key(handled[i].address) == it->key &&
                handled[i].expected == it->expected && handled[i].callback == it->callback)
                matched = true;
        if (!matched) return 1;
    }
    return 0;
}

extern "C" int psx_mod_register_memory_address_plugin(const char* id, uint32_t pc,
    uint32_t expected, PSXModMemoryAddressCallback callback) {
    return id && PSXRecompV4::mod_register_memory_address_plugin(id, pc, expected, callback);
}

extern "C" uint32_t psx_mod_memory_address(const CPUState* cpu, uint32_t pc,
    uint32_t instruction, uint32_t address) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_instruction_hooks || !cpu || pc >= 0xC0000000u || mod_plan_hooks_parked())
        return address;
    const auto& hooks = active_instruction_hooks();
    const uint32_t key = function_entry_key(pc);
    auto it = std::lower_bound(hooks.begin(), hooks.end(), key,
                              [](const auto& h, uint32_t k) { return h.key < k; });
    for (; it != hooks.end() && it->key == key; ++it) {
        if (!it->memory_address || it->expected != instruction || psx_mod_read_word(pc) != instruction) continue;
        uint32_t next = address;
        invoke_plugin_callback(state(),it->plugin,nullptr,false,[&]() {
            next = it->memory_address(cpu,pc,instruction,address);
            return false;
        });
        if ((next ^ address) & 3u) {
            psx_mod_counter_add("mod.memory_address.bad_alignment", 1);
            continue;
        }
        address = next;
    }
    return address;
}

static int game_netplay_function_entry(CPUState* cpu, uint32_t address);

/* Netplay host-output plugins ([[plugin]] netplay = "host_output") run their
 * entry hooks in the shared simulation while the rest of the own-view plan is
 * parked. They observe only: each callback gets a private copy of the CPU
 * state (register changes to it are discarded; its bus pointers peek RAM /
 * ROM and drop writes), psx_mod_read_* peek too (no MMIO side effects), a
 * completion request is
 * ignored, and every guest-mutating mod service refuses while one runs
 * (psx_mod_host_output_scope), so the shared simulation is bit-identical
 * with or without them. */
static int s_host_output_depth;

extern "C" int psx_mod_host_output_scope(void) {
    return s_host_output_depth > 0 &&
           PSXRecompV4::state().netplay_view_plan ? 1 : 0;
}

static void run_host_output_hooks(CPUState* cpu, uint32_t address) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    const auto& table = active_function_entry_hooks();
    const uint32_t key = function_entry_key(address);
    auto it = std::lower_bound(
        table.begin(), table.end(), key,
        [](const ActiveFunctionEntryHook& hook, uint32_t k) { return hook.key < k; });
    for (; it != table.end() && it->key == key; ++it) {
        if (!it->plugin || !it->plugin->netplay_host_output || !it->callback)
            continue;
        CPUState view = *cpu;   /* observation copy: peek reads, dropped writes */
        view.read_word = ho_peek_word;   view.write_word = ho_drop_word;
        view.read_half = ho_peek_half;   view.write_half = ho_drop_half;
        view.read_byte = ho_peek_byte;   view.write_byte = ho_drop_byte;
        const int previous_depth = s_host_output_depth;
        s_host_output_depth = previous_depth + 1;
        try {
            invoke_plugin_callback(s,it->plugin,&view,false,[&]() {
                it->callback(&view,address);
                s.current_function_finished = false;
                return false;
            });
        } catch (...) {
            s_host_output_depth = previous_depth;
            throw;
        }
        s_host_output_depth = previous_depth;
    }
}

/* Memory writes from a host-output plugin while a netplay plan is live would
 * exist on one peer only. */
static bool mod_host_output_write_blocked(void) {
    const auto& s = PSXRecompV4::state();
    return psx_mod_host_output_scope() ||
           (s.netplay_view_plan && s.current_plugin &&
            s.current_plugin->netplay_host_output);
}

extern "C" int psx_mod_function_entry(CPUState* cpu, uint32_t address) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_function_entry_hooks || !cpu) return 0;
    RuntimeMods& s = state();
    if (mod_plan_hooks_parked()) {
        run_host_output_hooks(cpu, address);
        return game_netplay_function_entry(cpu, address);
    }
    const auto& table = active_function_entry_hooks();
    const uint32_t key = function_entry_key(address);
    auto it = std::lower_bound(
        table.begin(), table.end(), key,
        [](const ActiveFunctionEntryHook& hook, uint32_t k) { return hook.key < k; });
    for (; it != table.end() && it->key == key; ++it) {
        const bool handled = invoke_plugin_callback(s, it->plugin, cpu, true, [&]() {
            if (it->callback) it->callback(cpu, address);
            /* Either completion form skips the body: an entry callback that
             * called psx_mod_finish_function(), or a filter returning nonzero. */
            return s.current_function_finished || (it->filter && it->filter(cpu, address));
        });
        if (handled) {
            cpu->pc = cpu->gpr[31];
            return 1;
        }
    }
    return game_netplay_function_entry(cpu, address);
}

static bool game_netplay_hooks_enabled() {
    if (psx_netplay_active()) return true;
    static const bool offline_probe = [] {
        const char* e = std::getenv("PSX_GAME_FILTER_OFFLINE_PROBE");
        return e && std::strcmp(e, "1") == 0;
    }();
    return offline_probe;
}

extern "C" int psx_mod_function_entry_has_hook(uint32_t address) {
    using namespace PSXRecompV4;
    if (!g_psx_mod_function_entry_hooks) return 0;
    const uint32_t key = function_entry_key(address);
    auto has_key = [key](const auto& table) {
        auto it = std::lower_bound(
            table.begin(), table.end(), key,
            [](const auto& hook, uint32_t value) { return hook.key < value; });
        return it != table.end() && it->key == key;
    };
    return has_key(active_function_entry_hooks()) ||
           (has_key(game_netplay_entry_hooks()) && game_netplay_hooks_enabled());
}

static int register_game_netplay_hook(uint32_t address,
                                      PSXModFunctionEntryCallback callback,
                                      PSXModFunctionFilterCallback filter) {
    using namespace PSXRecompV4;
    if (!address || (!callback && !filter)) return 0;
    auto& table = game_netplay_entry_hooks();
    const uint32_t key = function_entry_key(address);
    for (const auto& hook : table)
        if (hook.key == key && hook.callback == callback && hook.filter == filter) return 1;
    table.push_back({key, callback, filter, nullptr});
    std::stable_sort(table.begin(), table.end(),
                     [](const ActiveFunctionEntryHook& a,
                        const ActiveFunctionEntryHook& b) { return a.key < b.key; });
    update_function_entry_count();
    return 1;
}

extern "C" int psx_game_register_netplay_function_entry(
    uint32_t address, PSXModFunctionEntryCallback callback) {
    return callback ? register_game_netplay_hook(address, callback, nullptr) : 0;
}

extern "C" int psx_game_register_netplay_function_filter(
    uint32_t address, PSXModFunctionFilterCallback filter) {
    return filter ? register_game_netplay_hook(address, nullptr, filter) : 0;
}

/* Game netplay hooks run only in a netplay session, after the mod plan's
 * hooks (which a match clears). PSX_GAME_FILTER_OFFLINE_PROBE=1 runs them
 * offline too, to test a title's netplay path without opening a session. */
static int game_netplay_function_entry(CPUState* cpu, uint32_t address) {
    using namespace PSXRecompV4;
    const auto& table = game_netplay_entry_hooks();
    if (table.empty()) return 0;
    if (!game_netplay_hooks_enabled()) return 0;
    const uint32_t key = function_entry_key(address);
    auto it = std::lower_bound(
        table.begin(), table.end(), key,
        [](const ActiveFunctionEntryHook& hook, uint32_t k) { return hook.key < k; });
    for (; it != table.end() && it->key == key; ++it) {
        if (it->callback) it->callback(cpu, address);
        if (it->filter && it->filter(cpu, address)) {
            cpu->pc = cpu->gpr[31];
            return 1;
        }
    }
    return 0;
}

extern "C" int psx_mod_function_entry_active(void) {
    return PSXRecompV4::function_entry_depth != 0 || func_override_active() ||
        psx_mod_function_replacement_depth() != 0;
}

extern "C" int mod_runtime_interpreted_pc_is_mod(uint32_t pc) {
    using namespace PSXRecompV4;
    /* Guest calls made by either callback retain the existing context across
     * nested calls and scheduler escapes. Do not treat all title overrides
     * as mod execution. */
    if (function_entry_depth || psx_mod_function_replacement_depth()) return 1;
    const RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok || !s.main_applied) return 0;
    const uint32_t phys = pc & 0x1FFFFFFFu;
    if (phys >= PSX_MAIN_RAM_WINDOW_BYTES) return 0;
    const uint32_t ram = psx_ram_map_read(phys);
    for (const auto& write : s.plan.writes) {
        if (write.target != ModPatchTarget::MainExe) continue;
        const auto overlaps = [&](uint64_t offset, size_t size) {
            if (!size || write.location + offset > UINT32_MAX) return false;
            const uint32_t begin = (uint32_t)(write.location + offset) & 0x1FFFFFFFu;
            if (begin >= PSX_MAIN_RAM_WINDOW_BYTES) return false;
            const uint32_t mapped = psx_ram_map_read(begin);
            return (uint64_t)ram < (uint64_t)mapped + size &&
                   (uint64_t)ram + 4u > mapped;
        };
        if (write.fields.empty()) {
            if (overlaps(0, write.replacement.size())) return 1;
        } else for (const auto& field : write.fields) {
            if (overlaps(field.offset, field.replacement.size())) return 1;
        }
    }
    return 0;
}

extern "C" void mod_runtime_function_entry_context_save(ModFunctionEntryContext *out) {
    out->depth = PSXRecompV4::function_entry_depth;
    out->replacement_depth = psx_mod_function_replacement_depth();
    out->plugin = PSXRecompV4::state().current_plugin;
    out->cpu = PSXRecompV4::state().current_function_cpu;
    out->finished = PSXRecompV4::state().current_function_finished;
}

extern "C" void mod_runtime_function_entry_context_restore(const ModFunctionEntryContext *in) {
    PSXRecompV4::function_entry_depth = in->depth;
    psx_mod_function_replacement_restore_depth(in->replacement_depth);
    PSXRecompV4::state().current_plugin =
        static_cast<const PSXRecompV4::ModResolution::Plugin *>(in->plugin);
    PSXRecompV4::state().current_function_cpu = in->cpu;
    PSXRecompV4::state().current_function_finished = in->finished != 0;
}

/* Apply the committed plan's disc writes and overlays to one sector. The
 * emulated drive reaches this only after mod_runtime_enable_disc_patches()
 * (reference reads before then must see the original image); host-side
 * preparation through psx_mod_read_disc_file() always sees the effective disc,
 * including during plugin activation, which runs before the drive is enabled. */
static void patch_committed_disc_sector(uint32_t lba, int raw_sector,
                                        uint8_t* bytes, uint32_t size) {
    using namespace PSXRecompV4;
    RuntimeMods& s = state();
    if (!s.initialized || s.disc_guard_failed || !bytes || size == 0) return;
    if (!raw_sector) for (const auto& patch:s.derived_disc_patches) {
        const uint64_t base=uint64_t(lba)*2048;
        const uint64_t begin=std::max(base,patch.offset);
        const uint64_t end=std::min(base+size,patch.offset+patch.bytes.size());
        if(begin<end) std::memcpy(bytes+size_t(begin-base),
            patch.bytes.data()+size_t(begin-patch.offset),size_t(end-begin));
    }
    /* Raw Mode2 Form1 reads are also the source of the 2048-byte logical
     * stream consumed by the emulated CD controller. Apply raw claims to the
     * complete sector, then user-data claims to its payload window. Form2/XA
     * and CDDA sectors deliberately do not receive disc_user overlays. */
    const bool has_mode2_form1_user_data =
        raw_sector && size >= 2072 && bytes[15] == 2 &&
        (bytes[18] & 0x20u) == 0;
    const ModPatchTarget target =
        raw_sector ? ModPatchTarget::DiscRaw : ModPatchTarget::DiscUser;
    const uint64_t base = (uint64_t)lba * size;
    const uint64_t end = base + size;
    const auto& index = raw_sector ? s.raw_disc_index : s.user_disc_index;
    const auto sector = index.find(lba);
    const auto& overlay_index =
        raw_sector ? s.raw_overlay_index : s.user_overlay_index;
    const auto overlay_sector = overlay_index.find(lba);
    if (sector == index.end() && overlay_sector == overlay_index.end()) {
        if (has_mode2_form1_user_data)
            patch_committed_disc_sector(lba, 0, bytes + 24, 2048);
        return;
    }
    if (sector != index.end()) {
        for (size_t write_index : sector->second) {
            const ModResolution::Write& write = s.plan.writes[write_index];
            if (write.target != target || write.location < base ||
                write.location + write.expected.size() > end) continue;
            const size_t offset = (size_t)(write.location - base);
            if (std::memcmp(bytes + offset, write.expected.data(),
                            write.expected.size()) != 0) {
                std::fprintf(stderr,
                    "psxrecomp: disc mod plan %s rejected at LBA %u+%zu "
                    "(expected-byte guard failed; disc overlay disabled)\n",
                    s.plan.fingerprint.c_str(), lba, offset);
                s.disc_guard_failed = true;
                return;
            }
        }
        for (size_t write_index : sector->second) {
            const ModResolution::Write& write = s.plan.writes[write_index];
            if (write.target != target || write.location < base ||
                write.location + write.expected.size() > end) continue;
            const size_t offset = (size_t)(write.location - base);
            if (write.fields.empty()) {
                std::memcpy(bytes + offset, write.replacement.data(),
                            write.replacement.size());
            } else {
                for (const ModResolution::Write::Field& field :
                     write.fields)
                    std::memcpy(
                        bytes + offset +
                            static_cast<size_t>(field.offset),
                        field.replacement.data(),
                        field.replacement.size());
            }
        }
    }
    if (overlay_sector != overlay_index.end()) {
        for (size_t overlay_index_value : overlay_sector->second) {
            const ModResolution::Overlay& overlay =
                s.plan.overlays[overlay_index_value];
            const uint64_t overlay_end =
                overlay.location + overlay.payload.size();
            const uint64_t copy_begin = std::max(base, overlay.location);
            const uint64_t copy_end = std::min(end, overlay_end);
            if (copy_begin >= copy_end) continue;
            const size_t destination = (size_t)(copy_begin - base);
            const size_t source = (size_t)(copy_begin - overlay.location);
            const size_t count = (size_t)(copy_end - copy_begin);
            std::memcpy(bytes + destination,
                        overlay.payload.data() + source, count);
        }
    }
    if (has_mode2_form1_user_data && !s.disc_guard_failed)
        patch_committed_disc_sector(lba, 0, bytes + 24, 2048);
}

extern "C" void mod_runtime_patch_disc_sector(uint32_t lba, int raw_sector,
                                               uint8_t* bytes, uint32_t size) {
    if (!PSXRecompV4::state().disc_enabled) return;
    patch_committed_disc_sector(lba, raw_sector, bytes, size);
}

/* In-game menu host (psx_menu_host.h): the same feature edits as the launcher
 * ABI provider, without its types. Main thread. */
extern "C" int psx_mod_feature_enable(const char* package_id, const char* feature_id, int enabled) {
    return PSXRecompV4::feature_enable_impl(package_id, feature_id, enabled);
}
extern "C" int psx_mod_feature_selected(const char* package_id, const char* feature_id) {
    using namespace PSXRecompV4;
    if (!package_id || !feature_id || !state().initialized) return 0;
    return state().manager.feature_enabled(package_id, feature_id) ? 1 : 0;
}
extern "C" int psx_mod_feature_active(const char* package_id, const char* feature_id) {
    using namespace PSXRecompV4;
    if (!package_id || !feature_id) return 0;
    RuntimeMods& s = state();
    if (!s.initialized || !s.plan.ok) return 0;
    for (const ModResolution::Plugin& plugin : s.plan.plugins)
        if (plugin.package_id == package_id && plugin.feature_id == feature_id) return 1;
    return 0;
}
extern "C" int psx_mod_feature_set_option(const char* package_id, const char* feature_id,
                                          const char* option_id, const char* value) {
    return PSXRecompV4::feature_set_option_impl(package_id, feature_id, option_id, value);
}
