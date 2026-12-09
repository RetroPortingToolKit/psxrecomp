/* Where caches and playtest recordings go, with and without RecompLauncher. */
#include "psx_launcher_data.h"
#include "playtest_diagnostic_paths.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

#if defined(_WIN32)
static void set_data(const fs::path::value_type* value) {
    _wputenv_s(L"RECOMPLAUNCHER_DATA", value ? value : L"");
}
#define TEXT_(text) L##text
#else
static void set_data(const fs::path::value_type* value) {
    if (value) setenv("RECOMPLAUNCHER_DATA", value, 1);
    else unsetenv("RECOMPLAUNCHER_DATA");
}
#define TEXT_(text) text
#endif

static int failures = 0;

static void expect(int line, const fs::path& got, const fs::path& want) {
    if (got == want) return;
    std::fprintf(stderr, "line %d: got '%s', want '%s'\n", line,
                 psx_playtest_diagnostic_utf8(got).c_str(),
                 psx_playtest_diagnostic_utf8(want).c_str());
    ++failures;
}
#define EXPECT(got, want) expect(__LINE__, (got), (want))

int main() {
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path temp = fs::temp_directory_path() / ("psx-launcher-data-" + std::to_string(nonce));
    const fs::path data = temp / fs::u8path("Caf\xC3\xA9 data");
    const fs::path other = temp / "other";
    fs::create_directories(data);
    fs::create_directories(other);

    // Without the launcher nothing changes.
    for (const fs::path::value_type* value : {(const fs::path::value_type*)nullptr,
                                              TEXT_(""), TEXT_("recompdata")}) {
        set_data(value);
        EXPECT(psx_launcher_data_dir(), fs::path());
        EXPECT(psx_launcher_cache_dir(), fs::path());
        EXPECT(psx_playtest_diagnostic_directory(data), data / "saves" / "diagnostics");
    }

    // Under the launcher: caches in <data>/cache, recordings beside saves.
    set_data(data.c_str());
    EXPECT(psx_launcher_data_dir(), data);
    EXPECT(psx_launcher_cache_dir(), data / "cache");
    EXPECT(psx_playtest_diagnostic_directory(data), data / "diagnostics");
    EXPECT(psx_playtest_diagnostic_directory(other), other / "saves" / "diagnostics");
    EXPECT(psx_playtest_diagnostic_session_directory(data, "SLUS-00001", "session-1"),
           data / "diagnostics" / "session-1");
    EXPECT(psx_playtest_diagnostic_session_directory(other, "SLUS-00001", "session-1"),
           other / "saves" / "diagnostics" / "session-1");

    // The same folder written with a trailing separator is still that folder.
    const auto trailing = (data / "").native();
    set_data(trailing.c_str());
    EXPECT(psx_playtest_diagnostic_directory(data), data / "diagnostics");

    set_data(nullptr);
    std::error_code error;
    fs::remove_all(temp, error);
    if (failures) return 1;
    std::printf("PASS launcher data paths\n");
    return 0;
}
