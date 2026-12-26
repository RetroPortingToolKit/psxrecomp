/* A session that boots into a save state can run for minutes without a DMA.
 * Autocapture must still see the game's interpreted code and ask for a compile;
 * before the game starts it must stay off. */
#include "code_provider.h"
#include "dirty_ram_interp.h"
#include "overlay_capture.h"

#include "psx_sdl.h"

#include <chrono>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

extern "C" {
uint32_t g_dirty_ram_exec_pc_bitmap[DIRTY_RAM_EXEC_BITMAP_WORDS]{};
uint32_t g_dirty_ram_dispatch_pc_bitmap[DIRTY_RAM_EXEC_BITMAP_WORDS]{};
uint32_t g_dirty_ram_dispatch_seg_bitmap[PSX_CODE_SEGMENT_COUNT]
                                        [DIRTY_RAM_EXEC_BITMAP_WORDS]{};
uint32_t g_dirty_ram_exec_page_bitmap[DIRTY_RAM_EXEC_PAGE_BITMAP_WORDS]{};
uint64_t g_dirty_ram_insns_run = 0;
uint64_t g_dirty_window_dispatches = 0;
uint64_t s_frame_count = 0;
uint32_t g_overlay_region_floor = 0x00010000u;
void overlay_autocapture_get_gates(int *capture_active, int *write_state,
                                   int *write_job_pending, unsigned *write_job_attempts, int *provider_pending, unsigned *provider_attempts);
}

namespace {

uint8_t g_ram[2u * 1024u * 1024u]{};
uint32_t g_dirty_pages[DIRTY_RAM_EXEC_PAGE_BITMAP_WORDS]{};
int g_provider_calls = 0;
int g_game_started = 0;

int provider_available() { return 1; }
int provider_request() { ++g_provider_calls; return 1; }
int provider_busy() { return 0; }

const CodeProvider kProvider = {
    "capture-no-dma-test", provider_available, provider_request,
    provider_busy, nullptr,
};

/* An interpreted dispatch at `phys`, as dirty_ram_dispatch_inner records it. */
void set_exec(uint32_t phys) {
    const uint32_t word = phys >> 2, page = phys >> 12;
    g_dirty_ram_exec_pc_bitmap[word >> 5] |= 1u << (word & 31u);
    g_dirty_ram_dispatch_pc_bitmap[word >> 5] |= 1u << (word & 31u);
    g_dirty_ram_dispatch_seg_bitmap[1][word >> 5] |= 1u << (word & 31u);
    g_dirty_ram_exec_page_bitmap[page >> 5] |= 1u << (page & 31u);
    g_dirty_pages[page >> 5] |= 1u << (page & 31u);
}

int capture_active() {
    int active = -1;
    overlay_autocapture_get_gates(&active, nullptr, nullptr, nullptr, nullptr, nullptr);
    return active;
}

int fail(const char *message, const std::filesystem::path &root) {
    std::fprintf(stderr, "FAIL: %s\n", message);
    overlay_capture_wait_pending();
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    SDL_Quit();
    return 1;
}

}  // namespace

extern "C" uint8_t *memory_get_ram_ptr(void) { return g_ram; }
extern "C" uint32_t dirty_ram_get_bitmap_word_count(void) {
    return DIRTY_RAM_EXEC_PAGE_BITMAP_WORDS;
}
extern "C" uint32_t dirty_ram_get_bitmap_word(uint32_t index) {
    return index < DIRTY_RAM_EXEC_PAGE_BITMAP_WORDS ? g_dirty_pages[index] : 0u;
}
extern "C" int fntrace_is_game_started(void) { return g_game_started; }
extern "C" void overlay_loader_check_cache(uint32_t, uint32_t,
                                             const uint8_t *) {}
extern "C" int overlay_loader_registered_count(void) { return 0; }
extern "C" const CodeProvider *code_provider_active(void) { return &kProvider; }
extern "C" uint32_t crc32_compute(const uint8_t *data, size_t size) {
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * 16777619u;
    return hash ? hash : 1u;
}

int main() {
    if (psx_sdl_init(0) != 0) {
        std::fprintf(stderr, "FAIL: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    const auto root = std::filesystem::temp_directory_path() /
        ("psxrecomp-capture-no-dma-" + std::to_string(
            static_cast<unsigned long long>(SDL_GetPerformanceCounter())));
    const auto capture = root / "overlay_captures.json";
    std::filesystem::create_directories(root);
    overlay_capture_set_path(capture.string().c_str());
    overlay_capture_set_enabled(1);
    overlay_autocapture_set_enabled(1);

    g_ram[0x10000] = 0x11;
    set_exec(0x10000u);
    g_dirty_window_dispatches = 128u;
    g_dirty_ram_insns_run = 100000u;
    s_frame_count = 120u;
    overlay_autocapture_tick();
    if (capture_active() != 0 || g_provider_calls != 0)
        return fail("capture started before the game", root);

    g_game_started = 1;   /* what loading a save state restores; no DMA follows */
    s_frame_count = 1000u;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (g_provider_calls == 0 && std::chrono::steady_clock::now() < deadline) {
        overlay_autocapture_tick();
        if (capture_active() != 1)
            return fail("capture stays off in a game that has read no disc", root);
        SDL_Delay(5);
    }
    if (g_provider_calls != 1) return fail("no compile was requested", root);
    std::ifstream input(capture, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (text.find("0x80010000") == std::string::npos)
        return fail("the interpreted code is not in the capture", root);

    input.close();
    overlay_capture_wait_pending();
    std::error_code ignored;
    std::filesystem::remove_all(root, ignored);
    SDL_Quit();
    std::puts("PASS: autocapture starts with the game, without a DMA");
    return 0;
}
