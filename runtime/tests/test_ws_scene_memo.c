/* The remembered wide / 4:3 answer must be indistinguishable from deriving it
 * at every question: same answer, same scene history left behind. */
#include "../src/gpu.c"
#undef NDEBUG
#include <assert.h>

uint64_t s_frame_count;
static uint32_t guest_state, guest_split;
static int guest_world, guest_hold, guest_effect, fmv, calls;
uint32_t psx_host_read_word(uint32_t address) {
    return address == 0x80001000u ? guest_state : guest_split;
}
int mdec_recently_active(uint32_t frames) { (void)frames; return fmv; }
static int world_scene(void) { ++calls; return guest_world; }
static int retained_scene(void) { ++calls; return guest_hold; }
static int native_scene(void) { ++calls; return guest_effect; }

typedef struct {
    WsWorldScaleWitness scale; WsSceneLatch latch; WsSceneHold hold;
    uint32_t ovh, sust_ovh, w3d, sust_w3d, ovh_count, fmv_frame; int fmv;
} History;
static History history(void) {
    History h; memset(&h, 0, sizeof h);
    h.scale = ws_world_scale; h.latch = ws_scene_latch; h.hold = s_ws_scene_hold;
    h.ovh = ws_last_ovh_stamp; h.sust_ovh = ws_sust_ovh_stamp;
    h.w3d = ws_last_world3d_stamp; h.sust_w3d = ws_sust_world3d_stamp;
    h.ovh_count = ws_ovh_count; h.fmv_frame = s_ws_fmv_frame_cache; h.fmv = s_ws_fmv_cached;
    return h;
}
static void put_history(const History *h) {
    ws_world_scale = h->scale; ws_scene_latch = h->latch; s_ws_scene_hold = h->hold;
    ws_last_ovh_stamp = h->ovh; ws_sust_ovh_stamp = h->sust_ovh;
    ws_last_world3d_stamp = h->w3d; ws_sust_world3d_stamp = h->sust_w3d;
    ws_ovh_count = h->ovh_count; s_ws_fmv_frame_cache = h->fmv_frame; s_ws_fmv_cached = h->fmv;
}

static uint32_t seed = 0x2545F491u;
static uint32_t rnd(uint32_t n) {
    seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
    return seed % n;
}
static uint32_t stamp(void) { return (uint32_t)s_frame_count - rnd(12); }
static uint64_t asked, wide;
static void ask(void) {
    if (!ws_engaged()) { assert(gpu_ws_present_native_43() == 0); return; }
    const History before = history();
    const int expected = ws_scene_classify();
    const History after = history();
    put_history(&before);
    const int got = gpu_ws_present_native_43();
    const History now = history();
    assert(got == expected);
    assert(!memcmp(&now, &after, sizeof now));
    ++asked; wide += !got;
}
static void change_host(void) {
    uint32_t allowed[2] = {rnd(3), rnd(3)};
    static History kept;
    switch (rnd(27)) {
    case 0: case 1: ++s_frame_count; break;
    case 2: ws_last_tag_stamp = stamp(); break;
    case 3: ws_last_gte_stamp = stamp(); break;
    case 4: ws_sust_ovh_stamp = stamp(); break;
    case 5: ws_last_world3d_stamp = stamp(); break;
    case 6: ws_world_scale_note(&ws_world_scale, (uint32_t)s_frame_count, 600); break;
    case 7: ws_bdx.has_sust = (int)rnd(2); break;
    case 8: ws_bdx.sust_short = stamp(); break;
    case 9: ws_bdx.last_short = rnd(2) ? ws_bdx.sust_short : stamp(); break;
    case 10: ws_mode = 1 + (int)(rnd(4) != 0); break;
    case 11: display_area_x = rnd(2) * 320; break;
    case 12: display_area_y = rnd(2) * 240; break;
    case 13: display_depth = rnd(8) == 0; break;
    case 14: fmv = rnd(8) == 0; break;
    case 15: gpu_ws_set_gte_game_mode((int)rnd(2)); break;
    case 16: ws_full_2d = rnd(6) == 0; break;
    case 17: gpu_ws_set_gameplay_state_gate(rnd(2) ? 0x80001000u : 0, allowed, (int)rnd(3)); break;
    case 18: psx_mod_set_world_scene_predicate(rnd(3) ? world_scene : NULL); break;
    case 19: psx_mod_set_retained_scene_predicate(rnd(3) ? retained_scene : NULL); break;
    case 20: gpu_ws_set_native_scene_predicate(rnd(3) ? NULL : native_scene); break;
    case 21: ws_local_viewport_cfg = (int)rnd(2); ws_local_viewport_native = (int)rnd(2); break;
    case 22: split_recent_left_age = (uint8_t)rnd(16); split_recent_right_age = (uint8_t)rnd(12); break;
    case 23: if (!rnd(40)) ws_reset_scene_history(); break;
    case 24: kept = history(); break;
    case 25: put_history(&kept); break;   /* render-pass checkpoint restore */
    case 26:                              /* ...of one part of it */
        if (rnd(2)) ws_scene_latch.confirmed ^= 1;
        if (rnd(2)) s_ws_scene_hold.awaiting_flip ^= 1;
        if (rnd(2)) s_ws_fmv_cached ^= 1;
        if (rnd(2)) ws_world_scale.sustained_frame = stamp();
        break;
    }
}
static void change_guest(void) {
    guest_state = rnd(3); guest_split = rnd(2);
    guest_world = (int)rnd(2); guest_hold = (int)rnd(3); guest_effect = rnd(6) == 0;
}

int main(void) {
    /* 1. Any order of changes and questions, inside and outside a bracket. */
    s_frame_count = 5000; ws_mode = 2;
    for (int round = 0; round < 400000; ++round) {
        change_guest();
        const int bracket = (int)rnd(3) != 0;
        const int outer = bracket ? gpu_ws_guest_still_begin() : 0;
        for (uint32_t n = rnd(8); n--;) {
            if (rnd(3) == 0) change_host();
            const int nested = gpu_ws_guest_still_begin();
            ask();
            gpu_ws_guest_still_end(nested);
            ask();
        }
        if (bracket) { gpu_ws_guest_still_end(outer); assert(!ws_guest_still); }
    }
    assert(wide > asked / 20 && wide < asked - asked / 20);

    /* 2. A title's guest reads happen once per bracket... */
    ws_reset_scene_history();
    ws_mode = 2; ws_full_2d = fmv = 0; display_depth = 0; ws_local_viewport_cfg = 0;
    gpu_ws_set_gameplay_state_gate(0, NULL, 0);
    gpu_ws_set_native_scene_predicate(NULL);
    psx_mod_set_retained_scene_predicate(NULL);
    psx_mod_set_world_scene_predicate(world_scene);
    guest_world = 1; ++s_frame_count; calls = 0;
    int outer = gpu_ws_guest_still_begin();
    for (int i = 0; i < 1000; ++i) assert(!gpu_ws_present_native_43());
    gpu_ws_guest_still_end(outer);
    const int per_answer = calls;
    assert(per_answer >= 1 && per_answer <= 2);   /* mode, then the 2D veto */
    /* ...again in the next one, which may follow a guest write... */
    guest_world = 0;
    outer = gpu_ws_guest_still_begin();
    for (int i = 0; i < 1000; ++i) assert(gpu_ws_present_native_43());
    gpu_ws_guest_still_end(outer);
    assert(calls > per_answer && calls <= 2 * per_answer);
    /* ...and at every question while the guest can run. */
    guest_world = 1; assert(!gpu_ws_present_native_43());
    guest_world = 0; assert(gpu_ws_present_native_43());

    /* 3. Without a title reader nothing is derived twice, bracket or not. */
    psx_mod_set_world_scene_predicate(NULL);
    (void)gpu_ws_present_native_43();
    const uint64_t runs = gpu_ws_scene_classifications();
    for (int i = 0; i < 1000; ++i) (void)gpu_ws_present_native_43();
    assert(gpu_ws_scene_classifications() == runs);
    ++s_frame_count; (void)gpu_ws_present_native_43();
    assert(gpu_ws_scene_classifications() == runs + 1);
    printf("PASS %llu questions equal to a fresh answer (%llu wide), one guest read per bracket\n",
           (unsigned long long)asked, (unsigned long long)wide);
    return 0;
}
