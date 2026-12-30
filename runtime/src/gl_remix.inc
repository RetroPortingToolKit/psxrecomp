/* gl_remix.inc -- Visual Remix on the composed game image (OpenGL).
 *
 * Included by gpu_gl_renderer.c only when PSX_ENABLE_VISUAL_REMIX is set
 * (docs/VISUAL_REMIX.md). It runs where the post-effect chains run, before
 * them: the game rect of the window is read back, handed to the adapter
 * (psx_remix.c), and the returned picture is drawn over the same rect. It
 * reads only the finished window image; guest VRAM, the renderer's surfaces
 * and readbacks are untouched. Every state it changes is put back. */
static GLuint s_remix_tex = 0, s_remix_fbo = 0;
static int    s_remix_tw = 0, s_remix_th = 0;

/* Objects died with the context. */
static void gl_remix_release(void) {
    s_remix_tex = s_remix_fbo = 0;
    s_remix_tw = s_remix_th = 0;
}

static void gl_remix_present(int lx, int ly, int lw, int lh) {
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
    const uint32_t *out = psx_remix_process(window, (size_t)lw, lw, lh, 1, &ow, &oh);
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
    p_glBindBuffer(PSXGL_PIXEL_UNPACK_BUFFER, 0);
    glPixelStorei(PSXGL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (!s_remix_tex) glGenTextures(1, &s_remix_tex);
    glBindTexture(GL_TEXTURE_2D, s_remix_tex);
    if (s_remix_tw != ow || s_remix_th != oh) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, ow, oh, 0, GL_BGRA, GL_UNSIGNED_BYTE, out);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        s_remix_tw = ow; s_remix_th = oh;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, ow, oh, GL_BGRA, GL_UNSIGNED_BYTE, out);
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
