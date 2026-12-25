#define STB_IMAGE_IMPLEMENTATION
#include "../third_party/stb_image.h"
#include "../src/png_write.h"
#include "hashed_texture_pack.h"
#include "psx_path_utf8.h"
#include "texture_pack_preload.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>

namespace {
namespace fs = std::filesystem;
namespace tp = psx_texpreload;

void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

using Bytes = std::vector<uint8_t>;

void round_trip(uint32_t width, uint32_t height, const Bytes& rgba, bool compressible) {
    auto image = std::make_shared<tp::Image>();
    image->width = width;
    image->height = height;
    image->pixels = rgba;
    tp::Budget budget(rgba.size());
    check(image->pin(budget), "pin valid image");
#ifdef PSX_HD_TEXTURE_LZ4
    check(image->compressed == compressible, "select the smaller representation");
#else
    (void)compressible;
    check(!image->compressed, "raw-only build");
#endif
    check((image->pixels.capacity() < rgba.size()) == image->compressed, "release scratch capacity");
    HdTexturePixels view{};
    check(tp::Lease::acquire(image, view), "acquire stored pixels");
    check(view.width == width && view.height == height && view.stride == width * 4 &&
          !std::memcmp(view.rgba, rgba.data(), rgba.size()), "exact RGBA including hidden color");
    hd_texture_pixels_release(&view);
}

void bad_blocks() {
    auto image = std::make_shared<tp::Image>();
    HdTexturePixels view{};
    image->width = UINT32_MAX;
    image->height = UINT32_MAX;
    check(!tp::Lease::acquire(image, view), "overflowing stride");
    image->width = image->height = 16;
    image->pixels = {0xff};
    check(!tp::Lease::acquire(image, view), "truncated raw pixels");
    image->compressed = true;
    check(!tp::Lease::acquire(image, view), "malformed block");
    image->pixels = {0x10, 0x42};
    check(!tp::Lease::acquire(image, view), "valid block with short output");
    image->height = UINT32_MAX;
    check(!tp::Lease::acquire(image, view) && !view.rgba && !view.lease,
          "invalid sizes never publish partial pixels");
}

void write_png(const fs::path& path, const Bytes& pixels) {
#ifdef _WIN32
    FILE* file = _wfopen(path.c_str(), L"wb");
#else
    FILE* file = std::fopen(path.c_str(), "wb");
#endif
    check(file && png_write_rgba(file, pixels.data(), 67, 17), "write synthetic PNG");
    std::fclose(file);
}

void shared_cap(const Bytes& pattern, const Bytes& noise) {
    const auto root = fs::temp_directory_path() /
        ("texture-preload-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto dir = root / "replacements";
    check(fs::create_directories(dir), "create pack");
    write_png(dir / "texpage-P4-3631D2A04EC85311-9CBCDEA9305D7528-64x256-4-2-8x2-P0-15.png", pattern);
    write_png(dir / "texpage-P4-3631D2A04EC85312-9CBCDEA9305D7528-64x256-4-2-8x2-P0-15.png", pattern);
    for (unsigned i = 1; i <= 8; ++i)
        write_png(dir / (std::to_string(i) + "-1.png"), i == 8 ? noise : pattern);

    const auto path = psx_path::utf8(root);
    HashedTexturePack* hashed = nullptr;
    char error[512]{};
    check(hashed_texture_pack_create(path.c_str(), &hashed, error, sizeof(error)) == 1, error);
    HdTexturePreloadResult first{};
    // A publication error must not make the first pack's retained prefix
    // available to the second pack again.
    tp::fault_mode().store(3);
    const int result = hashed_texture_pack_preload(hashed, 2 * pattern.size(), 4, &first);
    tp::fault_mode().store(0);
    check(result == -1 && first.loaded == 1 && first.failed == 1 && first.bytes > 0,
          "report the published prefix on error");
    const size_t cap = 8 * first.bytes + noise.size();
#ifdef PSX_HD_TEXTURE_LZ4
    check(cap < pattern.size() * 9, "pack fits only when compressed");
#endif
    HashedTexturePixels a{}, b{};
    check(hashed_texture_pack_acquire_decoded(hashed, 1, &a) == HD_TEXTURE_LOOKUP_FOUND &&
          hashed_texture_pack_acquire_decoded(hashed, 1, &b) == HD_TEXTURE_LOOKUP_FOUND,
          "simultaneous views");
    for (size_t shortfall : {1u, 0u}) {
        HdTexturePack* numeric = nullptr;
        check(hd_texture_pack_create(psx_path::utf8(dir).c_str(), &numeric, error, sizeof(error)) == 1, error);
        HdTexturePreloadResult r{};
        const int status = hd_texture_pack_preload(numeric, cap - first.bytes - shortfall, 4, &r);
        check(first.bytes + r.bytes <= cap - shortfall && r.requested == 8 && !r.failed,
              "combined resident cap with four workers");
        if (shortfall) {
            check(status == 0 && r.over_budget && r.loaded + r.over_budget == 8,
                  "one byte short leaves work for on-demand decoding");
            check(hd_texture_pack_preload(numeric, cap - first.bytes, 4, &r) == 1,
                  "retry counts previously pinned allocations");
        } else {
            check(status == 1 && r.loaded == 8, "exact remaining budget");
        }
        check(first.bytes + r.bytes == cap, "both families exactly fill the cap");
        HdTexturePixels c{};
        check(hd_texture_pack_acquire_decoded(numeric, 1, 1, &c) == HD_TEXTURE_LOOKUP_FOUND,
              "acquire numeric image");
        hd_texture_pack_destroy(numeric);
        check(!std::memcmp(c.rgba, pattern.data(), pattern.size()), "numeric lease survives replacement");
        hd_texture_pixels_release(&c);
    }
    HdTexturePreloadResult retry{};
    check(hashed_texture_pack_preload(hashed, 2 * first.bytes, 4, &retry) == 1 &&
          retry.loaded == 2 && retry.bytes == 2 * first.bytes, "retry after publication error");
    std::shared_ptr<const tp::Image> source;
    check(tp::acquire_source(hashed, 2, source) == HD_TEXTURE_LOOKUP_FOUND &&
          source && source->pixels.capacity() == first.bytes, "retain a composition source");
    hashed_texture_pack_destroy(hashed);
    HashedTexturePixels part{};
    check(tp::Lease::acquire(std::move(source), part) &&
          !std::memcmp(part.rgba, pattern.data(), pattern.size()), "expand a retained source after reload");
    hashed_texture_pixels_release(&part);
    check(!std::memcmp(a.rgba, pattern.data(), pattern.size()), "first view survives pack destruction");
    hashed_texture_pixels_release(&a);
    check(!std::memcmp(b.rgba, pattern.data(), pattern.size()), "second view survives first release");
    hashed_texture_pixels_release(&b);
    fs::remove_all(root);
}
} // namespace

int main() {
    Bytes pattern(67 * 17 * 4), noise(pattern.size());
    std::mt19937 rng(42);
    for (size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<uint8_t>(i % 13);
        noise[i] = static_cast<uint8_t>(rng());
    }
    round_trip(1, 1, {17, 5, 9, 0}, false);
    round_trip(67, 17, Bytes(pattern.size(), 42), true);
    round_trip(67, 17, pattern, true);
    round_trip(67, 17, noise, false);
    bad_blocks();
    shared_cap(pattern, noise);
    return 0;
}
