/* Where caches and playtest recordings go, with and without an opt-in data folder. */
#include "host_data_dir.h"
#include "playtest_diagnostic_paths.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace fs = std::filesystem;

#if defined(_WIN32)
static void set_env(const wchar_t* name, const fs::path::value_type* value) {
    _wputenv_s(name, value ? value : L"");
}
#define TEXT_(text) L##text
#else
static void set_env(const char* name, const fs::path::value_type* value) {
    if (value) setenv(name, value, 1);
    else unsetenv(name);
}
#define TEXT_(text) text
#endif
/* The variable an existing launcher sets, and the neutral one that wins. */
static void set_data(const fs::path::value_type* value) { set_env(TEXT_("RECOMPLAUNCHER_DATA"), value); }
static void set_neutral(const fs::path::value_type* value) { set_env(TEXT_("RECOMP_DATA_DIR"), value); }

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
    const fs::path temp = fs::temp_directory_path() / ("psx-host-data-" + std::to_string(nonce));
    const fs::path data = temp / fs::u8path("Caf\xC3\xA9 data");
    const fs::path other = temp / "other";
    fs::create_directories(data);
    fs::create_directories(other);
    const fs::path missing = temp / "missing", file = temp / "file", blocked = temp / "blocked";
    std::ofstream(file) << "not a folder";
    fs::create_directories(blocked);
#if !defined(_WIN32)
    fs::permissions(blocked, fs::perms::owner_read | fs::perms::owner_exec);
#endif
    set_neutral(nullptr);

    // Without a usable folder nothing changes, whichever variable names it.
    for (int neutral = 0; neutral < 2; ++neutral)
    for (const fs::path::value_type* value : {(const fs::path::value_type*)nullptr,
                                              TEXT_(""), TEXT_("recompdata"),
                                              missing.c_str(), file.c_str()}) {
        set_data(neutral ? nullptr : value);
        set_neutral(neutral ? value : nullptr);
        EXPECT(psx_host_data_dir(), fs::path());
        EXPECT(psx_host_cache_dir(), fs::path());
        EXPECT(psx_playtest_diagnostic_directory(data, true), data / "saves" / "diagnostics");
        EXPECT(psx_playtest_diagnostic_directory(other, true), other / "saves" / "diagnostics");
        EXPECT(psx_playtest_diagnostic_directory(other, false), other / "saves" / "diagnostics");
    }

    set_neutral(nullptr);
    // A value that cannot be used never leaves anything behind.
    if (fs::exists(missing)) { std::fprintf(stderr, "missing folder was created\n"); ++failures; }
#if !defined(_WIN32)
    if (geteuid() != 0) {
        set_data(blocked.c_str());
        EXPECT(psx_host_data_dir(), fs::path());
    }
#endif

    // The neutral name wins, and an unusable one falls through.
    set_data(other.c_str());
    set_neutral(data.c_str());
    EXPECT(psx_host_data_dir(), data);
    set_neutral(missing.c_str());
    EXPECT(psx_host_data_dir(), other);
    set_neutral(nullptr);
    set_data(nullptr);
    set_neutral(data.c_str());
    EXPECT(psx_host_cache_dir(), data / "cache");
    set_neutral(nullptr);
    if (!fs::is_empty(data)) { std::fprintf(stderr, "write test left a file\n"); ++failures; }

    // With a usable folder: caches in <data>/cache. The runtime's own root
    // records to <data>/diagnostics, beside saves: the data folder on Linux,
    // the game's own folder (`other` here) on Windows.
    set_data(data.c_str());
    EXPECT(psx_host_data_dir(), data);
    EXPECT(psx_host_cache_dir(), data / "cache");
    EXPECT(psx_playtest_diagnostic_directory(data, true), data / "diagnostics");
    EXPECT(psx_playtest_diagnostic_directory(other, true), data / "diagnostics");
    EXPECT(psx_playtest_diagnostic_session_directory(other, "SLUS-00001", "session-1", true),
           data / "diagnostics" / "session-1");
    // A root a test or tool names keeps <root>/saves/diagnostics.
    EXPECT(psx_playtest_diagnostic_directory(data, false), data / "saves" / "diagnostics");
    EXPECT(psx_playtest_diagnostic_directory(other, false), other / "saves" / "diagnostics");
    EXPECT(psx_playtest_diagnostic_session_directory(other, "SLUS-00001", "session-2"),
           other / "saves" / "diagnostics" / "session-2");
#if defined(_WIN32)
    // Windows: the runtime's default root is the exe folder.
    const fs::path exe_folder = psx_playtest_diagnostic_application_directory();
    EXPECT(psx_playtest_diagnostic_directory(exe_folder, true), data / "diagnostics");
    EXPECT(psx_playtest_diagnostic_directory(exe_folder, false), exe_folder / "saves" / "diagnostics");
#endif

    set_data(nullptr);
    std::error_code error;
    fs::permissions(blocked, fs::perms::owner_all, error);
    fs::remove_all(temp, error);
    if (failures) return 1;
    std::printf("PASS host data folder\n");
    return 0;
}
