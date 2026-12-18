#pragma once

#include <stdint.h>

#ifdef __cplusplus
#include <filesystem>
#include <string>
#include <vector>
#include "mod_packages.h"
struct PsxLobbyMatchCaps;
#if defined(RECOMP_LAUNCHER)
#include "recomp_launcher.h"
#endif

namespace PSXRecompV4 {

bool mod_runtime_initialize(const std::filesystem::path& root,
                            const std::string& game_id,
                            uint32_t game_entry_pc,
                            const std::filesystem::path& exe_path = {},
                            std::string* error = nullptr);
bool mod_runtime_commit(const std::filesystem::path& disc_path = {},
                        std::string* error = nullptr,
                        bool save_selection = true);
/* Prepare a preboot launcher selection; the audited runtime retains a ticket. */
bool mod_runtime_prepare_for_launcher(const std::filesystem::path& disc_path,
                                      std::string* error = nullptr,
                                      const ModPrepareProgress& progress = {});

/* Audited preboot only: load and verify a plan using existing receipts.
 * A miss never invokes a media converter or computes a disc digest. */
bool mod_runtime_try_prepare_cached(const std::filesystem::path& disc_path);

/* Prepare enabled media without installing a guest plan or saving choices. */
bool mod_runtime_prepare_resources(const std::filesystem::path& disc_path,
                                   std::string* error = nullptr);
/* Apply a host-published online/LAN plan without rewriting persisted offline
 * choices. An explicit empty host plan means vanilla; direct launches without
 * a published plan retain local choices and require transport consensus. */
bool mod_runtime_commit_for_netplay(const std::filesystem::path& disc_path = {},
                                    std::string* error = nullptr);
/* Direct/LAN: retain the locally selected verified plan. The transport must
 * compare session_plan_fp() on every peer before executing the guest. */
bool mod_runtime_commit_for_direct_netplay(const std::filesystem::path& disc_path,
                                           std::string* error = nullptr);
/* Run the netplay session with no mods, and log that it is vanilla. */
bool mod_runtime_clear_for_netplay(std::string* error = nullptr);
/* Install only the executable's trusted simulation profile (if registered).
 * Original-disc reads remain available; offline selections are never saved. */
bool mod_runtime_commit_netplay(const std::filesystem::path& disc_path = {},
                                std::string* error = nullptr);
bool mod_runtime_netplay_settings_fingerprint(const PsxLobbyMatchCaps& caps,
                                               std::string& fingerprint,
                                               std::string* error = nullptr);
bool mod_runtime_netplay_profile_content_fingerprint(const PsxLobbyMatchCaps& caps,
                                                     const std::filesystem::path& disc_path,
                                                     std::string& fingerprint,
                                                     std::string* error = nullptr);
/* [netplay] content_negotiation from game.toml. Off (default): clear package
 * simulation mods; an executable-owned profile takes precedence when present. */
void mod_runtime_set_netplay_content_negotiation(bool enabled);
bool mod_runtime_netplay_content_negotiation();
/* Restore the pre-session selection before returning to the launcher. */
void mod_runtime_end_netplay();
void mod_runtime_set_session_plan_fp(const std::string& fp);
const std::string& mod_runtime_session_plan_fp();
std::string mod_runtime_plan_fingerprint_portable();
/* Netplay: clear the plan, then keep only the player's own features whose
 * every contribution is a [[plugin]] with netplay = "local_view" (no writes,
 * overlays or derived discs). They activate as usual, but their hooks run
 * only inside psx_mod_render_local_view and their vblank/savestate callbacks
 * not at all, so the shared simulation stays stock. Never saves state.toml. */
bool mod_runtime_commit_netplay_view(const std::filesystem::path& disc_path,
                                     std::string* error = nullptr);
/* 1 while the session plan is such an own-view plan. */
bool mod_runtime_netplay_view_active();
/* 1 while that plan holds a [[plugin]] netplay = "input" (a pad transform
 * applied to this player's own pad at netplay staging). */
bool mod_runtime_netplay_input_active();
/* Limit the existing lobby mod picker to a trusted title's loader feature. */
void mod_runtime_set_netplay_lobby_view(bool active);
/* Native loader offers must identify the actual selected disc, including
 * before the first offline commit. Same-path replacements are remeasured. */
std::string mod_runtime_plan_fingerprint_portable(const std::filesystem::path& disc_path,
                                                 std::string* error = nullptr);
/* "package/feature" keys of `plan` that qualify as own-view features. */
std::vector<std::string> mod_runtime_netplay_view_features(const ModResolution& plan);
/* 1 when the selected package's feature is host-only (ModFeature::host_only):
 * it is the player's own in every netplay mode, so a lobby plan never
 * publishes it and a host's plan never switches it. */
bool mod_runtime_feature_host_only(const std::string& package_id,
                                   const std::string& feature_id);
/* Persisted local choice, restricted to host-only features. */
bool mod_runtime_local_feature_enabled(const std::string& package_id,
                                       const std::string& feature_id);
const std::string& mod_runtime_fingerprint();
/* Empty if the current mount has no verified content identity. */
std::string mod_runtime_mounted_disc_digest();
/* Empty scope preserves existing slots. Isolated packages require a committed,
 * verified content plan; resource preparation/preview alone establishes none. */
bool mod_runtime_savestate_scope(std::string& scope, std::string* error = nullptr);
/* Host diagnostics may copy the persisted offline selection from this root. */
const std::filesystem::path& mod_runtime_root();
const std::filesystem::path& mod_runtime_effective_disc_path();
/* Verified source media before optional derived-image preparation. */
const std::filesystem::path& mod_runtime_original_disc_path();
/* Read an effective-disc file as whole sectors (true end-of-file tail bytes
 * included). max_bytes = 0 allows a full CD. Emulation-thread only. */
bool mod_runtime_read_disc_file_sectors(const std::string& path, uint32_t max_bytes,
                                        std::vector<uint8_t>& padded, uint32_t& lba,
                                        uint32_t& size, std::string* error = nullptr);

#if defined(RECOMP_LAUNCHER)
const ::RecompLauncherCModProvider* mod_runtime_launcher_provider();
/* [runtime] hide_hidden_mod_features: the launcher never presents a hidden
 * feature (recomp-ui RecompLauncherCModProvider::hide_hidden_features). */
void mod_runtime_set_hide_hidden_features(bool hide);
#endif

} // namespace PSXRecompV4
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Called before a guest dispatch. Applies the complete main-EXE plan
 * transactionally on the first dispatch to the configured entry point. */
void mod_runtime_on_dispatch(uint32_t target);
/* Committed plan write ranges and live function-hook/replacement context.
 * Emulation-thread only; this classification never changes mod permissions. */
int mod_runtime_interpreted_pc_is_mod(uint32_t pc);
/* A full-machine savestate restores guest RAM after the initial entry-point
 * application. Reapply the already-validated main-EXE plan so the current
 * enabled mod selection remains authoritative after the restore. */
void mod_runtime_on_savestate_loaded(void);
/* Host-only heartbeat during long plugin disc reads; NULL clears it. */
void mod_runtime_set_progress_hook(void (*hook)(void));
/* Snapshot providers use the committed simulation plan, never pending UI
 * selections or netplay local-view-only packages. Emulation-thread only. */
int mod_runtime_snapshot_package_active(const char *package_id);
/* Invokes activation callbacks for the committed plan. Call after the final
 * launcher commit and before renderer/window initialization. */
void mod_runtime_activate_plugins(void);
/* A trusted setter just forced driver vsync off (psx_mod_set_frame_interpolation,
 * psx_mod_set_native_vblank_rate). From inside a plugin callback this records
 * the plugin's feature, so the launcher's mod provider reports it as forcing
 * vsync off for the rest of the process even when its manifest does not say
 * vsync = "off" -- and names the undeclared feature once on stdout. */
void mod_runtime_note_vsync_forced_off(void);
/* NULL on success; a non-NULL arming failure requires refusing this launch. */
const char* mod_runtime_activation_error(void);
void mod_runtime_on_vblank(void);
/* Host VBlank query for the active title's optional disc-request provider. */
int mod_runtime_disc_request(int *ready);
/* Host-side disc reads for plugins (psx_mod_read_disc_file and friends) follow
 * the image the guest drive has mounted. `path` returns the mounted image's
 * path, `index` its 1-based roster position. NULL restores the boot disc. */
void mod_runtime_set_mounted_disc_resolver(const char* (*path)(void), int (*index)(void));
/* Host-only callback continuation. Exception/render landings restore the live
 * outer callback; scheduler escapes restore an empty context after abandoning
 * all callbacks. Never serialize this into guest saves. */
typedef struct ModFunctionEntryContext {
    uint32_t depth;
    uint32_t replacement_depth;
    const void *plugin;
    struct CPUState *cpu;
    int finished;
} ModFunctionEntryContext;
void mod_runtime_function_entry_context_save(ModFunctionEntryContext *out);
void mod_runtime_function_entry_context_restore(const ModFunctionEntryContext *in);
void mod_runtime_patch_disc_sector(uint32_t lba, int raw_sector,
                                   uint8_t* bytes, uint32_t size);
void mod_runtime_enable_disc_patches(void);
int mod_runtime_read_disc_extent(uint32_t lba, int raw_sector,
                                 uint8_t* bytes, uint32_t size);
uint32_t mod_runtime_disc_extent_start(void);
uint32_t mod_runtime_disc_sector_count(uint32_t base_count);
int mod_runtime_cdda_track_count(void); /* zero when no playlist is active */
uint32_t mod_runtime_cdda_track_start(int track); /* zero = lead-out */
/* 0 unavailable, 1 copied external PCM, 2 mapped to mounted-disc LBA. */
int mod_runtime_read_cdda_sector(uint32_t lba, uint8_t* bytes, uint32_t size,
                                 uint32_t* source_lba);

#ifdef __cplusplus
}
#endif
