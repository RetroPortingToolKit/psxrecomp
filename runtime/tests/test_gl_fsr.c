/* FSR 1 upscaling (gl_renderer_set_upscaler, [video] upscaler) on a real,
 * hidden OpenGL context. The 320x240 frame is presented into a 640x480
 * window, so the present upscales it 2x:
 *
 *  - off: neither EASU nor RCAS runs and the frame is the stock one
 *    (byte-identical after a round trip through FSR);
 *  - fsr1: one EASU present and one RCAS pass per frame; the hard polygon
 *    edge is reconstructed (intermediate shades) while flat regions stay
 *    exactly their colour; the sharpness changes the result;
 *  - a frame presented at or above the window size is not upscaled;
 *  - guest VRAM is the same whatever the mode. */
#define GL_PRESENT_TEST_HOOK(gen) fsr_capture_hook(gen)
static void fsr_capture_hook(int gen);
#define main scale_fixture_main
#include "test_gl_scale_invariance.c"
#undef main
/* RT replay links these residency callbacks even with no HD session. */
void gpu_hd_textures_begin_upload(int x,int y,int w,int h){(void)x;(void)y;(void)w;(void)h;}
void gpu_hd_textures_track_upload(int x,int y,int w,int h,const uint16_t* p){(void)x;(void)y;(void)w;(void)h;(void)p;}
void gpu_hd_textures_invalidate(int x,int y,int w,int h){(void)x;(void)y;(void)w;(void)h;}
void gpu_hd_textures_begin_copy(int sx,int sy,int x,int y,int w,int h){(void)sx;(void)sy;(void)x;(void)y;(void)w;(void)h;}
void gpu_hd_textures_end_copy(void){}
#ifndef PSX_NO_DEBUG_TOOLS
int present_image_ring_accepting(void){return 0;}
int present_image_ring_thumb_w(int w,int h){(void)w;(void)h;return 0;}
void present_image_ring_push(uint32_t f,const uint8_t* p,int w,int pitch,int flip){(void)f;(void)p;(void)w;(void)pitch;(void)flip;}
void present_image_ring_push_argb(uint32_t f,const uint32_t* p,int w,int h,int pitch){(void)f;(void)p;(void)w;(void)h;(void)pitch;}
#endif
void present_shot_done(int ok) { (void)ok; }
int host_osd_needs_present(void) { return 0; }
int psx_present_vsync_owns_cadence(void) { return 0; }
void latency_ring_mark(LatencyStage stage) { (void)stage; }
void psx_host_sleep_ms(unsigned ms) { SDL_Delay(ms); }
void psx_host_sleep_micros(unsigned us) { SDL_Delay((us + 999u) / 1000u); }
int present_shot_take(char* out,int n) { (void)out; (void)n; return 0; }
int host_osd_image(const uint32_t** p,int* w,int* h) { (void)p; (void)w; (void)h; return 0; }
int host_osd_volume_image(const uint32_t** p,int* w,int* h) { return host_osd_image(p,w,h); }
void host_osd_present_done(void) {}
int psx_rewind_overlay_image(const uint32_t** p,int* w,int* h) { return host_osd_image(p,w,h); }
float psx_rewind_slide(void) { return 0; }
int psx_savestate_menu_overlay_image(const uint32_t** p,int* w,int* h) { return host_osd_image(p,w,h); }

static uint8_t *s_cap; static int s_cap_w, s_cap_h, s_cap_n;
static void fsr_capture_hook(int gen) {
    (void)gen;
    SDL_GL_GetDrawableSize(s_win, &s_cap_w, &s_cap_h);
    free(s_cap);
    s_cap = (uint8_t *)malloc((size_t)s_cap_w * s_cap_h * 3);
    glReadBuffer(GL_BACK);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, s_cap_w, s_cap_h, GL_RGB, GL_UNSIGNED_BYTE, s_cap);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    s_cap_n++;
}

/* A white polygon with a shallow top edge (long stair steps) on a mid grey,
 * presented over (0,0,w,h) of VRAM. */
static uint8_t *frame(int mode, int sharpness, int w, int h, uint64_t *vram_hash) {
    gl_renderer_set_upscaler(mode, sharpness);
    glb_set_draw_area(0, 0, FRAME_W - 1, FRAME_H - 1); glb_set_draw_offset(0, 0);
    glb_set_mask_bits(0, 0); glb_set_semi_transparency(0, 0);
    glb_fill_rect(0, 0, FRAME_W, FRAME_H, 0x3def);
    glb_draw_flat_triangle(20, 150, 300, 110, 300, 200, 0x7fff);
    glb_draw_flat_triangle(20, 150, 300, 200, 20, 200, 0x7fff);
    gl_renderer_sync_cpu();
    check(gl_renderer_fbo_peek(0, 0, FRAME_W, FRAME_H, peek), "vram readback");
    *vram_hash = fnv(peek, FRAME_W * FRAME_H * 2, 0xcbf29ce484222325ull);
    const int n0 = s_cap_n;
    gl_renderer_present_vram(0, 0, w, h, 0, 0);
    check(s_cap_n == n0 + 1 && s_cap, "present captured");
    uint8_t *c = (uint8_t *)malloc((size_t)s_cap_w * s_cap_h * 3);
    memcpy(c, s_cap, (size_t)s_cap_w * s_cap_h * 3);
    return c;
}

static int mid_tones(const uint8_t *c) {
    int n = 0;
    for (int i = 0; i < s_cap_w * s_cap_h; i++) { int g = c[i * 3 + 1]; n += g > 140 && g < 231; }
    return n;
}

/* Pixels whose 9x9 neighbourhood in ref is flat must be identical in c. */
static int flat_changed(const uint8_t *ref, const uint8_t *c) {
    int bad = 0;
    for (int y = 4; y < s_cap_h - 4; y++)
        for (int x = 4; x < s_cap_w - 4; x++) {
            const uint8_t *r = ref + ((size_t)y * s_cap_w + x) * 3;
            int flat = 1;
            for (int dy = -4; dy <= 4 && flat; dy++)
                for (int dx = -4; dx <= 4; dx++)
                    if (memcmp(ref + ((size_t)(y + dy) * s_cap_w + x + dx) * 3, r, 3)) { flat = 0; break; }
            if (flat && memcmp(c + ((size_t)y * s_cap_w + x) * 3, r, 3)) bad++;
        }
    return bad;
}

int main(void) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) { fprintf(stderr, "SKIP no video\n"); return 77; }
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#if defined(__APPLE__)
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    SDL_Window *win = SDL_CreateWindow("FSR hidden test", 0, 0, 640, 480,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (!win) { fprintf(stderr, "SKIP no window\n"); return 77; }
    glb_init(vram); glb_set_scale(1); gl_renderer_set_swap_interval(0);
    if (!gl_renderer_init_context(win)) { fprintf(stderr, "SKIP no GL context\n"); return 77; }

    uint64_t h_off = 0, h_fsr = 0, h_s0 = 0, h_off2 = 0, h_big = 0;
    int sharp = 0; uint64_t easu = 0, rcas = 0;
    uint8_t *off = frame(GL_UPSCALER_OFF, 90, FRAME_W, FRAME_H, &h_off);
    gl_renderer_upscaler_stats(&sharp, &easu, &rcas);
    check(easu == 0 && rcas == 0 && !gl_renderer_upscaler_engaged(), "off runs neither EASU nor RCAS");

    uint8_t *fsr = frame(GL_UPSCALER_FSR1, 90, FRAME_W, FRAME_H, &h_fsr);
    gl_renderer_upscaler_stats(&sharp, &easu, &rcas);
    check(sharp == 90 && easu == 1 && rcas == 1, "fsr1: one EASU present and one RCAS pass");
    check(gl_renderer_upscaler_engaged() && gl_renderer_upscaler() == GL_UPSCALER_FSR1,
          "fsr1 engaged on a 2x upscale");
    const size_t bytes = (size_t)s_cap_w * s_cap_h * 3;
    const int m_off = mid_tones(off), m_fsr = mid_tones(fsr);
    const int flat = flat_changed(off, fsr);
    printf("drawable=%dx%d mid_tones off=%d fsr=%d flat_changed=%d\n",
           s_cap_w, s_cap_h, m_off, m_fsr, flat);
    check(memcmp(off, fsr, bytes) != 0, "fsr1 changes the frame");
    check(m_fsr > m_off + 40, "fsr1 reconstructs the polygon edge");
    check(flat == 0, "flat regions keep their exact colour");

    uint8_t *s0 = frame(GL_UPSCALER_FSR1, 0, FRAME_W, FRAME_H, &h_s0);
    check(memcmp(s0, fsr, bytes) != 0, "sharpness changes the result");

    /* Presented at the window's own size: nothing to upscale. */
    uint64_t easu0 = 0;
    gl_renderer_upscaler_stats(NULL, &easu0, NULL);
    uint8_t *big = frame(GL_UPSCALER_FSR1, 90, 640, 480, &h_big);
    gl_renderer_upscaler_stats(NULL, &easu, &rcas);
    check(easu == easu0 && !gl_renderer_upscaler_engaged(), "no EASU at 1:1");
    free(big);

    uint8_t *off2 = frame(GL_UPSCALER_OFF, 90, FRAME_W, FRAME_H, &h_off2);
    check(memcmp(off, off2, bytes) == 0, "off after fsr1 is byte-identical");
    check(h_off == h_fsr && h_off == h_s0 && h_off == h_off2 && h_off == h_big,
          "guest VRAM identical in every mode");
    free(off); free(fsr); free(s0); free(off2);
    check(glGetError() == GL_NO_ERROR, "GL errors");
    printf("checks=%d failures=%d\n", checks, failures);
    gl_renderer_shutdown(); SDL_DestroyWindow(win); SDL_Quit();
    return failures ? 1 : 0;
}
