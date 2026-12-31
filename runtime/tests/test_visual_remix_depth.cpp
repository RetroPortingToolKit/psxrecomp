// The depth and the HUD mask of a picture (psx_remix_depth.c), as a recording
// core receives them through the adapter. The draws below are what the
// renderer repeats into it while a package is active.
#include "psx_remix.h"
#include "psx_remix_worker.h"

#include "recomp_remix_api.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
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

struct Spy {
    std::vector<float> depth;
    std::vector<uint32_t> mask;     // empty when no mask was submitted
    int width = 0, height = 0;
} spy;

}  // namespace

struct RrmxContext { int tag; };
static RrmxContext g_context{1};

extern "C" {
int psx_netplay_active(void) { return 0; }
void rrmx_api_get_build_info(RrmxBuildInfo* out) { std::memset(out, 0, sizeof(*out)); }
RrmxStatus rrmx_api_create(const RrmxCreateDesc*, RrmxContext** out, char*, size_t) {
    *out = &g_context;
    return RRMX_STATUS_OK;
}
void rrmx_api_destroy(RrmxContext*) {}
void rrmx_api_submit_frame_3d(RrmxContext*, const RrmxFrame3D* f) {
    spy.width = f->width;
    spy.height = f->height;
    const size_t n = size_t(f->width) * f->height;
    spy.depth.assign(f->depth_01, f->depth_01 + n);
    spy.mask.clear();
    if (f->hud_mask_argb) spy.mask.assign(f->hud_mask_argb, f->hud_mask_argb + n);
}
bool rrmx_api_on_frame_argb(RrmxContext*, uint32_t*, size_t, int, int) { return true; }
bool rrmx_api_get_output_frame_argb(const RrmxContext*, const uint32_t**, int*, int*, int*) {
    return false;
}
const char* rrmx_api_active_backend_name(const RrmxContext*) { return "spy"; }
const char* rrmx_api_status_message(RrmxStatus) { return ""; }
}  // extern "C"

namespace {

constexpr int H = 300;              // the GTE projection plane
PsxRemixTarget g_target;

void target(int x, int y, int w, int h) {
    g_target = {};
    g_target.area[0] = x;
    g_target.area[1] = y;
    g_target.area[2] = x + w - 1;
    g_target.area[3] = y + h - 1;
    g_target.wide_base = -1;
}
void list(int flags, int rank = PSX_REMIX_NO_RANK) {
    PsxRemixPrim p{};
    p.flags = flags;
    p.rank = rank;
    psx_remix_depth_prim(&p);
}
void prim(int rank, int vertices, int z0 = 0, int z1 = 0, int z2 = 0, int z3 = 0, int flags = 0) {
    PsxRemixPrim p{};
    p.flags = flags;
    p.rank = rank;
    p.h = H;
    p.vertices = vertices;
    p.z[0] = z0; p.z[1] = z1; p.z[2] = z2; p.z[3] = z3;
    for (int i = 0; i < 4; ++i) p.corner[i] = i;
    psx_remix_depth_prim(&p);
}
// Two triangles, the way gpu.c splits a quad.
void quad(int x, int y, int w, int h, const PsxRemixTexture* tex = nullptr) {
    const int ax[3] = {x, x + w, x}, ay[3] = {y, y, y + h};
    const int bx[3] = {x, x + w, x + w}, by[3] = {y + h, y, y + h};
    psx_remix_depth_vertices(0, 1, 2);
    psx_remix_depth_triangle(&g_target, ax, ay, tex, nullptr);
    psx_remix_depth_vertices(2, 1, 3);
    psx_remix_depth_triangle(&g_target, bx, by, tex, nullptr);
}
void rect(int x, int y, int w, int h, const PsxRemixTexture* tex = nullptr) {
    psx_remix_depth_rect(&g_target, x, y, w, h, tex);
}
void flat_fill(int x, int y, int w, int h) { psx_remix_depth_clear(x, y, w, h, nullptr, 0); }

PsxRemixSource source(int x, int y, int w, int h, int out_w, int out_h) {
    PsxRemixSource s{};
    s.x = x; s.y = y; s.w = s.native_w = w; s.h = h;
    s.out_w = out_w;
    s.out_h = out_h;
    return s;
}
void present(const PsxRemixSource* s, int w, int h) {
    static std::vector<uint32_t> picture;
    picture.assign(size_t(w) * h, 0x123456u);
    int ow = 0, oh = 0;
    CHECK(psx_remix_process(picture.data(), size_t(w), w, h, s, &ow, &oh) != nullptr);
    CHECK(spy.width == w && spy.height == h);
}
float depth_at(int x, int y) { return spy.depth[size_t(y) * spy.width + x]; }
bool masked(int x, int y) {
    return !spy.mask.empty() && (spy.mask[size_t(y) * spy.width + x] >> 24) != 0;
}
bool near(float a, float b, float tolerance = 0.002f) { return std::fabs(a - b) <= tolerance; }
float expected(float z) { return 1.0f - float(H) / z; }
bool all_flat() {
    for (float d : spy.depth)
        if (d != 0.0f) return false;
    return spy.mask.empty();
}

// A backdrop, a floor of 3D polygons far to near, a sprite between them and a
// score drawn last, into the framebuffer at (0, y).
void scene(int y, int floor_z) {
    target(0, y, 320, 240);
    flat_fill(0, y, 320, 240);
    list(PSX_REMIX_PRIM_LIST_BEGIN);
    prim(0, 0);
    rect(0, y, 320, 120);
    // Ten strips: SZ falls by 100 per ordering table entry.
    for (int i = 0; i < 10; ++i) {
        const int z = floor_z - 100 * i;
        prim(10 + i, 4, z, z, z, z);
        quad(0, y + 120 + 12 * i, 320, 12);
        if (i == 4) {
            prim(14, 4);            // a billboard without a GTE origin
            quad(100, y + 100, 20, 60);
        }
    }
    prim(30, 0);
    rect(8, y + 8, 60, 10);
    list(PSX_REMIX_PRIM_LIST_END, 31);
}

// Random commands, uploads and pictures. threaded = false ends the worker first,
// and every call is then done at once. Returns a hash of all that was described.
uint64_t play(uint32_t seed, bool threaded) {
    CHECK(psx_remix_activate_package("G", "G", "/p", nullptr, 0) == RRMX_STATUS_OK);
    if (!threaded) psx_remix_worker_stop();
    uint32_t state = seed;
    const auto random = [&state](int n) {
        state = state * 1664525u + 1013904223u;
        return int((state >> 8) % uint32_t(n));
    };
    uint64_t hash = 1469598103934665603ull;
    std::vector<uint16_t> words(size_t(1024) * 512);
    for (int frame = 0; frame < 24; ++frame) {
        const int y = (frame & 1) * 256;
        target(0, y, 320, 240);
        if (frame % 6 > 2) { g_target.wide_base = 0; g_target.wide_w = 426; g_target.wide_dx = 53; }
        flat_fill(0, y, 320, 240);
        if (g_target.wide_base == 0) psx_remix_depth_wide_clear(0, y, 240, 0, 0);
        for (int i = 0; i < 4; ++i) {
            // Up to all of VRAM, more in total than the worker's ring holds.
            const bool all = frame % 8 == 0 && i == 0;
            const int w = all ? 1024 : 1 + random(256), h = all ? 512 : 1 + random(256);
            for (int k = 0; k < w * h; ++k) words[size_t(k)] = uint16_t(random(65536) & random(65536));
            psx_remix_depth_clear(all ? 0 : random(1024), all ? 0 : random(512), w, h, words.data(), 0);
            std::fill(words.begin(), words.end(), uint16_t(0xDEAD));   // ours again
        }
        list(PSX_REMIX_PRIM_LIST_BEGIN);
        for (int i = 0; i < 400; ++i) {
            const int z = 400 + random(4000);
            const bool gte = random(4) != 0;
            PsxRemixTexture tex{};
            for (int k = 0; k < 4; ++k) { tex.u[k] = random(256); tex.v[k] = random(256); }
            tex.clut_x = uint16_t(random(64) * 16);
            tex.clut_y = uint16_t(random(512));
            tex.page = uint16_t(random(32) | random(3) << 7);
            const PsxRemixTexture* t = random(3) ? &tex : nullptr;
            g_target.semi = random(4) == 0;
            prim(i / 4, 4, gte ? z : 0, gte ? z + random(100) : 0, gte ? z : 0, gte ? z : 0,
                 random(50) ? 0 : PSX_REMIX_PRIM_TAGGED);
            if (random(2)) quad(random(400) - 60, y + random(240), 1 + random(90), 1 + random(90), t);
            else rect(random(400) - 60, y + random(240), 1 + random(90), 1 + random(90), t);
            if (random(20) == 0) {
                prim(i / 4, 2, z, z);
                psx_remix_depth_line(&g_target, random(320), y + random(240), random(320), y + random(240));
            }
        }
        list(PSX_REMIX_PRIM_LIST_END, 101);
        if (random(3) == 0) psx_remix_depth_copy(random(300), y, 640, random(200), 200, 200);
        PsxRemixSource s = source(0, y, 320, 240, 800, 600);
        if (g_target.wide_base == 0) { s.wide = 1; s.w = 426; }
        present(&s, 800, 600);
        for (float d : spy.depth) {
            uint32_t bits;
            std::memcpy(&bits, &d, 4);
            hash = (hash ^ bits) * 1099511628211ull;
        }
        for (uint32_t m : spy.mask) hash = (hash ^ m) * 1099511628211ull;
    }
    // Ends with calls still waiting.
    for (int i = 0; i < 200; ++i) { prim(i, 4, 500, 500, 500, 500); rect(0, 0, 320, 240); }
    if (seed & 1) {   // begun, never shown
        const PsxRemixSource s = source(0, 0, 320, 240, 320, 240);
        CHECK(psx_remix_begin(320, 240, &s) != nullptr);
    }
    if (seed & 2) psx_remix_begin_session(0);
    psx_remix_shutdown();
    return hash;
}

}  // namespace

int main() {
    // ---- no package: nothing is followed ----------------------------------
    CHECK(!psx_remix_depth_on());
    CHECK(psx_remix_activate_package("G", "G", "/p", nullptr, 0) == RRMX_STATUS_OK);
    CHECK(psx_remix_depth_on());

    const PsxRemixSource front = source(0, 0, 320, 240, 320, 240);
    const PsxRemixSource back = source(0, 240, 320, 240, 320, 240);

    // ---- a picture nothing was drawn into, and one nobody can place --------
    present(&front, 320, 240);
    CHECK(all_flat());
    scene(0, 2000);
    present(nullptr, 320, 240);
    CHECK(all_flat());

    // ---- a 3D scene: GTE depth, backdrop, billboard, HUD -------------------
    scene(0, 2000);
    present(&front, 320, 240);
    CHECK(near(depth_at(200, 60), 1.0f));                      // the backdrop is far
    for (int i = 0; i < 10; ++i)
        CHECK(near(depth_at(300, 126 + 12 * i), expected(float(2000 - 100 * i))));
    CHECK(near(depth_at(110, 110), expected(1600)));           // its ordering table entry
    CHECK(near(depth_at(110, 165), expected(2000 - 300)));     // the floor right below it
    CHECK(masked(8, 8) && masked(67, 17));
    CHECK(!masked(7, 8) && !masked(68, 17) && !masked(8, 18) && !masked(110, 110));

    // ---- double buffering: each picture has its own depths -----------------
    scene(240, 4000);
    present(&front, 320, 240);                                 // the other one, still shown
    CHECK(near(depth_at(300, 126), expected(2000)));
    present(&back, 320, 240);
    CHECK(near(depth_at(300, 126), expected(4000)));
    CHECK(near(depth_at(200, 60), 1.0f) && masked(30, 12));

    // ---- a larger picture, one clipped by its window, and its orientation --
    const PsxRemixSource big = source(0, 0, 320, 240, 960, 720);
    present(&big, 960, 720);
    CHECK(near(depth_at(900, 378 + 36 * 9), expected(1100)));
    CHECK(masked(24, 24) && masked(203, 53) && !masked(23, 24) && !masked(204, 53));
    PsxRemixSource clipped = big;
    clipped.out_x = -30;
    clipped.out_y = -60;
    present(&clipped, 900, 600);
    CHECK(near(depth_at(870, 318), expected(2000)));
    CHECK(!masked(24, 24));                                    // it is above the window now

    // ---- perspective inside one polygon: 1 / SZ is linear on the screen ----
    target(0, 0, 320, 240);
    flat_fill(0, 0, 320, 240);
    prim(PSX_REMIX_NO_RANK, 4, 3000, 3000, 600, 600);
    quad(0, 0, 320, 240);
    present(&front, 320, 240);
    CHECK(near(depth_at(5, 0), expected(3000)));
    CHECK(near(depth_at(160, 120), 1.0f - 0.5f * (float(H) / 3000 + float(H) / 600)));
    CHECK(spy.mask.empty());

    // ---- the drawing area clips, a polygon nearer than H is at 0 -----------
    target(40, 40, 100, 100);
    prim(PSX_REMIX_NO_RANK, 4, 100, 100, 100, 100);
    quad(0, 0, 320, 240);
    present(&front, 320, 240);
    CHECK(depth_at(40, 40) == 0.0f && depth_at(139, 139) == 0.0f);
    CHECK(depth_at(39, 40) > 0.0f && depth_at(140, 139) > 0.0f);

    // ---- textures: transparent texels leave what is behind -----------------
    std::vector<uint16_t> texels(64 * 16, 0x1111), clut(16, 0);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 2; ++x) texels[size_t(y) * 64 + x] = 0;   // 8 of 4 bits
    clut[1] = 0x7FFF;
    psx_remix_depth_clear(640, 0, 64, 16, texels.data(), 0);
    psx_remix_depth_clear(640, 256, 16, 1, clut.data(), 0);
    PsxRemixTexture tex{};
    tex.u[0] = 0; tex.u[1] = 16;
    tex.v[0] = 0; tex.v[1] = 16;
    tex.clut_x = 640; tex.clut_y = 256; tex.page = 640 / 64;
    scene(0, 2000);
    prim(PSX_REMIX_NO_RANK, 0);
    rect(200, 200, 16, 16, &tex);
    present(&front, 320, 240);
    CHECK(!masked(207, 205) && masked(208, 205) && masked(215, 215) && !masked(216, 205));
    // The texture was copied: the copy has the same holes.
    psx_remix_depth_copy(640, 0, 704, 0, 64, 16);
    tex.page = 704 / 64;
    scene(0, 2000);
    prim(PSX_REMIX_NO_RANK, 0);
    rect(200, 200, 16, 16, &tex);
    present(&front, 320, 240);
    CHECK(!masked(207, 205) && masked(208, 205));

    // ---- a blended polygon keeps the depth behind it, a fade is no HUD -----
    scene(0, 2000);
    g_target.semi = 1;
    prim(PSX_REMIX_NO_RANK, 4, 500, 500, 500, 500);
    quad(200, 120, 100, 12);
    prim(PSX_REMIX_NO_RANK, 0);
    rect(0, 0, 320, 240);
    present(&front, 320, 240);
    CHECK(near(depth_at(250, 125), expected(2000)));
    CHECK(!masked(250, 125) && !masked(160, 200) && masked(10, 10));

    // ---- a sprite the title names is world as a polygon, HUD as a plain rect
    target(0, 0, 320, 240);
    flat_fill(0, 0, 320, 240);
    list(PSX_REMIX_PRIM_LIST_BEGIN);
    prim(1, 4, 900, 900, 900, 900);
    quad(0, 0, 320, 240);
    prim(5, 4, 0, 0, 0, 0, PSX_REMIX_PRIM_TAGGED);
    quad(10, 10, 20, 20);
    prim(5, 0, 0, 0, 0, 0, PSX_REMIX_PRIM_TAGGED);
    rect(50, 10, 20, 20);
    list(PSX_REMIX_PRIM_LIST_END, 6);
    present(&front, 320, 240);
    CHECK(!masked(15, 15) && near(depth_at(15, 15), expected(900)));
    CHECK(masked(55, 15));

    // With entries left empty in front, the nearest one in use counts, for a
    // polygon only where the title names its sprites.
    for (int names = 0; names < 2; ++names) {
        flat_fill(0, 0, 320, 240);
        list(PSX_REMIX_PRIM_LIST_BEGIN);
        prim(1, 4, 900, 900, 900, 900);
        quad(0, 0, 320, 240);
        prim(3, 4, 0, 0, 0, 0, names ? PSX_REMIX_PRIM_TAGGED : 0);
        quad(10, 10, 20, 20);
        prim(5, 4);
        quad(50, 10, 20, 20);
        prim(5, 0);
        rect(90, 10, 20, 20);
        list(PSX_REMIX_PRIM_LIST_END, 9);
        present(&front, 320, 240);
        CHECK(!masked(15, 15) && masked(55, 15) == (names == 1) && masked(95, 15));
    }

    // The packets of those functions, by RAM key: this frame and two more.
    CHECK(!psx_remix_depth_tagged(0x1000, 50) && !psx_remix_depth_tagged(0, 50));
    psx_remix_depth_tag(0, 50);
    psx_remix_depth_tag(0x1000, 50);
    CHECK(psx_remix_depth_tagged(0x1000, 50) && psx_remix_depth_tagged(0x1000, 52));
    CHECK(!psx_remix_depth_tagged(0x1000, 53) && !psx_remix_depth_tagged(0x1004, 50));
    CHECK(!psx_remix_depth_tagged(0, 50));
    for (uint32_t i = 0; i < 8; ++i) psx_remix_depth_tag(0x1000 + (i << 14), 60);   // one bucket
    for (uint32_t i = 0; i < 8; ++i) CHECK(psx_remix_depth_tagged(0x1000 + (i << 14), 61));

    // ---- cutouts, texel by texel, while the texture memory keeps changing --
    // A small picture drawn over a scene must show its depth exactly where its
    // texels are not 0, for both palette sizes and any palette.
    uint32_t random = 12345;
    const auto next = [&random] { return random = random * 1664525u + 1013904223u, random >> 8; };
    std::vector<uint16_t> words(1024 * 512);
    flat_fill(0, 0, 1024, 512);
    const auto upload = [&words](int x, int y, int w, int h, const std::vector<uint16_t>& data) {
        for (int j = 0; j < h; ++j)
            for (int i = 0; i < w; ++i) words[size_t(y + j) * 1024 + x + i] = data[size_t(j) * w + i];
        psx_remix_depth_clear(x, y, w, h, data.data(), 0);
    };
    for (int round = 0; round < 120; ++round) {
        const int bits = round >> 1 & 1, sparse = int(next() % 3);
        std::vector<uint16_t> clut(256), texels(64 * 32);
        for (auto& c : clut) c = uint16_t(sparse && next() % 4 == 0 ? 0 : (next() & 0x7fff) | 1);
        // One value all over, then many in the same place.
        const uint32_t used = next() & 0xffff;
        for (auto& t : texels) t = uint16_t(round % 4 == 0 ? used : next());
        upload(512, 480, 256, 1, clut);
        const int tx = 640 + (round & 2 ? int(next() % 40) : 0), ty = round & 2 ? int(next() % 200) : 0;
        if (round % 12 == 9 || round % 7 == 3) {
            upload(832, 300, 64, 32, texels);
            for (int j = 0; j < 32; ++j)
                for (int i = 0; i < 64; ++i)
                    words[size_t(ty + j) * 1024 + tx + i] = texels[size_t(j) * 64 + i];
            psx_remix_depth_copy(832, 300, tx, ty, 64, 32);
        } else {
            upload(tx, ty, 64, 32, texels);
        }
        flat_fill(0, 0, 320, 240);
        prim(PSX_REMIX_NO_RANK, 4, 2000, 2000, 2000, 2000);
        quad(0, 0, 320, 240);
        PsxRemixTexture t{};
        t.page = uint16_t(10 | bits << 7);
        t.clut_x = 512;
        t.clut_y = 480;
        const int per = bits ? 2 : 4, u = int(next() % 60), v = ty + int(next() % 8);
        t.u[0] = u; t.u[1] = u + 64; t.v[0] = v; t.v[1] = v + 16;
        prim(PSX_REMIX_NO_RANK, 4, 500, 500, 500, 500);
        rect(100, 60, 64, 16, &t);
        present(&front, 320, 240);
        int wrong = 0;
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 64; ++x) {
                const uint16_t word = words[size_t(v + y) * 1024 + 640 + (u + x) / per];
                const int index = bits ? word >> ((u + x) % 2 * 8) & 255 : word >> ((u + x) % 4 * 4) & 15;
                wrong += !near(depth_at(100 + x, 60 + y), expected(clut[size_t(index)] ? 500 : 2000));
            }
        CHECK(wrong == 0);
    }

    // ---- screens without 3D: a menu over the scene, an upload, a movie -----
    scene(0, 2000);
    prim(PSX_REMIX_NO_RANK, 0);
    rect(0, 0, 320, 240);
    present(&front, 320, 240);
    CHECK(all_flat());
    scene(0, 2000);
    const std::vector<uint16_t> image(320 * 240, 0x1234);
    psx_remix_depth_clear(0, 0, 320, 240, image.data(), 0);
    present(&front, 320, 240);
    CHECK(all_flat());

    // ---- a wide surface: margins the native picture does not have ----------
    target(0, 0, 320, 240);
    g_target.wide_base = 0;
    g_target.wide_w = 426;
    g_target.wide_dx = 53;
    flat_fill(0, 0, 320, 240);
    prim(PSX_REMIX_NO_RANK, 4, 900, 900, 900, 900);
    quad(-53, 0, 426, 240);
    prim(PSX_REMIX_NO_RANK, 4, 600, 600, 600, 600);
    quad(330, 100, 20, 20);                                    // only in the right margin
    PsxRemixSource wide = source(0, 0, 426, 240, 426, 240);
    wide.wide = 1;
    wide.native_w = 320;
    present(&wide, 426, 240);
    CHECK(near(depth_at(0, 5), expected(900)) && near(depth_at(425, 5), expected(900)));
    CHECK(near(depth_at(383, 100), expected(600)) && near(depth_at(382, 100), expected(900)));
    present(&front, 320, 240);                                 // shown without its margins
    CHECK(near(depth_at(0, 5), expected(900)));
    psx_remix_depth_wide_clear(0, 0, 240, 0, 53);
    present(&wide, 426, 240);
    CHECK(depth_at(52, 5) == 1.0f && near(depth_at(53, 5), expected(900)));

    // ---- shutdown lets go of everything, a new session starts empty --------
    psx_remix_shutdown();
    CHECK(!psx_remix_depth_on());
    CHECK(psx_remix_activate_package("G", "G", "/p", nullptr, 0) == RRMX_STATUS_OK);
    present(&front, 320, 240);
    CHECK(all_flat());
    psx_remix_shutdown();

    // ---- the worker thread changes nothing ---------------------------------
    for (uint32_t seed = 1; seed <= 3; ++seed) CHECK(play(seed, true) == play(seed, false));

    if (g_failures) {
        std::cout << g_failures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "visual_remix_depth: OK" << std::endl;
    return 0;
}
