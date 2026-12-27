#ifdef NDEBUG
#undef NDEBUG
#endif

/* A state load and the end of a mod's own render pass both put the GPU's
 * drawing settings back. The renderer keeps a copy of five of them, which it
 * only learns from GP0(E1h..E6h), so both paths must hand it all five: with a
 * stale one the frame after a load is drawn through the texture window, mask
 * bits or draw offset of the frame before it.
 *
 * Runs the real gpu.c against setters that remember what they were told. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/gpu.c"

#define gr_set_dither         stub_set_dither
#define gr_set_mask_bits      stub_set_mask_bits
#define gr_set_texture_window stub_set_texture_window
#define gr_set_draw_area      stub_set_draw_area
#define gr_set_draw_offset    stub_set_draw_offset
#include "gpu_exec_stubs.inc"
#undef gr_set_dither
#undef gr_set_mask_bits
#undef gr_set_texture_window
#undef gr_set_draw_area
#undef gr_set_draw_offset

typedef struct {
    int area[4], offset[2], mask[2], dither;
    uint32_t window;
} Settings;
static Settings renderer;

void gr_set_dither(int enabled) { renderer.dither = enabled; }
void gr_set_mask_bits(int set, int check) { renderer.mask[0] = set; renderer.mask[1] = check; }
void gr_set_texture_window(uint32_t value) { renderer.window = value; }
void gr_set_draw_area(int x1, int y1, int x2, int y2) {
    renderer.area[0] = x1; renderer.area[1] = y1;
    renderer.area[2] = x2; renderer.area[3] = y2;
}
void gr_set_draw_offset(int x, int y) { renderer.offset[0] = x; renderer.offset[1] = y; }

static void draw_settings(uint32_t mode, uint32_t window, uint32_t y, uint32_t mask) {
    gpu_write_gp0(0xE1000000u | mode);
    gpu_write_gp0(0xE2000000u | window);
    gpu_write_gp0(0xE3000000u | y << 10);
    gpu_write_gp0(0xE4000000u | 319u | (y + 239u) << 10);
    gpu_write_gp0(0xE5000000u | y << 11);
    gpu_write_gp0(0xE6000000u | mask);
}
static void second_buffer(void) { draw_settings(0x200, 0x0C318, 240, 3); }
static void first_buffer(void) { draw_settings(0, 0, 0, 0); }

static int failures;
static void expect(const char *what, const Settings *want) {
#define SAME(field) do { \
        if (memcmp(&renderer.field, &want->field, sizeof(want->field))) { \
            fprintf(stderr, "FAIL: %s: the renderer keeps another " #field "\n", what); \
            failures++; \
        } } while (0)
    SAME(area); SAME(offset); SAME(mask); SAME(dither); SAME(window);
#undef SAME
}

int main(void) {
    static uint8_t state[4096];
    const uint32_t size = gpu_snapshot_bytes();
    assert(size <= sizeof(state));

    second_buffer();
    const Settings second = renderer;
    assert(second.area[1] == 240 && second.offset[1] == 240 && second.mask[0] &&
           second.mask[1] && second.dither && second.window == 0x0C318);
    gpu_snapshot_write(state);
    first_buffer();
    assert(gpu_snapshot_read(state, size));
    expect("state load", &second);

    second_buffer();
    assert(gpu_pass_checkpoint_save());
    first_buffer();
    gpu_pass_checkpoint_restore();
    expect("render pass", &second);

    if (failures) return 1;
    printf("gpu_load_draw_settings_exec_test: OK\n");
    return 0;
}
