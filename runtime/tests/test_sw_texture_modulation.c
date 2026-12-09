/* test_sw_texture_modulation.c -- texture colour modulation keeps the full
 * 8-bit vertex colour.
 *
 * The GPU multiplies each 5-bit texel channel by the 8-bit vertex colour and
 * divides by 0x80, saturating at 0x1F (psx-spx "GPU Render Texture/Color
 * Blending"; Mednafen gpu_common.h ModTexel + DitherLUT: (texel * colour) >> 4
 * then >> 3, clamped to 0x1F, without dithering). Truncating the colour to
 * 5 bits first darkens every colour that is not a multiple of 8: 0x7F gives
 * 29 instead of 30 for a full-intensity texel. Each draw below covers all 31
 * non-transparent texel values; flat rectangles, flat triangles, Gouraud
 * triangles and raw textures must all match the hardware formula exactly. */
#include <stdio.h>
#include <string.h>
#include "../src/gpu_sw_renderer.c"

int g_ws_bd_stretch_on, g_ws_bd_stretch_pct;
int psx_ws_prim_in_backdrop(void) { return 0; }
int gpu_ws_local_split_source_width(void) { return 0; }
int g_psx_vram_dirty_tracking;
void gpu_vram_dirty_mark_row_impl(uint32_t y) { (void)y; }
void gpu_vram_dirty_mark_rect(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
}
void gpu_vram_dirty_mark_all(void) {}

static uint16_t vram[1024 * 512];
static int failures;

/* 15-bit direct texture page at x=512. Texel u (1..31) has red = u,
 * green = 32 - u and blue = u, so each channel sweeps every level. */
#define TEXPAGE ((uint16_t)((2u << 7) | 8u))

static int tex_r(int u) { return u; }
static int tex_g(int u) { return 32 - u; }
static int tex_b(int u) { return u; }

static int hw_mod(int texel, int colour) {
    int v = (texel * colour) >> 7;
    return v > 31 ? 31 : v;
}

static void reset_vram(void) {
    memset(vram, 0, sizeof vram);
    for (int v = 0; v < 256; v++)
        for (int u = 1; u < 32; u++)
            vram[v * 1024 + 512 + u] =
                (uint16_t)(tex_r(u) | (tex_g(u) << 5) | (tex_b(u) << 10));
}

/* Row y, columns x0+1..x0+31 hold texels 1..31 modulated by (r, g, b). */
static void check_row(const char *what, int x0, int y, int r, int g, int b,
                      int raw) {
    for (int u = 1; u < 32; u++) {
        uint16_t got = vram[y * 1024 + x0 + u];
        int er = raw ? tex_r(u) : hw_mod(tex_r(u), r);
        int eg = raw ? tex_g(u) : hw_mod(tex_g(u), g);
        int eb = raw ? tex_b(u) : hw_mod(tex_b(u), b);
        uint16_t want = (uint16_t)(er | (eg << 5) | (eb << 10));
        if (got != want) {
            fprintf(stderr, "FAIL: %s colour %02x/%02x/%02x texel %d: "
                    "got %04x want %04x\n", what, r, g, b, u, got, want);
            failures++;
            return;
        }
    }
}

static void flat_rect(int r, int g, int b, int raw) {
    reset_vram();
    sw_set_color_modulation(r, g, b, raw);
    sw_draw_textured_rect(100, 100, 32, 1, 0, 0, 0, 0, TEXPAGE);
    check_row("textured rect", 100, 100, r, g, b, raw);
}

/* A wide triangle whose row y=110 maps u straight across 0..31. */
static void flat_triangle(int r, int g, int b) {
    reset_vram();
    sw_set_color_modulation(r, g, b, 0);
    sw_draw_textured_triangle(100, 100, 0, 0,
                              132, 100, 32, 0,
                              100, 140, 0, 40,
                              0, 0, TEXPAGE);
    /* Upper-left of the triangle: columns 101..120 on row 105 are inside. */
    for (int u = 1; u < 20; u++) {
        uint16_t got = vram[105 * 1024 + 100 + u];
        uint16_t want = (uint16_t)(hw_mod(tex_r(u), r) |
                                   (hw_mod(tex_g(u), g) << 5) |
                                   (hw_mod(tex_b(u), b) << 10));
        if (got != want) {
            fprintf(stderr, "FAIL: textured triangle colour %02x/%02x/%02x "
                    "texel %d: got %04x want %04x\n", r, g, b, u, got, want);
            failures++;
            return;
        }
    }
}

/* Same colour on every vertex: the interpolated colour is constant. */
static void gouraud_triangle(int r, int g, int b) {
    uint32_t c = (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16);
    reset_vram();
    sw_draw_shaded_textured_triangle(100, 100, 0, 0, c,
                                     132, 100, 32, 0, c,
                                     100, 140, 0, 40, c,
                                     0, 0, TEXPAGE, 0);
    for (int u = 1; u < 20; u++) {
        uint16_t got = vram[105 * 1024 + 100 + u];
        uint16_t want = (uint16_t)(hw_mod(tex_r(u), r) |
                                   (hw_mod(tex_g(u), g) << 5) |
                                   (hw_mod(tex_b(u), b) << 10));
        if (got != want) {
            fprintf(stderr, "FAIL: Gouraud textured triangle colour "
                    "%02x/%02x/%02x texel %d: got %04x want %04x\n",
                    r, g, b, u, got, want);
            failures++;
            return;
        }
    }
}

int main(void) {
    static const int colours[][3] = {
        {0x80, 0x80, 0x80},   /* neutral: texel unchanged */
        {0x7f, 0x59, 0xff},   /* not multiples of 8; 0xff saturates */
        {0x01, 0x07, 0x3f},
        {0xc3, 0x9a, 0x00},
    };
    sw_renderer_init(vram);
    sw_set_draw_area(0, 0, 1023, 511);
    sw_set_draw_offset(0, 0);
    for (size_t i = 0; i < sizeof colours / sizeof colours[0]; i++) {
        int r = colours[i][0], g = colours[i][1], b = colours[i][2];
        flat_rect(r, g, b, 0);
        flat_rect(r, g, b, 1);
        flat_triangle(r, g, b);
        gouraud_triangle(r, g, b);
    }
    if (failures) return 1;
    printf("sw texture modulation: ok\n");
    return 0;
}
