// Visual Remix adapter (psx_remix.c) against a recording core defined here.
// Checks exactly what the adapter hands to a core and what it does around it:
// nothing at all while inactive, one 3D submission per picture, the
// read-only input, both output routes, GPU device loss and the netplay rule.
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

// ---- the recording core ---------------------------------------------------
enum class Output { None, InPlace, Own };
struct Spy {
    int creates = 0, destroys = 0, frames = 0, metas = 0, layer_calls = 0, sprite_calls = 0;
    int live = 0;                      // contexts created and not destroyed
    RrmxStatus create_status = RRMX_STATUS_OK;
    RrmxCreateDesc desc{};
    std::string engine, platform, game_id, display_name, package_root, entry_file;
    // What the last picture looked like to the core.
    std::vector<uint32_t> frame;
    const uint32_t* frame_ptr = nullptr;
    size_t stride = 0;
    int width = 0, height = 0;
    RrmxFrame3D meta{};
    std::vector<float> depth;          // the depths it lent with the last submission
    bool meta_null = false;
    bool meta_before_frame = false;    // the 3D submission came first, every frame
    int metas_at_frame = 0;
    // What the core answers.
    bool result = true;
    const char* backend = "spy";
    Output output = Output::InPlace;
    int scale = 2;
    std::vector<uint32_t> own;
    int own_w = 0, own_h = 0;
    // The last frame buffer was still intact when the context was destroyed.
    bool frame_alive_at_destroy = false;
} spy;

int g_netplay_active = 0;

}  // namespace

struct RrmxContext { int tag; };
static RrmxContext g_context{42};

extern "C" {
int psx_netplay_active(void) { return g_netplay_active; }

uint32_t rrmx_api_version(void) { return RECOMP_REMIX_API_VERSION; }
void rrmx_api_get_build_info(RrmxBuildInfo* out) {
    std::memset(out, 0, sizeof(*out));
    out->api_version = RECOMP_REMIX_API_VERSION;
    out->core_present = true;
    out->platform_supported = true;
    out->core_version = "spy";
    out->version_tag = "remix-spy";
    out->default_backend = "spy";
}
bool rrmx_api_core_present(void) { return true; }
bool rrmx_api_platform_supported(char*, size_t) { return true; }
RrmxStatus rrmx_api_create(const RrmxCreateDesc* desc, RrmxContext** out_ctx,
                           char* err_buf, size_t err_cap) {
    ++spy.creates;
    spy.desc = *desc;
    spy.engine = desc->engine ? desc->engine : "";
    spy.platform = desc->platform ? desc->platform : "";
    spy.game_id = desc->game_id ? desc->game_id : "";
    spy.display_name = desc->display_name ? desc->display_name : "";
    spy.package_root = desc->package_root ? desc->package_root : "";
    spy.entry_file = desc->entry_file ? desc->entry_file : "";
    *out_ctx = nullptr;
    if (spy.create_status != RRMX_STATUS_OK) {
        std::snprintf(err_buf, err_cap, "spy refused the package");
        return spy.create_status;
    }
    ++spy.live;
    *out_ctx = &g_context;
    return RRMX_STATUS_OK;
}
void rrmx_api_destroy(RrmxContext* ctx) {
    if (ctx != &g_context) return;
    ++spy.destroys;
    --spy.live;
    // The adapter must not have released the frame it lent to this context.
    spy.frame_alive_at_destroy = spy.frame_ptr && !spy.frame.empty() &&
        std::memcmp(spy.frame_ptr, spy.frame.data(),
                    spy.frame.size() * sizeof(uint32_t)) == 0;
}
void rrmx_api_submit_layers_2d(RrmxContext*, const RrmxLayer2D*, size_t) { ++spy.layer_calls; }
void rrmx_api_submit_sprites_2d(RrmxContext*, const RrmxSprite2D*, size_t) { ++spy.sprite_calls; }
void rrmx_api_submit_frame_3d(RrmxContext* ctx, const RrmxFrame3D* frame) {
    if (ctx != &g_context) return;
    ++spy.metas;
    spy.meta_null = frame == nullptr;
    if (!frame) return;
    spy.meta = *frame;
    spy.depth.clear();
    for (int y = 0; frame->depth_01 && y < frame->height; ++y) {
        const float* row = frame->depth_01 + size_t(y) * frame->depth_stride_floats;
        spy.depth.insert(spy.depth.end(), row, row + frame->width);
    }
}
bool rrmx_api_on_frame_argb(RrmxContext* ctx, uint32_t* pixels, size_t stride_pixels,
                            int width, int height) {
    if (ctx != &g_context) return false;
    spy.meta_before_frame = spy.metas == spy.metas_at_frame + 1;
    spy.metas_at_frame = spy.metas;
    ++spy.frames;
    spy.frame_ptr = pixels;
    spy.stride = stride_pixels;
    spy.width = width;
    spy.height = height;
    spy.frame.resize(size_t(width) * height);
    for (int y = 0; y < height; ++y)
        std::memcpy(&spy.frame[size_t(y) * width], pixels + size_t(y) * stride_pixels,
                    size_t(width) * sizeof(uint32_t));
    if (!spy.result) return false;
    if (spy.output == Output::InPlace) {
        for (int y = 0; y < height; ++y)
            for (int x = 0; x < width; ++x) pixels[size_t(y) * stride_pixels + x] ^= 0x00FFFFFFu;
        spy.frame.assign(pixels, pixels + size_t(width) * height);  // what it now holds
    } else if (spy.output == Output::Own) {
        spy.own_w = width * spy.scale;
        spy.own_h = height * spy.scale;
        spy.own.resize(size_t(spy.own_w) * spy.own_h);
        for (int y = 0; y < spy.own_h; ++y)
            for (int x = 0; x < spy.own_w; ++x)
                spy.own[size_t(y) * spy.own_w + x] =
                    pixels[size_t(y / spy.scale) * stride_pixels + x / spy.scale];
    }
    return true;
}
bool rrmx_api_get_output_frame_argb(const RrmxContext* ctx, const uint32_t** out_pixels,
                                    int* out_width, int* out_height, int* out_scale) {
    if (ctx != &g_context || spy.output != Output::Own || spy.own.empty()) return false;
    *out_pixels = spy.own.data();
    *out_width = spy.own_w;
    *out_height = spy.own_h;
    if (out_scale) *out_scale = spy.scale;
    return true;
}
bool rrmx_api_has_active_overrides(const RrmxContext*) { return true; }
const char* rrmx_api_active_backend_name(const RrmxContext*) { return spy.backend; }
const char* rrmx_api_status_message(RrmxStatus) { return "spy status"; }
}  // extern "C"

namespace {

std::vector<uint32_t> test_picture(int stride, int h) {
    std::vector<uint32_t> p(size_t(stride) * h);
    // Alpha varies on purpose: a window readback carries no usable alpha.
    for (size_t i = 0; i < p.size(); ++i)
        p[i] = uint32_t(i * 2654435761u) ^ uint32_t(i << 7);
    return p;
}

// Nothing was said about where this picture came from: flat and unmasked.
bool meta_is_flat(int w, int h) {
    if (spy.meta_null || spy.meta.width != w || spy.meta.height != h ||
        !spy.meta.depth_01 || spy.meta.depth_stride_floats != size_t(w) ||
        spy.depth.size() != size_t(w) * h)
        return false;
    for (float d : spy.depth)
        if (d != 0.0f) return false;
    return spy.meta.view_matrix_4x4 == nullptr && spy.meta.proj_matrix_4x4 == nullptr &&
           spy.meta.draws == nullptr && spy.meta.draw_count == 0 &&
           spy.meta.hud_mask_argb == nullptr;
}

}  // namespace

int main() {
    g_stderr_file = (std::filesystem::temp_directory_path() /
                     "psx_visual_remix_capture_stderr.txt").string();
    if (!std::freopen(g_stderr_file.c_str(), "w", stderr)) return 2;

    const int W = 320, H = 240, STRIDE = 336;   // rows carry 16 pixels of padding
    const std::vector<uint32_t> picture = test_picture(STRIDE, H);
    const std::vector<uint32_t> original = picture;
    int w = 9, h = 9;

    // ---- no package enabled: nothing is created, logged or allocated -------
    CHECK(!psx_remix_active());
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(w == 9 && h == 9);
    CHECK(psx_remix_window_buffer(W, H) == nullptr);
    psx_remix_begin_session(0);
    psx_remix_shutdown();
    CHECK(spy.creates == 0 && spy.destroys == 0 && spy.frames == 0 && spy.metas == 0);
    CHECK(stderr_text().empty());

    // ---- activation describes this engine and the package ------------------
    char error[128] = "x";
    CHECK(psx_remix_activate_package("SLUS-00001", "Example Game", "/packs/example", error,
                                     sizeof(error)) == RRMX_STATUS_OK);
    CHECK(error[0] == '\0');
    CHECK(psx_remix_active() && spy.creates == 1 && spy.live == 1);
    CHECK(spy.desc.api_version == RECOMP_REMIX_API_VERSION);
    CHECK(spy.desc.mode == RECOMP_REMIX_MODE_3D);
    CHECK(spy.desc.preferred_backend == RRMX_BACKEND_AUTO);
    CHECK(spy.engine == "psxrecomp" && spy.platform == "psx");
    CHECK(spy.game_id == "SLUS-00001" && spy.display_name == "Example Game");
    CHECK(spy.package_root == "/packs/example" && spy.entry_file == "remix.json");
    CHECK(stderr_text().empty());

    // ---- a picture: flat depth, read-only input, output changed in place ---
    spy.output = Output::InPlace;
    const uint32_t* out = psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h);
    CHECK(out != nullptr && w == W && h == H);
    CHECK(picture == original);                       // the input is never modified
    CHECK(spy.frames == 1 && spy.width == W && spy.height == H && spy.stride >= size_t(W));
    CHECK(spy.metas == 1 && spy.meta_before_frame);
    CHECK(meta_is_flat(W, H));
    CHECK(spy.layer_calls == 0 && spy.sprite_calls == 0);  // a 3D console lists no 2D scene
    bool same = out != nullptr;
    for (int y = 0; same && y < H; ++y)
        for (int x = 0; x < W; ++x) {
            // The core saw the opaque picture without the row padding, and
            // the caller gets what the core left in it.
            const uint32_t want = (original[size_t(y) * STRIDE + x] | 0xFF000000u) ^ 0x00FFFFFFu;
            if (out[size_t(y) * W + x] != want) { same = false; break; }
        }
    CHECK(same);

    // ---- the core's own, larger output ------------------------------------
    spy.output = Output::Own;
    out = psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h);
    CHECK(out == spy.own.data() && w == W * 2 && h == H * 2);
    CHECK(spy.frame[0] == (original[0] | 0xFF000000u));
    CHECK(spy.frame[size_t(H - 1) * W + (W - 1)] ==
          (original[size_t(H - 1) * STRIDE + (W - 1)] | 0xFF000000u));
    CHECK(picture == original);

    // ---- an OpenGL readback arrives bottom row first ----------------------
    out = psx_remix_process(picture.data(), STRIDE, W, H, 1, nullptr, &w, &h);
    CHECK(out != nullptr);
    CHECK(spy.frame[0] == (original[size_t(H - 1) * STRIDE] | 0xFF000000u));
    CHECK(spy.frame[size_t(H - 1) * W + 5] == (original[5] | 0xFF000000u));
    uint32_t* window = psx_remix_window_buffer(64, 48);
    CHECK(window != nullptr);
    if (window) {
        for (int i = 0; i < 64 * 48; ++i) window[i] = uint32_t(i);
        out = psx_remix_process(window, 64, 64, 48, 1, nullptr, &w, &h);
        CHECK(out != nullptr && w == 128 && h == 96);
        CHECK(spy.frame[0] == (uint32_t(47 * 64) | 0xFF000000u));
        CHECK(window[100] == 100u);                   // the scratch is an input too
    }

    // ---- another picture size gets its own description, nothing stale -----
    const std::vector<uint32_t> wide = test_picture(512, 240);
    const int metas_before = spy.metas;
    out = psx_remix_process(wide.data(), 512, 512, 240, 0, nullptr, &w, &h);
    CHECK(out != nullptr && w == 1024 && h == 480);
    CHECK(spy.metas == metas_before + 1 && spy.meta_before_frame);
    CHECK(meta_is_flat(512, 240));
    out = psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h);
    CHECK(out != nullptr && meta_is_flat(W, H) && spy.meta_before_frame);

    // ---- refused input never reaches the core -----------------------------
    const int frames_before = spy.frames;
    CHECK(psx_remix_process(nullptr, STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_process(picture.data(), STRIDE, 0, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_process(picture.data(), STRIDE, W, -1, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_process(picture.data(), W - 1, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, nullptr, &h) == nullptr);
    CHECK(psx_remix_process(picture.data(), STRIDE, RECOMP_REMIX_MAX_OUTPUT_DIM + 1, 1, 0, nullptr,
                            &w, &h) == nullptr);
    CHECK(psx_remix_window_buffer(0, 4) == nullptr);
    CHECK(spy.frames == frames_before);

    // ---- the core produced nothing this frame: play goes on, remix stays --
    spy.result = false;
    spy.backend = "spy";
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_active() && spy.destroys == 0);
    CHECK(stderr_text().empty());

    // ---- a session that turns into a match keeps the stock picture --------
    spy.result = true;
    g_netplay_active = 1;
    const int frames_offline = spy.frames, metas_offline = spy.metas;
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(spy.frames == frames_offline && spy.metas == metas_offline);
    g_netplay_active = 0;
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) != nullptr);

    // ---- GPU device loss: one line, context gone, play goes on ------------
    spy.result = false;
    spy.backend = "none";
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(!psx_remix_active());
    CHECK(spy.destroys == 1 && spy.live == 0);
    CHECK(stderr_text() ==
          "[psx_remix] Visual Remix disabled after GPU device loss. Running normally.\n");
    const int frames_lost = spy.frames;
    for (int i = 0; i < 3; ++i)
        CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(psx_remix_window_buffer(W, H) == nullptr);
    CHECK(spy.frames == frames_lost && spy.destroys == 1);
    CHECK(count_of(stderr_text(), "\n") == 1);
    CHECK(picture == original);
    psx_remix_shutdown();
    CHECK(spy.destroys == 1);                         // not destroyed twice

    // ---- shutdown destroys the context before releasing its frame ---------
    spy.result = true;
    spy.backend = "spy";
    spy.output = Output::InPlace;
    CHECK(psx_remix_activate_package("SLUS-00001", nullptr, "/packs/example", nullptr, 0) ==
          RRMX_STATUS_OK);
    CHECK(spy.display_name == "SLUS-00001");          // falls back to the game id
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) != nullptr);
    spy.frame_alive_at_destroy = false;
    psx_remix_shutdown();
    CHECK(spy.destroys == 2 && spy.live == 0 && spy.frame_alive_at_destroy);
    spy.frame_ptr = nullptr;
    CHECK(!psx_remix_active());

    // ---- activating again replaces the context; a new session drops it ----
    CHECK(psx_remix_activate_package("A", "A", "/packs/a", nullptr, 0) == RRMX_STATUS_OK);
    CHECK(psx_remix_activate_package("B", "B", "/packs/b", nullptr, 0) == RRMX_STATUS_OK);
    CHECK(spy.live == 1 && spy.destroys == 3 && spy.package_root == "/packs/b");
    psx_remix_begin_session(0);
    CHECK(!psx_remix_active() && spy.live == 0 && spy.destroys == 4);

    // ---- a package the core refuses: one line, fail closed ----------------
    const size_t lines = count_of(stderr_text(), "\n");
    spy.create_status = RRMX_STATUS_PACKAGE_INVALID;
    CHECK(psx_remix_activate_package("A", "A", "/packs/a", error, sizeof(error)) ==
          RRMX_STATUS_PACKAGE_INVALID);
    CHECK(std::string(error) == "spy refused the package");
    CHECK(!psx_remix_active());
    CHECK(count_of(stderr_text(), "\n") == lines + 1);
    CHECK(count_of(stderr_text(), "[psx_remix] package disabled: spy refused the package\n") == 1);
    spy.create_status = RRMX_STATUS_PLATFORM_UNSUPPORTED;
    CHECK(psx_remix_activate_package("A", "A", "/packs/a", error, sizeof(error)) ==
          RRMX_STATUS_PLATFORM_UNSUPPORTED);
    CHECK(count_of(stderr_text(), "[psx_remix] spy refused the package Running normally.\n") == 1);
    spy.create_status = RRMX_STATUS_OK;
    const int creates_before = spy.creates;
    CHECK(psx_remix_activate_package("A", "A", "", error, sizeof(error)) ==
          RRMX_STATUS_INVALID_ARGUMENT);
    CHECK(psx_remix_activate_package("A", "A", nullptr, error, sizeof(error)) ==
          RRMX_STATUS_INVALID_ARGUMENT);
    CHECK(spy.creates == creates_before && !psx_remix_active());

    // ---- netplay: a remix is never created for a match --------------------
    const size_t lines_offline = count_of(stderr_text(), "\n");
    psx_remix_begin_session(1);
    CHECK(psx_remix_activate_package("A", "A", "/packs/a", error, sizeof(error)) ==
          PSX_REMIX_REFUSED_NETPLAY);
    CHECK(spy.creates == creates_before && !psx_remix_active());
    CHECK(psx_remix_process(picture.data(), STRIDE, W, H, 0, nullptr, &w, &h) == nullptr);
    CHECK(count_of(stderr_text(), "\n") == lines_offline + 1);
    CHECK(count_of(stderr_text(),
                   "[psx_remix] Visual Remix is off in netplay. Running normally.\n") == 1);
    psx_remix_begin_session(0);                       // the next offline session works again
    CHECK(psx_remix_activate_package("A", "A", "/packs/a", nullptr, 0) == RRMX_STATUS_OK);
    CHECK(psx_remix_active());

    // ---- version text gains the tag only because this core has one --------
    char version[64] = "untouched";
    CHECK(std::string(psx_remix_format_build_version("1.2.3", version, sizeof(version))) ==
          "1.2.3+remix-spy");
    CHECK(std::string(psx_remix_format_build_version(nullptr, version, sizeof(version))) ==
          "dev+remix-spy");
    CHECK(psx_remix_format_build_version("1.2.3", nullptr, 0) == std::string("1.2.3"));

    psx_remix_shutdown();
    psx_remix_shutdown();
    CHECK(spy.live == 0);

    std::fflush(stderr);
    if (g_failures) {
        std::cout << g_failures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "visual_remix_capture: OK" << std::endl;
    return 0;
}
