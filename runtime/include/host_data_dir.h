#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <system_error>

/* Opt-in data folder for one run, named by whoever starts the game: a script,
 * a package or an external launcher. RECOMP_DATA_DIR is the variable;
 * RECOMPLAUNCHER_DATA, which one launcher already sets, is accepted after it.
 *
 * A folder is used only when it is absolute, already exists and can be
 * written. With neither variable usable every caller keeps its usual places,
 * so a stale or mistyped value never costs a player their files. Nothing is
 * moved between the two. */

/* 1 when a file can be created in `folder`. Remembered per folder, so one run
 * does not change its mind half way. */
inline bool psx_host_data_dir_usable(const std::filesystem::path& folder) {
    static std::mutex mutex;
    static std::map<std::filesystem::path, bool> known;
    if (!folder.is_absolute()) return false;
    std::lock_guard<std::mutex> lock(mutex);
    const auto found = known.find(folder);
    if (found != known.end()) return found->second;
    bool& usable = known[folder];
    std::error_code error;
    if (!std::filesystem::is_directory(folder, error) || error) return false;
    const auto probe = folder / (".write-test-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
#if defined(_WIN32)
    std::FILE* file = _wfopen(probe.c_str(), L"wb");
#else
    std::FILE* file = std::fopen(probe.c_str(), "wb");
#endif
    if (!file) return false;
    std::fclose(file);
    std::filesystem::remove(probe, error);
    return usable = true;
}

/* The run's own data folder, or an empty path: keep the usual places. */
inline std::filesystem::path psx_host_data_dir() {
#if defined(_WIN32)
    const wchar_t* named[] = {_wgetenv(L"RECOMP_DATA_DIR"), _wgetenv(L"RECOMPLAUNCHER_DATA")};
#else
    const char* named[] = {std::getenv("RECOMP_DATA_DIR"), std::getenv("RECOMPLAUNCHER_DATA")};
#endif
    for (const auto* value : named) {
        if (!value || !*value) continue;
        const std::filesystem::path folder(value);
        if (psx_host_data_dir_usable(folder)) return folder;
    }
    return {};
}

/* Rebuildable files go in <data>/cache, apart from saves and settings. */
inline std::filesystem::path psx_host_cache_dir() {
    const auto data = psx_host_data_dir();
    return data.empty() ? data : data / "cache";
}
