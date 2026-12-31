/* gl_remix.inc -- Visual Remix on the composed game image (OpenGL).
 *
 * Included by gpu_gl_renderer.c only when PSX_ENABLE_VISUAL_REMIX is set
 * (docs/VISUAL_REMIX.md). It runs where the post-effect chains run, before
 * them: the game rect of the window is read back, handed to the adapter
 * (psx_remix.c), and the returned picture is drawn over the same rect. It
 * reads only the finished window image; guest VRAM, the renderer's surfaces
 * and readbacks are untouched. Every state it changes is put back. */
static GLuint s_remix_tex = 0, s_remix_fbo = 0, s_remix_pbo = 0;
static int    s_remix_tw = 0, s_remix_th = 0;

/* Objects died with the context. */
static void gl_remix_release(void) {
    s_remix_tex = s_remix_fbo = s_remix_pbo = 0;
    s_remix_tw = s_remix_th = 0;
}

/* The renderer state a draw is made with, for psx_remix_depth.c. */
static void gl_remix_target(PsxRemixTarget *t) {
    NativeWideSplit split;
    t->area[0] = s_area_x1; t->area[1] = s_area_y1;
    t->area[2] = s_area_x2; t->area[3] = s_area_y2;
    t->window[0] = s_tw_mask_x; t->window[1] = s_tw_mask_y;
    t->window[2] = s_tw_off_x;  t->window[3] = s_tw_off_y;
    t->semi = s_semi_en;
    /* Split-screen panes are not followed: their wide picture stays flat. */
    const int wide = g_wide_cur && g_wide_w > 0 && !wide_split_layout(&split);
    t->wide_base = wide ? g_wide_cur_base : -1;
    t->wide_w = g_wide_w;
    t->wide_dx = wide ? wide_dx() : 0;
}
static void gl_remix_triangle(int x0, int y0, int x1, int y1, int x2, int y2,
                              const PsxRemixTexture *tex) {
    const int x[3] = { x0, x1, x2 }, y[3] = { y0, y1, y2 };
    PsxRemixTarget t;
    gl_remix_target(&t);
    psx_remix_depth_triangle(&t, x, y, tex, NULL);
}
static void gl_remix_rect(int x, int y, int w, int h, const PsxRemixTexture *tex) {
    PsxRemixTarget t;
    gl_remix_target(&t);
    psx_remix_depth_rect(&t, x, y, w, h, tex);
}
static void gl_remix_line(int x0, int y0, int x1, int y1) {
    PsxRemixTarget t;
    gl_remix_target(&t);
    psx_remix_depth_line(&t, x0, y0, x1, y1);
}
static void gl_remix_projected(const PSXProjectedVertex v[3], const int x[3], const int y[3],
                               uint16_t page, uint16_t cx, uint16_t cy, int semi) {
    const float z[3] = { (float)v[0].z, (float)v[1].z, (float)v[2].z };
    PsxRemixTexture tex = { { 0 }, { 0 }, cx, cy, page };
    PsxRemixTarget t;
    for (int i = 0; i < 3; i++) { tex.u[i] = (int)v[i].u; tex.v[i] = (int)v[i].v; }
    gl_remix_target(&t);
    t.semi = semi >= 0;
    psx_remix_depth_triangle(&t, x, y, &tex, z);
}

/* dx, dy, w, h: the display rect the present showed in lx, ly, lw, lh. */
static void gl_remix_present(int path, int dx, int dy, int w, int h,
                             int lx, int ly, int lw, int lh) {
    const int full_x = lx, full_y = ly, full_w = lw, full_h = lh;
    if (!s_ctx || !post_clip_rect(&lx, &ly, &lw, &lh, 1)) return;
    uint32_t *window = psx_remix_window_buffer(lw, lh);
    if (!window) return;

    GLint pack_buffer = 0, pack_row = 0, pack_align = 4, read_buffer = 0;
    glGetIntegerv(0x88ED /* PIXEL_PACK_BUFFER_BINDING */, &pack_buffer);
    glGetIntegerv(PSXGL_PACK_ROW_LENGTH, &pack_row);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack_align);
    p_glBindBuffer(0x88EB /* PIXEL_PACK_BUFFER */, 0);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER, 0);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    glReadBuffer(s_pt_on ? PSXGL_COLOR_ATTACHMENT0 : GL_BACK);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    /* Bottom row first, B G R A bytes: ARGB8888 words on a little-endian host. */
    glReadPixels(lx, ly, lw, lh, GL_BGRA, GL_UNSIGNED_BYTE, window);
    glReadBuffer((GLenum)read_buffer);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH, pack_row);
    glPixelStorei(GL_PACK_ALIGNMENT, pack_align);
    p_glBindBuffer(0x88EB /* PIXEL_PACK_BUFFER */, (GLuint)pack_buffer);

    int ow = 0, oh = 0;
    const PsxRemixSource source = {
        .wide = path == GL_PRES_WIDE, .x = dx, .y = dy, .w = w, .h = h,
        .native_w = path == GL_PRES_WIDE ? w - 2 * g_wide_off : w,
        .out_x = full_x - lx, .out_y = (ly + lh) - (full_y + full_h),
        .out_w = full_w, .out_h = full_h };
    /* Movies and pictures the CPU composed, and in-between pictures, have no
     * single place in VRAM that describes them. */
    const int known = path == GL_PRES_VRAM || path == GL_PRES_WIDE;
    const uint32_t *out = psx_remix_process(window, (size_t)lw, lw, lh, 1,
                                            known ? &source : NULL, &ow, &oh);
    if (!out) return;                            /* the stock image stays */

    GLint unpack_buffer = 0, unpack_row = 0, unpack_align = 4, active = 0, binding = 0;
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean srgb = glIsEnabled(0x8DB9 /* GL_FRAMEBUFFER_SRGB */);
    glGetIntegerv(0x88EF /* PIXEL_UNPACK_BUFFER_BINDING */, &unpack_buffer);
    glGetIntegerv(PSXGL_UNPACK_ROW_LENGTH, &unpack_row);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack_align);
    glGetIntegerv(0x84E0 /* ACTIVE_TEXTURE */, &active);
    p_glActiveTexture(PSXGL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
    /* Through a buffer: the driver then reorders the texels on the GPU. From
     * client memory it does that on this thread, for several milliseconds. */
    if (!s_remix_pbo) p_glGenBuffers(1, &s_remix_pbo);
    p_glBindBuffer(PSXGL_PIXEL_UNPACK_BUFFER, s_remix_pbo);
    p_glBufferData(PSXGL_PIXEL_UNPACK_BUFFER, (ptrdiff_t)((size_t)ow * (size_t)oh * 4), out,
                   PSXGL_STREAM_DRAW);
    glPixelStorei(PSXGL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (!s_remix_tex) glGenTextures(1, &s_remix_tex);
    glBindTexture(GL_TEXTURE_2D, s_remix_tex);
    if (s_remix_tw != ow || s_remix_th != oh) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ow, oh, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        s_remix_tw = ow; s_remix_th = oh;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ow, oh, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    }
    glPixelStorei(PSXGL_UNPACK_ROW_LENGTH, unpack_row);
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack_align);
    p_glBindBuffer(PSXGL_PIXEL_UNPACK_BUFFER, (GLuint)unpack_buffer);

    if (!s_remix_fbo) p_glGenFramebuffers(1, &s_remix_fbo);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER, s_remix_fbo);
    p_glFramebufferTexture2D(PSXGL_READ_FRAMEBUFFER, PSXGL_COLOR_ATTACHMENT0,
                             GL_TEXTURE_2D, s_remix_tex, 0);
    if (p_glCheckFramebufferStatus(PSXGL_READ_FRAMEBUFFER) == PSXGL_FRAMEBUFFER_COMPLETE) {
        p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER, 0);
        glDisable(GL_SCISSOR_TEST);
        glDisable(0x8DB9);
        /* The picture's first row is its top one, the window's is its bottom
         * one: the destination rect is given top to bottom. */
        p_glBlitFramebuffer(0, 0, ow, oh, lx, ly + lh, lx + lw, ly, GL_COLOR_BUFFER_BIT,
                            (ow == lw && oh == lh) ? GL_NEAREST : GL_LINEAR);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        if (srgb) glEnable(0x8DB9);
    }
    /* A present draws to the window: both bindings go back to it. */
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER, 0);
    glBindTexture(GL_TEXTURE_2D, (GLuint)binding);
    p_glActiveTexture((GLenum)active);
}
