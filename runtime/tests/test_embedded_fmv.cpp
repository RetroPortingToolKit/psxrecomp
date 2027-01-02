/* Synthetic RGB555, real MDEC / pack decoder / texture adapter. Only the
 * disc position and GL cache boundary are supplied by this test. */
#include "cdrom.h"
#include "gpu_fmv_hd.h"
#include "gpu_gl_renderer.h"
#include "gpu_hd_textures.h"
#include "gpu_render.h"
#include "mdec.h"
#include "hashed_texture_pack.h"
#include "psx_sdl.h"
#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb_image.h"
#include "../src/png_write.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
static int start = 70, delivered = 100;
static uint64_t stream = 1;
static bool active;
static unsigned transitions;
static GrBackend backend = GR_BACKEND_OPENGL;
static void (*queued_upload)();
extern "C" {
uint64_t s_frame_count, psx_cycle_count;
int debug_server_fmv_quiet(void) { return 0; }
int cdrom_get_stream_start_lba(void) { return start; }
int cdrom_get_delivered_lba(void) { return delivered; }
uint64_t cdrom_get_stream_generation(void) { return stream; }
void gl_renderer_set_hd_texture_mode(int on) {
    if (active != (on != 0)) ++transitions;
    active = on != 0;
}
void gl_renderer_clear_hd_texture_cache(void) {}
void gl_renderer_invalidate_present(void) {}
GrBackend gr_backend(void) { return backend; }
void gl_renderer_render_thread_sync(const char *) {
    // A command submitted before MDEC may still be queued on the GL worker.
    if (queued_upload) {
        auto run = queued_upload;
        queued_upload = nullptr;
        run();
    }
}
int gl_renderer_hd_texture_cached(uint64_t, uint64_t, uint32_t *, uint32_t *) { return 0; }
}

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "Line %d: %s\n", __LINE__, #condition); return 1; \
} } while (0)

static std::array<uint16_t, 1024 * 512> vram;
static constexpr int x = 960, y = 256;
static constexpr unsigned page = 0x11f;

static bool draw(int offset, int expected, unsigned tp = page, unsigned mask = 0) {
    const int bounds[] = {offset, 0, offset + 15, 15};
    GpuHdTextureImage image{};
    int hit = gpu_hd_textures_acquire_gl_draw(tp, 0, 0, bounds, mask, 0, &image);
    bool ok = expected < 0 ? !hit : hit && image.rgba && image.rgba[0] == expected &&
        image.origin_u == offset && image.origin_v == 0 && image.source_width == 16 &&
        image.source_height == 16 && image.width == 2 && image.height == 2 && image.alpha_mode == 1;
    gpu_hd_textures_release_image(&image);
    return ok;
}

static void decode(unsigned depth = 3, unsigned sign = 0) {
    mdec_write(0x1f801824, 0xe0000000u);
    mdec_write(0x1f801820, (1u << 29) | (depth << 27) | (sign << 26) | 6);
    for (int i = 0; i < 6; ++i) mdec_dma_write_word(0xfe000000u);
}

static bool ready(int expected) {
    for (int i = 0; i < 1000; ++i) {
        FmvHdTile tile{0, expected, 16, 16, 0};
        FmvHdImage image{};
        if (gpu_fmv_hd_tile_image(&tile, &image)) return image.rgba[0] == 10 + expected;
        SDL_Delay(2);
    }
    return false;
}

static void upload(int offset, int height = 16, int row = 0) {
    gpu_hd_textures_begin_upload(x + offset, y + row, 16, height);
    gpu_hd_textures_track_upload(x + offset, y + row, 16, height, nullptr);
}

static void copy(int from, int to, bool corrupt = false) {
    gpu_hd_textures_begin_copy(x + from, y, x + to, y, 16, 16);
    for (int i = 0; i < 16; ++i)
        std::copy_n(&vram[(y + i) * 1024 + x + from], 16, &vram[(y + i) * 1024 + x + to]);
    if (corrupt) vram[(y + 15) * 1024 + x + to + 15] ^= 0x8000;
    gpu_hd_textures_end_copy();
}

int main() {
    const auto root = fs::temp_directory_path() / ("psx-embedded-fmv-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    CHECK(fs::create_directories(root / "clip/frames"));
    struct Cleanup {
        fs::path path;
        ~Cleanup() {
            gpu_hd_textures_set_vram(nullptr);
            gpu_hd_textures_shutdown();
            gpu_fmv_hd_shutdown();
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    } cleanup{root};
#ifdef _WIN32
    _putenv_s("PSX_FMV_HD_DIR", root.string().c_str());
#else
    setenv("PSX_FMV_HD_DIR", root.string().c_str(), 1);
#endif
    mdec_init();
    gpu_hd_textures_set_vram(vram.data());
    CHECK(!active && !gpu_hd_textures_active() && draw(0, -1));
    gpu_fmv_hd_shutdown();
    auto index = [&](FmvHdIndexHeader h, std::vector<uint8_t> signatures) {
        std::ofstream out(root / "clip/index.bin", std::ios::binary);
        out.write(reinterpret_cast<const char *>(&h), sizeof h);
        out.write(reinterpret_cast<const char *>(signatures.data()), signatures.size());
        const int32_t sectors[] = {100, 110};
        out.write(reinterpret_cast<const char *>(sectors), h.frames * sizeof(int32_t));
        return out.good();
    };
    FmvHdIndexHeader h{};
    std::memcpy(h.magic, "FMVHD003", 8);
    h.src_w = h.src_h = 16;
    h.disp_w = 320; h.disp_h = 240;
    h.frames = h.sub = 2;
    h.sig_w = h.sig_h = h.fps_den = 1;
    h.fps_num = 15;
    h.stream_lba_lo = 70; h.stream_lba_hi = 71;
    std::ofstream(root / "liste.txt") << "clip\n";
    CHECK(index(h, {128, 128}));
    for (int i = 0; i < 2; ++i) {
        uint8_t rgba[16]{};
        for (int j = 0; j < 4; ++j) {
            rgba[j * 4] = uint8_t(10 + i);
            rgba[j * 4 + 3] = 255;
        }
        FILE *file = std::fopen((root / (i ? "clip/frames/000002.png" :
                                          "clip/frames/000000.png")).string().c_str(), "wb");
        CHECK(file);
        int ok = png_write_rgba(file, rgba, 2, 2);
        std::fclose(file);
        CHECK(ok);
    }
    for (auto other : {GR_BACKEND_SOFTWARE, GR_BACKEND_VULKAN}) {
        backend = other;
        gpu_hd_textures_set_vram(vram.data());
        gpu_hd_textures_movie_tick();
        decode();
        CHECK(!active && !gpu_hd_textures_active() && transitions == 0);
    }
    backend = GR_BACKEND_OPENGL;
    gpu_hd_textures_set_vram(vram.data());
    gpu_hd_textures_movie_tick();
    CHECK(!active && !gpu_hd_textures_active() && ready(0) && ready(1));
    CHECK(draw(0, -1)); // Preload is not proof.
    delivered = 99;
    decode();
    CHECK(!active && !gpu_hd_textures_active() && transitions == 0);
    delivered = 100;
    std::array<uint8_t, 512> data{};
    FmvHdTile id{};
    CHECK(!gpu_fmv_hd_identify_tile(data.data(), 512, 70, 100, &id));
    decode();
    CHECK(active && gpu_hd_textures_active() && transitions == 1);
    for (unsigned i = 0; i < 128; ++i) {
        CHECK(mdec_dma_read_ready());
        const uint32_t word = mdec_dma_read_word();
        CHECK(word == 0x42104210u);
        std::memcpy(&data[4 * i], &word, 4);
    }
    CHECK(!mdec_dma_read_ready());
    CHECK(!gpu_fmv_hd_identify_tile(data.data(), 510, 70, 100, &id));
    CHECK(!gpu_fmv_hd_identify_tile(data.data(), 512, 72, 100, &id));
    CHECK(!gpu_fmv_hd_identify_tile(data.data(), 512, 70, 99, &id));
    CHECK(!gpu_fmv_hd_identify_tile(data.data(), 512, 70, 200, &id));
    CHECK(gpu_fmv_hd_identify_tile(data.data(), 512, 71, 109, &id) && id.source == 0);
    CHECK(gpu_fmv_hd_identify_tile(data.data(), 512, 71, 110, &id) && id.source == 1);

    vram.fill(0x4210);
    upload(0, 8);
    CHECK(draw(0, -1)); // Identical stale bottom half is insufficient.
    upload(0, 8, 8);
    CHECK(draw(0, 10) && draw(1, -1) && draw(0, -1, page & 31) && draw(0, -1, page, 1));
    delivered = 110;
    queued_upload = [] { upload(32); };
    decode();
    CHECK(!queued_upload && draw(32, -1));
    upload(16);
    CHECK(draw(0, 10) && draw(16, 11)); // Identical native poses, distinct frames.
    copy(16, 32, true);
    CHECK(draw(32, -1)); // Only STP differs.
    copy(16, 32);
    CHECK(draw(32, 11));
    gpu_hd_textures_invalidate(x + 31, y + 15, 1, 1);
    CHECK(draw(16, -1) && draw(32, 11));
    ++stream; start = 300;
    gpu_hd_textures_movie_tick();
    copy(32, 48);
    CHECK(draw(48, 11)); // Drawn, unchanged occupant survives a seek.
    gpu_hd_textures_begin_upload(x + 48, y, 1, 1);
    CHECK(draw(48, -1));
    gpu_hd_textures_movie_tick();
    CHECK(active && transitions == 1);
    gpu_hd_textures_movie_tick();
    CHECK(!active && !gpu_hd_textures_active() && transitions == 2);
    CHECK(draw(32, -1) && draw(0, -1));
    gpu_hd_textures_reset_tracking();
    CHECK(draw(32, -1) && draw(0, -1));
    start = 70;
    decode(3, 1);
    upload(0);
    CHECK(draw(0, -1));
    decode(2);
    CHECK(!active && transitions == 2);
    upload(0);
    CHECK(draw(0, -1));
    decode();
    vram[(y + 15) * 1024 + x + 15] ^= 0x8000;
    upload(0);
    CHECK(draw(0, -1));
    ++stream;
    gpu_hd_textures_movie_tick();
    vram.fill(0x4210);
    upload(0);
    CHECK(draw(0, -1));
    // A pending older decode must not reappear after its successor was
    // consumed, even when the guest macroblocks happen to be identical.
    delivered = 100;
    decode();
    delivered = 110;
    decode();
    upload(0);
    CHECK(draw(0, 11));
    upload(16);
    CHECK(draw(16, -1));
    // A full restage can reuse the CD generation. It must still release
    // movie-only authority and reject the prior occupant.
    gpu_hd_textures_reset_tracking();
    gpu_hd_textures_movie_tick();
    CHECK(!active && draw(0, -1));
    decode();
    start = 300;
    ++stream;
    decode(); // New stream, before vblank, identical decoded payload.
    upload(0);
    CHECK(draw(0, -1));
    gpu_hd_textures_movie_tick();
    CHECK(!active);
    start = 70;
    ++stream;
    gpu_hd_textures_movie_tick();
    // A menu can copy a still into the back buffer before the first frame.
    // Only its own upload hash and a matching stream allow a replacement.
    gpu_hd_textures_reset_tracking();
    vram.fill(0x1357);
    uint64_t hash = hashed_texture_hash_rect(vram.data(), vram.size(), x, y, 16, 16);
    char name[100];
    std::snprintf(name, sizeof name, "texupload-C16-%016llx-16x16-0-0-16x16.png",
                  static_cast<unsigned long long>(hash));
    CHECK(fs::create_directories(root / "pack/replacements"));
    auto file = std::fopen((root / "pack/replacements" / name).string().c_str(), "wb");
    CHECK(file);
    std::vector<uint8_t> still(32 * 32 * 4, 255);
    int ok = png_write_rgba(file, still.data(), 32, 32);
    std::fclose(file);
    CHECK(ok);
    char error[256]{};
    CHECK(gpu_hd_textures_configure((root / "pack").string().c_str(), 1, 0, error, sizeof error));
    auto portrait = [&](int offset) {
        int bounds[] = {offset, 0, offset + 15, 15};
        GpuHdTextureImage image{};
        bool hit = gpu_hd_textures_acquire_gl_draw(page, 0, 0, bounds, 0, 0, &image);
        bool correct = hit && image.width == 32 && image.origin_u == offset;
        gpu_hd_textures_release_image(&image);
        return correct;
    };
    upload(0);
    CHECK(!portrait(0)); // Ordinary pack lookup still rejects wrapping pages.
    start = 300;
    ++stream;
    gpu_hd_textures_movie_tick();
    copy(0, 16);
    CHECK(!portrait(16));
    start = 70;
    ++stream;
    gpu_hd_textures_movie_tick();
    for (int i = 0; i < 500 && !portrait(16); ++i) SDL_Delay(2);
    CHECK(portrait(16));
    // A persistent pack keeps its own authority after movie retirement.
    for (int i = 0; i < 16; ++i)
        std::fill_n(&vram[(y+i)*1024+x+32], 16, 0x4210);
    decode();
    upload(32);
    CHECK(draw(32, 11));
    start = 300;
    ++stream;
    gpu_hd_textures_movie_tick();
    gpu_hd_textures_movie_tick();
    CHECK(active && gpu_hd_textures_active() && draw(32, -1));
    start = 70;
    ++stream;
    gpu_hd_textures_movie_tick();
    gpu_hd_textures_toggle_preview();
    CHECK(!portrait(16));
    gpu_hd_textures_toggle_preview();
    gpu_hd_textures_invalidate(x, y, 1, 1);
    CHECK(!portrait(16));
    gpu_hd_textures_shutdown();
    gpu_hd_textures_set_vram(nullptr);
    gpu_fmv_hd_shutdown();

    CHECK(!active && !gpu_hd_textures_active());
    // A missing image stays native, even with a verified placement.
    CHECK(fs::remove(root / "clip/frames/000000.png"));
    delivered = 100;
    gpu_hd_textures_set_vram(vram.data());
    vram.fill(0x4210);
    decode();
    upload(0);
    CHECK(draw(0, -1));
    CHECK(ready(1) && draw(0, -1));
    gpu_hd_textures_set_vram(nullptr);
    gpu_fmv_hd_shutdown();

    // Overlapping pack entries must not be resolved by manifest order.
    std::ofstream(root / "liste.txt") << "clip\nclip\n";
    CHECK(gpu_fmv_hd_has_tiles());
    CHECK(!gpu_fmv_hd_identify_tile(data.data(), 512, 70, 100, &id));
    gpu_fmv_hd_shutdown();
    std::ofstream(root / "liste.txt") << "clip\n";
    h.frames = 1;
    h.sig_w = h.sig_h = 2;
    h.src_w = h.src_h = 32;
    CHECK(index(h, {0, 80, 160, 240}));
    CHECK(gpu_fmv_hd_has_tiles());
    std::array<uint16_t, 4 * 256> blocks{};
    for (int i = 0; i < 4; ++i) std::fill_n(&blocks[i * 256], 256, i * 10 * 0x421);
    auto layout = [&] {
        return gpu_fmv_hd_identify_tile(reinterpret_cast<const uint8_t *>(blocks.data()),
                                         sizeof blocks, 70, 100, &id);
    };
    CHECK(layout() && id.row_major);
    std::swap_ranges(blocks.begin() + 256, blocks.begin() + 512, blocks.begin() + 512);
    CHECK(layout() && !id.row_major);
    gpu_fmv_hd_shutdown();
    h.disp_w = h.src_w;
    h.disp_h = h.src_h;
    CHECK(index(h, {0, 80, 160, 240}));
    CHECK(!gpu_fmv_hd_has_tiles()); // Legacy scanout path owns full-display frames.
    return 0;
}
