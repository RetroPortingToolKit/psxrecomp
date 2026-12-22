#ifdef NDEBUG
#undef NDEBUG
#endif

/* Gouraud vertex colours reach the renderer with their 8 bits per channel.
 *
 * The GPU interpolates the 8-bit vertex colours of a Gouraud triangle or
 * shaded line, then dithers (when GP0(E1h) bit 9 is set) and truncates each
 * pixel to 5 bits per channel (psx-spx "GPU Rendering": colours are 24-bit
 * and the 24-to-15-bit step comes after shading). gpu.c used
 * to truncate each vertex colour to 5 bits before the renderer interface, so
 * a gradient between colours that are not multiples of 8 started from the
 * wrong values: a vertex green of 85 became 80.
 *
 * Drives the real path: GP0 G3 (0x30), G4 (0x38), shaded line (0x50) and
 * shaded polyline (0x58, also across a save state between its vertices)
 * packets through gpu.c into the software rasterizer, without dithering.
 * Every gradient below steps exactly one 8-bit unit per pixel, so the
 * hardware value of pixel n is (start + n) >> 3 per channel. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define GPU_EXEC_SW_GOURAUD
#include "../src/gpu.c"

#include "gpu_exec_stubs.inc"

int g_ws_bd_stretch_on, g_ws_bd_stretch_pct;
void gpu_vram_dirty_mark_rect(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
}

static uint16_t sw_vram[1024 * 512];
static int failures;

/* 0x00BBGGRR; channel n is START[n] + step. None is a multiple of 8. */
static const int START[3] = {3, 85, 100};
#define STEPS 128
static uint32_t colour(int step) {
    return (uint32_t)(START[0] + step) | ((uint32_t)(START[1] + step) << 8) |
           ((uint32_t)(START[2] + step) << 16);
}
static uint16_t hw_pixel(int step) {
    return (uint16_t)(((START[0] + step) >> 3) | (((START[1] + step) >> 3) << 5) |
                      (((START[2] + step) >> 3) << 10));
}
static uint32_t vertex(int x, int y) {
    return (uint16_t)x | ((uint32_t)(uint16_t)y << 16);
}
static void gp0(const uint32_t *words, int count) {
    for (int i = 0; i < count; i++) gpu_write_gp0(words[i]);
}
static void expect(const char *what, int x, int y, int step) {
    const uint16_t got = sw_vram[y * 1024 + x], want = hw_pixel(step);
    if (got != want && failures++ < 8)
        fprintf(stderr, "FAIL: %s pixel (%d,%d): got %04x want %04x\n",
                what, x, y, got, want);
}

int main(void) {
    gpu_init();
    sw_renderer_init(sw_vram);
    const uint32_t env[] = {
        0xE1000000u,                          /* draw mode, dithering off */
        0xE3000000u,                          /* draw area (0,0).. */
        0xE4000000u | (511u << 10) | 1023u,   /* ..(1023,511) */
        0xE5000000u,                          /* draw offset 0 */
    };
    gp0(env, 4);

    /* G4: top colour(0) at y 0, bottom colour(128) at y 128. */
    const uint32_t g4[8] = {
        0x38000000u | colour(0), vertex(0, 0),
        colour(0), vertex(16, 0),
        colour(STEPS), vertex(0, STEPS),
        colour(STEPS), vertex(16, STEPS),
    };
    gp0(g4, 8);
    for (int y = 0; y < STEPS; y++)
        for (int x = 2; x < 14; x++) expect("G4", x, y, y);

    /* G3: the same vertical gradient on its left edge. */
    const uint32_t g3[6] = {
        0x30000000u | colour(0), vertex(40, 0),
        colour(0), vertex(56, 0),
        colour(STEPS), vertex(40, STEPS),
    };
    gp0(g3, 6);
    for (int y = 0; y < STEPS - 16; y++) expect("G3", 41, y, y);

    /* Shaded line: colour(0) at x 0 to colour(128) at x 128. */
    const uint32_t line[4] = {
        0x50000000u | colour(0), vertex(0, 200),
        colour(STEPS), vertex(STEPS, 200),
    };
    gp0(line, 4);
    for (int x = 0; x <= STEPS; x++) expect("shaded line", x, 200, x);

    /* Shaded polyline: the same gradient, then back, in two segments. */
    static uint8_t state[4096];
    const uint32_t size = gpu_snapshot_bytes();
    assert(size <= sizeof(state));
    const uint32_t first[] = {
        0x58000000u | colour(0), vertex(0, 220), colour(STEPS), vertex(STEPS, 220),
        colour(0),
    };
    const uint32_t rest[] = { vertex(STEPS, 220 + STEPS), 0x55555555u };
    gp0(first, 5);
    gpu_snapshot_write(state);
    gp0(rest, 2);
    for (int x = 0; x < STEPS; x++) expect("polyline segment 1", x, 220, x);
    for (int y = 0; y <= STEPS; y++)
        expect("polyline segment 2", STEPS, 220 + y, STEPS - y);
    /* Restore between the third colour and its vertex, over other colours. */
    for (int y = 0; y <= STEPS; y++) sw_vram[(220 + y) * 1024 + STEPS] = 0;
    const uint32_t other[] = { 0x58000000u | 0x808080u, vertex(300, 300), 0x101010u };
    gp0(other, 3);
    assert(gpu_snapshot_read(state, size));
    gp0(rest, 2);
    for (int y = 1; y <= STEPS; y++)
        expect("restored polyline", STEPS, 220 + y, STEPS - y);

    if (failures) {
        fprintf(stderr, "%d pixels differ from the GPU\n", failures);
        return 1;
    }
    printf("gpu_gouraud_colour_exec_test: OK\n");
    return 0;
}
