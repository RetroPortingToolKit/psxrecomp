// The remix beside the game (psx_remix.h): the core runs on a thread and each
// picture is shown one present later. A core that numbers what it is given
// checks that a picture stays with its own depth and HUD mask, that every one
// is shown once and in order, that the context has one user at a time, and
// when this way is taken and left.
#include "psx_remix.h"

#include "recomp_remix_api.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

namespace {

std::atomic<int> g_failures{0};
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ++g_failures;                                                        \
            std::cout << "FAIL " << __LINE__ << ": " #cond << std::endl;         \
        }                                                                        \
    } while (0)

constexpr int W = 320, H = 240, PLANE = 300;

int hud_x(int n) { return 8 + 16 * (n % 16); }
float floor_depth(int n) { return 1.0f - float(PLANE) / float(1000 + 40 * (n % 50)); }
uint32_t pixel(int n) { return 0xFF000000u | uint32_t(n); }

int g_netplay = 0;

struct Core {
    std::atomic<int> users{0};             // calls inside the context right now
    std::atomic<int> live{0}, destroys{0}, frames{0}, wrong{0};
    std::atomic<bool> lose{false};
    bool own = false;                      // answers in a buffer of its own
    float depth = 0;
    std::vector<uint32_t> mask, output;
    std::thread::id last;                  // unguarded on purpose: a race is an error
} core;

struct Use {
    Use() { if (core.users.fetch_add(1) != 0) ++core.wrong; core.last = std::this_thread::get_id(); }
    ~Use() { core.users.fetch_sub(1); }
};

}  // namespace

struct RrmxContext { int tag; };
static RrmxContext g_context{1};

extern "C" {
int psx_netplay_active(void) { return g_netplay; }
void rrmx_api_get_build_info(RrmxBuildInfo* out) { std::memset(out, 0, sizeof(*out)); }
RrmxStatus rrmx_api_create(const RrmxCreateDesc*, RrmxContext** out, char*, size_t) {
    ++core.live;
    *out = &g_context;
    return RRMX_STATUS_OK;
}
void rrmx_api_destroy(RrmxContext*) {
    Use use;
    --core.live;
    ++core.destroys;
}
void rrmx_api_submit_frame_3d(RrmxContext*, const RrmxFrame3D* f) {
    Use use;
    core.depth = f->depth_01[size_t(200) * f->width + 300];
    core.mask.clear();
    if (f->hud_mask_argb) core.mask.assign(f->hud_mask_argb, f->hud_mask_argb + W * 16);
}
bool rrmx_api_on_frame_argb(RrmxContext*, uint32_t* p, size_t, int w, int h) {
    Use use;
    ++core.frames;
    if (core.lose) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    const int n = int(p[0] & 0xFFFFFF);
    for (int i = 0; i < w * h; ++i)
        if (p[i] != pixel(n)) { ++core.wrong; break; }     // two pictures in one
    if (std::fabs(core.depth - floor_depth(n)) > 0.002f) ++core.wrong;
    for (int x = 0; x < W; ++x) {
        const bool hud = !core.mask.empty() && (core.mask[size_t(10) * W + x] >> 24) != 0;
        if (hud != (x >= hud_x(n) && x < hud_x(n) + 10)) { ++core.wrong; break; }
    }
    if (core.own) core.output.assign(p, p + w * h);
    return true;
}
bool rrmx_api_get_output_frame_argb(const RrmxContext*, const uint32_t** out, int* w, int* h, int*) {
    if (!core.own) return false;
    *out = core.output.data();
    *w = W;
    *h = H;
    return true;
}
const char* rrmx_api_active_backend_name(const RrmxContext*) { return core.lose ? "none" : "spy"; }
const char* rrmx_api_status_message(RrmxStatus) { return ""; }
}  // extern "C"

namespace {

// The game's picture n: a floor whose distance and a HUD whose place tell n.
void draw(int n) {
    PsxRemixTarget t{};
    t.area[2] = W - 1;
    t.area[3] = H - 1;
    t.wide_base = -1;
    psx_remix_depth_clear(0, 0, W, H, nullptr, 0);
    PsxRemixPrim p{};
    p.flags = PSX_REMIX_PRIM_LIST_BEGIN;
    p.rank = PSX_REMIX_NO_RANK;
    psx_remix_depth_prim(&p);
    p = {};
    p.rank = 10;
    p.h = PLANE;
    p.vertices = 4;
    for (int i = 0; i < 4; ++i) { p.z[i] = 1000 + 40 * (n % 50); p.corner[i] = i; }
    psx_remix_depth_prim(&p);
    const int ax[3] = {0, W, 0}, ay[3] = {120, 120, H}, bx[3] = {0, W, W}, by[3] = {H, 120, H};
    psx_remix_depth_vertices(0, 1, 2);
    psx_remix_depth_triangle(&t, ax, ay, nullptr, nullptr);
    psx_remix_depth_vertices(2, 1, 3);
    psx_remix_depth_triangle(&t, bx, by, nullptr, nullptr);
    p = {};
    p.rank = 30;
    psx_remix_depth_prim(&p);
    psx_remix_depth_rect(&t, hud_x(n), 8, 10, 8, nullptr);
    p = {};
    p.flags = PSX_REMIX_PRIM_LIST_END;
    p.rank = 31;
    psx_remix_depth_prim(&p);
}

struct Screen {
    std::vector<uint32_t> readback[2];     // what the GPU copies for each slot
    int entered = 0, left = 0;
    bool refuse = false;
    std::vector<int> shown;                // the number of each picture, by present
} screen;

int host_enter(void*) { ++screen.entered; return !screen.refuse; }
void host_leave(void*) { ++screen.left; }
int host_fetch(void*, int slot, uint32_t* to, int w, int h) {
    std::memcpy(to, screen.readback[slot].data(), size_t(w) * h * 4);
    return 1;
}
const PsxRemixHost g_host = {nullptr, host_enter, host_fetch, host_leave};

PsxRemixSource whole() {
    PsxRemixSource s{};
    s.w = s.native_w = s.out_w = W;
    s.h = s.out_h = H;
    return s;
}
int number(const uint32_t* out) { return out ? int(out[0] & 0xFFFFFF) : -1; }

// One present, as a renderer does it. Shows -1 when nothing was ready.
void present(int n) {
    int w = 0, h = 0;
    const PsxRemixSource s = whole();
    draw(n);
    if (psx_remix_beside_wanted() && psx_remix_beside_start(&g_host)) {
        const int slot = psx_remix_beside_begin(W, H, &s);
        CHECK(slot == 0 || slot == 1);
        if (slot < 0) return;
        screen.readback[slot].assign(size_t(W) * H, pixel(n));
        screen.shown.push_back(number(psx_remix_beside_take(&w, &h)));
        psx_remix_beside_submit();
        return;
    }
    uint32_t* frame = psx_remix_begin(W, H, &s);
    CHECK(frame != nullptr);
    if (!frame) return;
    for (int i = 0; i < W * H; ++i) frame[i] = pixel(n);
    screen.shown.push_back(number(psx_remix_process(frame, W, W, H, &s, &w, &h)));
}

void start() {
    CHECK(psx_remix_activate_package("G", "G", "/p", nullptr, 0) == RRMX_STATUS_OK);
    screen.shown.clear();
    screen.entered = screen.left = 0;
}
// Presents pictures from n on until the way changes. Returns the next number.
int until(bool beside, int n, double left_ms, int limit) {
    for (int i = 0; i < limit && (psx_remix_beside_on() != 0) != beside; ++i) {
        present(n++);
        psx_remix_note_pace(left_ms);
    }
    return n;
}

}  // namespace

int main() {
    // ---- a machine that keeps up never leaves the direct way ---------------
    start();
    for (int n = 0; n < 400; ++n) {
        present(n);
        psx_remix_note_pace(n % 3 ? 2.0 : -1.0);    // one of three is late
        CHECK(screen.shown.back() == n);
    }
    CHECK(!psx_remix_beside_on() && screen.entered == 0);
    psx_remix_shutdown();

    // ---- one that does not: every picture once, in order, one later --------
    for (const bool own : {false, true}) {
        core.own = own;
        start();
        const int first = until(true, 0, -2.0, 1000) - 1;    // the first one under way
        CHECK(psx_remix_beside_on() && first >= 100 && first <= 240);
        for (int n = 0; n < first; ++n) CHECK(screen.shown[size_t(n)] == n);
        CHECK(screen.shown[size_t(first)] == -1);   // the window keeps its picture once
        // Late or not, a remix that takes longer than what is left stays there.
        for (int n = first + 1; n < first + 1500; ++n) {
            present(n);
            CHECK(screen.shown.back() == n - 1);
            psx_remix_note_pace(n % 2 ? -1.0 : 0.5);
        }
        CHECK(screen.entered == 1 && screen.left == 0);
        psx_remix_shutdown();                       // with a picture under way
        CHECK(screen.left == 1 && core.live == 0 && !psx_remix_beside_on());
    }
    CHECK(core.wrong == 0);

    // ---- back when there is ample time, without losing a picture, once -----
    start();
    int n = until(true, 0, -2.0, 1000);
    for (int i = 0; i < 700; ++i) { present(n++); psx_remix_note_pace(1000.0); }
    CHECK(psx_remix_beside_on());                   // the picture moves: not yet
    CHECK(screen.shown.back() == n - 2);
    present(n);                                     // the game stands still
    for (int i = 0; i < 3; ++i) { present(n); CHECK(screen.shown.back() == n); }
    CHECK(!psx_remix_beside_on() && screen.left == 1);
    present(++n);
    CHECK(screen.shown.back() == n);
    int before = 0;                                 // numbers only rise, by one
    for (size_t i = 1; i < screen.shown.size(); ++i) {
        if (screen.shown[i] < 0) continue;
        CHECK(screen.shown[i] == before || screen.shown[i] == before + 1);
        before = screen.shown[i];
    }
    n = until(true, n + 1, -2.0, 1000);
    CHECK(psx_remix_beside_on() && screen.entered == 2);
    for (int i = 0; i < 1500; ++i) { present(n); psx_remix_note_pace(1000.0); }
    CHECK(psx_remix_beside_on() && screen.entered == 2);    // no going back and forth

    // ---- frames without a picture of ours say nothing ----------------------
    psx_remix_shutdown();
    start();
    for (int i = 0; i < 1000; ++i) psx_remix_note_pace(-5.0);
    CHECK(!psx_remix_beside_wanted());

    // ---- a loaded state is told once; the picture under way is dropped -----
    n = until(true, 0, -2.0, 1000);
    CHECK(!psx_remix_take_restart());
    psx_remix_restart();
    CHECK(psx_remix_take_restart() && !psx_remix_take_restart());
    psx_remix_beside_stop();
    CHECK(!psx_remix_beside_pending());
    present(700);                                   // begins anew: nothing older
    CHECK(screen.shown.back() == -1);
    present(701);
    CHECK(screen.shown.back() == 700);

    // ---- a session that turns into a match keeps the stock picture ---------
    const PsxRemixSource s = whole();
    g_netplay = 1;
    const int frames = (psx_remix_beside_stop(), core.frames.load());
    CHECK(!psx_remix_beside_start(&g_host) && psx_remix_begin(W, H, &s) == nullptr);
    g_netplay = 0;
    CHECK(psx_remix_beside_start(&g_host));
    g_netplay = 1;
    CHECK(psx_remix_beside_begin(W, H, &s) == -1);
    psx_remix_beside_stop();
    CHECK(core.frames == frames);
    g_netplay = 0;

    // ---- the GPU is lost under a picture: context gone, thread ended -------
    present(800);
    present(801);
    const int destroys = core.destroys;
    core.lose = true;
    present(802);                                   // 801 may have been done before
    if (psx_remix_active()) {
        int w, h;
        CHECK(psx_remix_beside_take(&w, &h) == nullptr);
    }
    CHECK(!psx_remix_active() && !psx_remix_beside_on() && core.live == 0);
    CHECK(core.destroys == destroys + 1);
    CHECK(!psx_remix_beside_start(&g_host));
    core.lose = false;
    psx_remix_shutdown();
    CHECK(core.destroys == destroys + 1);

    // ---- a driver whose second context cannot be used: the direct way ------
    start();
    screen.refuse = true;
    for (n = 0; n < 300; ++n) {
        present(n);
        CHECK(screen.shown.back() == n);
        psx_remix_note_pace(-2.0);
    }
    CHECK(!psx_remix_beside_on() && screen.entered >= 1);
    psx_remix_shutdown();

    CHECK(core.wrong == 0 && core.live == 0);
    if (g_failures) {
        std::cout << g_failures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "visual_remix_beside: OK" << std::endl;
    return 0;
}
