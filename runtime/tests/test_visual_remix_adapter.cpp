// Visual Remix adapter (psx_remix.c) against a real recomp-remix-api
// implementation.
//   RRMX_TEST_CORE=0  public stub (what a default opted-in build links)
//   RRMX_TEST_CORE=1  public sample core
//   RRMX_TEST_CORE=2  a core supplied through RECOMP_REMIX_CORE_DIR
#include "psx_remix.h"

#include "recomp_remix_api.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

extern "C" int psx_netplay_active(void) { return 0; }

namespace {

int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ++g_failures;                                                        \
            std::cout << "FAIL " << __LINE__ << ": " #cond << std::endl;         \
        }                                                                        \
    } while (0)

std::string g_stderr_file;
std::string stderr_text() {
    std::fflush(stderr);
    std::ifstream in(g_stderr_file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
size_t count_of(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

const std::string kExamples = RRMX_TEST_EXAMPLES_DIR;
const std::string kSamplePack = kExamples + "/sample-remix-pack";
constexpr char kGameId[] = "example-game-us";

std::vector<uint32_t> test_picture(int w, int h) {
    std::vector<uint32_t> p(size_t(w) * h);
    for (size_t i = 0; i < p.size(); ++i)
        p[i] = 0xFF000000u | (uint32_t(i * 2654435761u) & 0x00FFFFFFu);
    return p;
}

}  // namespace

int main() {
    g_stderr_file = (std::filesystem::temp_directory_path() /
                     "psx_visual_remix_adapter_stderr_" RRMX_TEST_CORE_NAME ".txt").string();
    if (!std::freopen(g_stderr_file.c_str(), "w", stderr)) return 2;
    const int W = 320, H = 240;
    const std::vector<uint32_t> picture = test_picture(W, H);
    const std::vector<uint32_t> original = picture;
    int w = 9, h = 9;

    // Nothing enabled: one null check, no output, no log line.
    CHECK(!psx_remix_active());
    CHECK(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(w == 9 && h == 9);
    psx_remix_shutdown();  // harmless when idle
    CHECK(stderr_text().empty());

    char version[64] = "untouched";
    char error[256] = "";

#if RRMX_TEST_CORE == 0
    // No core: the caller's version string comes back as the same pointer.
    const char* base = "1.2.3";
    CHECK(psx_remix_format_build_version(base, version, sizeof(version)) == base);
    CHECK(psx_remix_format_build_version(nullptr, version, sizeof(version)) == nullptr);
    CHECK(std::string(version) == "untouched");

    // A player enabled a remix package on a build without a core: one plain
    // notice, then the game runs normally.
    CHECK(psx_remix_activate_package(kGameId, "Example Game", kSamplePack.c_str(),
                                     error, sizeof(error)) == RRMX_STATUS_CORE_ABSENT);
    CHECK(error[0] != '\0');
    CHECK(!psx_remix_active());
    CHECK(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_window_buffer(W, H) == nullptr);
    const std::string log = stderr_text();
    CHECK(count_of(log, "[psx_remix] ") == 1 && count_of(log, "\n") == 1);
    CHECK(count_of(log, "Running normally.") == 1);
#else
    RrmxBuildInfo info{};
    rrmx_api_get_build_info(&info);
    CHECK(info.core_present && info.version_tag && info.version_tag[0]);
    CHECK(std::string(psx_remix_format_build_version("1.2.3", version, sizeof(version))) ==
          std::string("1.2.3+") + info.version_tag);

    // Packages that must fail closed, each with exactly one log line.
    struct Bad {
        const char* game;
        std::string root;
    };
    const Bad bad[] = {
        {kGameId, kExamples + "/malformed-remix-pack/bad_json"},
        {kGameId, kExamples + "/malformed-remix-pack/bad_path"},
        {kGameId, kExamples + "/malformed-remix-pack/bad_version"},
        {kGameId, kExamples + "/no-such-pack"},
        {"another-game", kSamplePack},
    };
    size_t expected_lines = 0;
    for (const Bad& item : bad) {
        error[0] = '\0';
        const int status = psx_remix_activate_package(item.game, "Example Game",
                                                      item.root.c_str(), error, sizeof(error));
        CHECK(status != RRMX_STATUS_OK);
        CHECK(error[0] != '\0');
        CHECK(!psx_remix_active());
        CHECK(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr);
        ++expected_lines;
        CHECK(count_of(stderr_text(), "\n") == expected_lines);
    }
    CHECK(count_of(stderr_text(), "[psx_remix] ") == expected_lines);

    const int status = psx_remix_activate_package(kGameId, "Example Game", kSamplePack.c_str(),
                                                  error, sizeof(error));
#if RRMX_TEST_CORE == 2
    // A GPU core may find no usable device on a headless machine. That is a
    // plain notice, never a failure to run.
    if (status == RRMX_STATUS_PLATFORM_UNSUPPORTED) {
        CHECK(!psx_remix_active());
        CHECK(count_of(stderr_text(), "Running normally.") == 1);
        std::cout << "visual_remix_core: platform unsupported here, notice path checked"
                  << std::endl;
        std::fflush(stderr);
        return g_failures ? 1 : 0;
    }
#endif
    CHECK(status == RRMX_STATUS_OK);
    CHECK(psx_remix_active());
    if (psx_remix_active()) {
        const uint32_t* out = psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h);
        CHECK(out != nullptr);
        CHECK(w >= W && h >= H && w % W == 0 && h % H == 0 && w / W == h / H);
#if RRMX_TEST_CORE == 1
        CHECK(w == W * 2 && h == H * 2);  // the sample pack asks for hd_scale 2
#endif
        CHECK(picture == original);       // the input picture is read-only
        // Same input, same output: presentation is repeatable.
        std::vector<uint32_t> first;
        if (out) first.assign(out, out + size_t(w) * h);
        int w2 = 0, h2 = 0;
        const uint32_t* again = psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w2, &h2);
        CHECK(again && w2 == w && h2 == h &&
              std::memcmp(again, first.data(), first.size() * sizeof(uint32_t)) == 0);
        // Other picture sizes (widescreen, internal resolution, a window
        // readback) pass through too.
        const auto wide = test_picture(512, 240);
        CHECK(psx_remix_process(wide.data(), 512, 512, 240, 0, nullptr, &w2, &h2) != nullptr);
        CHECK(w2 >= 512 && h2 >= 240);
        uint32_t* window = psx_remix_window_buffer(640, 480);
        CHECK(window != nullptr);
        if (window) {
            std::memset(window, 0x40, size_t(640) * 480 * sizeof(uint32_t));
            CHECK(psx_remix_process(window, 640, 640, 480, 1, nullptr, &w2, &h2) != nullptr);
            CHECK(w2 >= 640 && h2 >= 480);
        }
        // Refused input never reaches the core.
        CHECK(psx_remix_process(nullptr, W, W, H, 0, nullptr, &w2, &h2) == nullptr);
        CHECK(psx_remix_process(picture.data(), W, 0, H, 0, nullptr, &w2, &h2) == nullptr);
        CHECK(psx_remix_process(picture.data(), W, W, H, 0, nullptr, nullptr, &h2) == nullptr);
    }
    // Activating again replaces the previous context; shutdown is repeatable.
    CHECK(psx_remix_activate_package(kGameId, "Example Game", kSamplePack.c_str(), nullptr, 0) ==
          RRMX_STATUS_OK);
    psx_remix_shutdown();
    psx_remix_shutdown();
    CHECK(!psx_remix_active());
    CHECK(psx_remix_process(picture.data(), W, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(count_of(stderr_text(), "\n") == expected_lines);
#endif

    std::fflush(stderr);
    if (g_failures) {
        std::cout << g_failures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "visual_remix_adapter (" RRMX_TEST_CORE_NAME "): OK" << std::endl;
    return 0;
}
