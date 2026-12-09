#pragma once

#include <cstdlib>
#include <filesystem>

/* RecompLauncher passes each game its own data folder as RECOMPLAUNCHER_DATA.
 * Returns it, or an empty path when the variable is unset, empty or not
 * absolute (callers then keep their usual places). */
inline std::filesystem::path psx_launcher_data_dir() {
#if defined(_WIN32)
    const wchar_t* data = _wgetenv(L"RECOMPLAUNCHER_DATA");
#else
    const char* data = std::getenv("RECOMPLAUNCHER_DATA");
#endif
    if (!data || !*data) return {};
    const std::filesystem::path root(data);
    return root.is_absolute() ? root : std::filesystem::path();
}

/* The launcher keeps caches in <data>/cache, which backups and cloud saves
 * leave out. Empty without the launcher. */
inline std::filesystem::path psx_launcher_cache_dir() {
    const auto data = psx_launcher_data_dir();
    return data.empty() ? data : data / "cache";
}
