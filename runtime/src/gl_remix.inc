/* gl_remix.inc -- Visual Remix on the composed game image (OpenGL).
 *
 * Included by gpu_gl_renderer.c only when PSX_ENABLE_VISUAL_REMIX is set
 * (docs/VISUAL_REMIX.md). It runs where the post-effect chains run, before
 * them: the game rect of the window is read back, handed to the adapter
 * (psx_remix.c), and the returned picture is drawn over the same rect. It
 * reads only the finished window image; guest VRAM, the renderer's surfaces
 * and readbacks are untouched. Every state it changes is put back. */
#ifdef __APPLE__
#include <OpenGL/OpenGL.h>
#endif
#define REMIX_PACK_BUFFER 0x88EB
#define REMIX_STREAM_READ 0x88E1
#define REMIX_READ_ONLY   0x88B8
static GLuint s_remix_tex = 0, s_remix_fbo = 0, s_remix_pbo = 0;
static int    s_remix_tw = 0, s_remix_th = 0;
static GLuint s_remix_in_tex = 0, s_remix_in_fbo = 0, s_remix_in_pbo[2] = { 0, 0 };
static int    s_remix_in_w = 0, s_remix_in_h = 0, s_remix_in_pw[2], s_remix_in_ph[2];

/* The core beside the game (psx_remix.h): its thread waits for the readbacks
 * in a context of its own that shares this one's buffers. */
typedef GLenum (APIENTRY *RemixClientWaitSync)(void *, GLbitfield, uint64_t);
static RemixClientWaitSync s_remix_wait;
static void *s_remix_fence[2];
#ifdef __APPLE__
static CGLContextObj s_remix_ctx;
#else
static SDL_GLContext s_remix_ctx;
#endif
typedef struct RemixRect { int x, y, w, h; } RemixRect;
static RemixRect s_remix_under_way;            /* where the picture under way belongs */
static RemixRect s_remix_last;                 /* what the window showed; w 0: blank */
static int s_remix_win_w, s_remix_win_h;
static int s_remix_no_ctx;                     /* the driver gave no second context */
static int s_remix_show_only;                  /* this present repeats the last one */

/* Objects died with the context. */
static void gl_remix_release(void) {
    s_remix_tex = s_remix_fbo = s_remix_pbo = 0;
    s_remix_tw = s_remix_th = 0;
    s_remix_in_tex = s_remix_in_fbo = s_remix_in_pbo[0] = s_remix_in_pbo[1] = 0;
    s_remix_in_w = s_remix_in_h = 0;
    memset(s_remix_in_pw, 0, sizeof s_remix_in_pw);
    s_remix_last.w = 0;
    s_remix_no_ctx = 0;
}

/* Before the context goes: the thread and what it shares. */
static void gl_remix_stop(void) {
    psx_remix_beside_stop();
    for (int i = 0; i < 2; i++)
        if (s_remix_fence[i]) { p_glDeleteSync(s_remix_fence[i]); s_remix_fence[i] = NULL; }
#ifdef __APPLE__
    if (s_remix_ctx) CGLDestroyContext(s_remix_ctx);
#else
    if (s_remix_ctx) SDL_GL_DeleteContext(s_remix_ctx);
#endif
    s_remix_ctx = NULL;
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

/* Start reading a rect of the window into a buffer, top row first and opaque.
 * The GPU turns it over into a surface without alpha, so the words arrive ready
 * for the adapter. */
static int gl_remix_grab(int slot, int x, int y, int w, int h) {
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean srgb = glIsEnabled(0x8DB9 /* GL_FRAMEBUFFER_SRGB */);
    GLint pack_buffer = 0, pack_row = 0, pack_align = 4, read_buffer = 0;
    if (!s_remix_in_fbo) p_glGenFramebuffers(1, &s_remix_in_fbo);
    const int resized = s_remix_in_w != w || s_remix_in_h != h;
    if (resized) {
        GLint binding = 0, unpack_buffer = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
        glGetIntegerv(0x88EF /* PIXEL_UNPACK_BUFFER_BINDING */, &unpack_buffer);
        p_glBindBuffer(PSXGL_PIXEL_UNPACK_BUFFER, 0);
        if (!s_remix_in_tex) glGenTextures(1, &s_remix_in_tex);
        glBindTexture(GL_TEXTURE_2D, s_remix_in_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
        glBindTexture(GL_TEXTURE_2D, (GLuint)binding);
        p_glBindBuffer(PSXGL_PIXEL_UNPACK_BUFFER, (GLuint)unpack_buffer);
        s_remix_in_w = w; s_remix_in_h = h;
    }
    p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER, s_remix_in_fbo);
    p_glFramebufferTexture2D(PSXGL_DRAW_FRAMEBUFFER, PSXGL_COLOR_ATTACHMENT0,
                             GL_TEXTURE_2D, s_remix_in_tex, 0);
    if (p_glCheckFramebufferStatus(PSXGL_DRAW_FRAMEBUFFER) != PSXGL_FRAMEBUFFER_COMPLETE) {
        p_glBindFramebuffer(PSXGL_FRAMEBUFFER, 0);
        return 0;
    }
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER, 0);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    glReadBuffer(s_pt_on ? PSXGL_COLOR_ATTACHMENT0 : GL_BACK);
    glDisable(GL_SCISSOR_TEST);
    glDisable(0x8DB9);
    p_glBlitFramebuffer(x, y + h, x + w, y, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (srgb) glEnable(0x8DB9);
    glReadBuffer((GLenum)read_buffer);

    glGetIntegerv(0x88ED /* PIXEL_PACK_BUFFER_BINDING */, &pack_buffer);
    glGetIntegerv(PSXGL_PACK_ROW_LENGTH, &pack_row);
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack_align);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER, s_remix_in_fbo);
    /* Through a buffer, as for the upload below: the GPU then puts the texels
     * in order. B G R A bytes are ARGB8888 words on a little-endian host. */
    if (!s_remix_in_pbo[slot]) p_glGenBuffers(1, &s_remix_in_pbo[slot]);
    p_glBindBuffer(REMIX_PACK_BUFFER, s_remix_in_pbo[slot]);
    if (s_remix_in_pw[slot] != w || s_remix_in_ph[slot] != h) {
        p_glBufferData(REMIX_PACK_BUFFER, (ptrdiff_t)((size_t)w * (size_t)h * 4), NULL,
                       REMIX_STREAM_READ);
        s_remix_in_pw[slot] = w; s_remix_in_ph[slot] = h;
    }
    glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH, pack_row);
    glPixelStorei(GL_PACK_ALIGNMENT, pack_align);
    p_glBindBuffer(REMIX_PACK_BUFFER, (GLuint)pack_buffer);
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER, 0);
    return 1;
}

/* Copy what a grab read, in the current context. Waits for the GPU. */
static int gl_remix_fetch(int slot, uint32_t *to, int w, int h) {
    GLint pack_buffer = 0;
    glGetIntegerv(0x88ED /* PIXEL_PACK_BUFFER_BINDING */, &pack_buffer);
    p_glBindBuffer(REMIX_PACK_BUFFER, s_remix_in_pbo[slot]);
    const void *texels = p_glMapBuffer(REMIX_PACK_BUFFER, REMIX_READ_ONLY);
    if (texels) {
        memcpy(to, texels, (size_t)w * (size_t)h * 4);
        p_glUnmapBuffer(REMIX_PACK_BUFFER);
    }
    p_glBindBuffer(REMIX_PACK_BUFFER, (GLuint)pack_buffer);
    return texels != NULL;
}

/* The core's picture into the texture. */
static void gl_remix_upload(const uint32_t *out, int ow, int oh) {
    GLint unpack_buffer = 0, unpack_row = 0, unpack_align = 4, active = 0, binding = 0;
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
    glBindTexture(GL_TEXTURE_2D, (GLuint)binding);
    p_glActiveTexture((GLenum)active);
}

/* The texture over a rect of the window. */
static void gl_remix_draw(RemixRect r) {
    const int ow = s_remix_tw, oh = s_remix_th;
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean srgb = glIsEnabled(0x8DB9 /* GL_FRAMEBUFFER_SRGB */);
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
        p_glBlitFramebuffer(0, 0, ow, oh, r.x, r.y + r.h, r.x + r.w, r.y, GL_COLOR_BUFFER_BIT,
                            (ow == r.w && oh == r.h) ? GL_NEAREST : GL_LINEAR);
        if (scissor) glEnable(GL_SCISSOR_TEST);
        if (srgb) glEnable(0x8DB9);
    }
    /* A present draws to the window: both bindings go back to it. */
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER, 0);
}

static void gl_remix_black(RemixRect r) {
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    GLint box[4];
    GLfloat color[4];
    glGetIntegerv(GL_SCISSOR_BOX, box);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, color);
    glEnable(GL_SCISSOR_TEST);
    glScissor(r.x, r.y, r.w, r.h);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(color[0], color[1], color[2], color[3]);
    glScissor(box[0], box[1], box[2], box[3]);
    if (!scissor) glDisable(GL_SCISSOR_TEST);
}

/* ---- beside the game ----------------------------------------------------- */

static int remix_host_enter(void *user) {
    (void)user;
#ifdef __APPLE__
    return CGLSetCurrentContext(s_remix_ctx) == kCGLNoError;
#else
    SDL_GL_MakeCurrent(s_win, s_remix_ctx);
    return SDL_GL_GetCurrentContext() == s_remix_ctx;
#endif
}
static void remix_host_leave(void *user) {
    (void)user;
#ifdef __APPLE__
    CGLSetCurrentContext(NULL);
#else
    SDL_GL_MakeCurrent(s_win, NULL);
#endif
}
static int remix_host_fetch(void *user, int slot, uint32_t *to, int w, int h) {
    (void)user;
    void *fence = s_remix_fence[slot];
    s_remix_fence[slot] = NULL;
    if (!fence) return 0;
    const GLenum got = s_remix_wait(fence, 0, 2000000000ull);
    p_glDeleteSync(fence);
    return (got == 0x911A /* ALREADY_SIGNALED */ || got == 0x911C /* CONDITION_SATISFIED */) &&
           gl_remix_fetch(slot, to, w, h);
}

/* Not with the engine's render or present thread, which own contexts already. */
static int gl_remix_beside(void) {
    if (s_remix_no_ctx || s_pt_on || gl_renderer_render_thread_active() ||
        !psx_remix_beside_wanted())
        return 0;
    if (psx_remix_beside_on()) return 1;
    if (!s_remix_wait)
        s_remix_wait = (RemixClientWaitSync)SDL_GL_GetProcAddress("glClientWaitSync");
    if (!s_remix_wait || !p_glFenceSync || !p_glDeleteSync) return 0;
#ifdef __APPLE__
    /* Without a window: SDL would attach the view, on the main thread. */
    CGLContextObj here = CGLGetCurrentContext();
    if (!s_remix_ctx && CGLCreateContext(CGLGetPixelFormat(here), here, &s_remix_ctx) != kCGLNoError)
        s_remix_ctx = NULL;
#else
    if (!s_remix_ctx) {
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1);
        s_remix_ctx = SDL_GL_CreateContext(s_win);
        SDL_GL_SetAttribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 0);
        SDL_GL_MakeCurrent(s_win, NULL);   /* creation made it current here */
        SDL_GL_MakeCurrent(s_win, s_ctx);
    }
#endif
    const PsxRemixHost host = { NULL, remix_host_enter, remix_host_fetch, remix_host_leave };
    s_remix_no_ctx = !s_remix_ctx;
    return s_remix_ctx && psx_remix_beside_start(&host);
}

static int gl_remix_show_pending(void) {
    int ow = 0, oh = 0;
    const uint32_t *out = psx_remix_beside_take(&ow, &oh);
    if (!out || !psx_remix_active()) return 0;
    gl_remix_upload(out, ow, oh);
    s_remix_last = s_remix_under_way;
    gl_remix_draw(s_remix_last);
    return 1;
}

static int gl_remix_unshown(void) {
    s_remix_show_only = psx_remix_beside_pending();
    return s_remix_show_only;
}

/* The picture before this one takes its place in the window; this one is on
 * its way to the core. */
static void gl_remix_present_beside(RemixRect r, const PsxRemixSource *source) {
    if (s_remix_show_only) {                     /* nothing new for the core */
        (void)gl_remix_show_pending();
        return;
    }
    const int slot = psx_remix_beside_begin(r.w, r.h, source);
    if (slot < 0 || !gl_remix_grab(slot, r.x, r.y, r.w, r.h)) {
        psx_remix_beside_stop();
        return;
    }
    if (s_remix_fence[slot]) p_glDeleteSync(s_remix_fence[slot]);
    s_remix_fence[slot] = p_glFenceSync(0x9117 /* SYNC_GPU_COMMANDS_COMPLETE */, 0);
    glFlush();
    if (psx_remix_beside_pending()) {
        int ow = 0, oh = 0;
        const uint32_t *out = psx_remix_beside_take(&ow, &oh);
        if (!psx_remix_active()) return;         /* the GPU was lost */
        if (out) gl_remix_upload(out, ow, oh);
        s_remix_last = s_remix_under_way;
    }
    s_remix_under_way = r;
    psx_remix_beside_submit();
    /* With nothing under way the window keeps what it showed: once, when this
     * way begins. */
    if (s_remix_last.w == 0 || memcmp(&s_remix_last, &r, sizeof r)) gl_remix_black(r);
    if (s_remix_last.w) gl_remix_draw(s_remix_last);
}

static void gl_remix_drop(void) {
    psx_remix_beside_stop();
    s_remix_last.w = 0;
}

/* The display went off: a picture under way is shown first, in its turn.
 * Returns 0 when there is none, or none that still fits. */
static int gl_remix_present_last(void) {
    int ww = 0, wh = 0;
    if (!psx_remix_active()) return 0;
    SDL_GL_GetDrawableSize(s_win, &ww, &wh);
    if (psx_remix_take_restart() || ww != s_remix_win_w || wh != s_remix_win_h)
        psx_remix_beside_stop();
    const int shown = psx_remix_beside_pending() && gl_remix_show_pending();
    s_remix_last.w = 0;                          /* black follows */
    return shown;
}

/* dx, dy, w, h: the display rect the present showed in lx, ly, lw, lh. */
static void gl_remix_present(int path, int dx, int dy, int w, int h,
                             int lx, int ly, int lw, int lh) {
    const int full_x = lx, full_y = ly, full_w = lw, full_h = lh;
    if (!s_ctx || !p_glMapBuffer || !p_glUnmapBuffer ||
        !post_clip_rect(&lx, &ly, &lw, &lh, 1)) return;
    const PsxRemixSource source = {
        .wide = path == GL_PRES_WIDE, .x = dx, .y = dy, .w = w, .h = h,
        .native_w = path == GL_PRES_WIDE ? w - 2 * g_wide_off : w,
        .out_x = full_x - lx, .out_y = (ly + lh) - (full_y + full_h),
        .out_w = full_w, .out_h = full_h };
    /* Movies and pictures the CPU composed, and in-between pictures, have no
     * single place in VRAM that describes them. */
    const PsxRemixSource *known =
        path == GL_PRES_VRAM || path == GL_PRES_WIDE ? &source : NULL;
    const RemixRect rect = { lx, ly, lw, lh };
    int ww = 0, wh = 0;
    SDL_GL_GetDrawableSize(s_win, &ww, &wh);
    /* After a resize or a loaded state nothing older is shown. */
    if (psx_remix_take_restart() || ww != s_remix_win_w || wh != s_remix_win_h) {
        psx_remix_beside_stop();
        s_remix_win_w = ww; s_remix_win_h = wh;
    } else if (gl_remix_beside()) {
        gl_remix_present_beside(rect, known);
        s_remix_show_only = 0;
        return;
    }
    s_remix_show_only = 0;
    uint32_t *frame = psx_remix_begin(lw, lh, known);
    if (!frame || !gl_remix_grab(0, lx, ly, lw, lh) || !gl_remix_fetch(0, frame, lw, lh)) return;
    int ow = 0, oh = 0;
    const uint32_t *out = psx_remix_process(frame, (size_t)lw, lw, lh, known, &ow, &oh);
    if (!out) return;                            /* the stock image stays */
    gl_remix_upload(out, ow, oh);
    gl_remix_draw(rect);
    s_remix_last = rect;
}
