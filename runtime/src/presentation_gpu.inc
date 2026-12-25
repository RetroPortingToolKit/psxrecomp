/* Private presentation target and immutable GPU texture versions. This uses
 * ordinary PS1 material shaders, with independent programs/VAOs and owned
 * surfaces. No native render transaction, replay scope or temporal image cache. */
#if defined(PSX_HAVE_VULKAN)
#include "presentation_vk.h"
#define PGPU_VULKAN_RETURN(expression) do { \
    if (gr_backend() == GR_BACKEND_VULKAN) return (expression); \
} while (0)
#else
#define PGPU_VULKAN_RETURN(expression) ((void)0)
#endif

#define PGPU_VERSIONS 16
#define PGPU_HISTORY_VERSIONS 64
typedef struct PgpuVersion {
    uint64_t id, epoch;
    GLuint tex, fbo;
    uint32_t references;
} PgpuVersion;
static PgpuVersion s_pgpu_versions[PGPU_VERSIONS];
static PgpuVersion s_pgpu_history[PGPU_HISTORY_VERSIONS];
static void (*s_pgpu_history_preserve)(void);
static uint64_t s_pgpu_next_id = 1;
static GLuint s_pgpu_tex_prog, s_pgpu_geo_prog, s_pgpu_tex_vao, s_pgpu_geo_vao;
static GLuint s_pgpu_tex_vbo, s_pgpu_geo_vbo, s_pgpu_color, s_pgpu_fbo, s_pgpu_stencil;
static int s_pgpu_output,s_pgpu_ready,s_pgpu_init_failed;
static int s_pgpu_scale;
static GLint s_pgpu_maskset,s_pgpu_semimode,s_pgpu_semipass;
static PsxPresentationProvider s_pgpu_provider;
static void *s_pgpu_provider_user;
static uint64_t s_pgpu_output_version=1;
static void *s_pgpu_output_fence;
typedef GLenum (APIENTRY *PgpuClientWait)(void*,GLbitfield,uint64_t);
static PgpuClientWait pgpu_client_wait;
typedef struct PgpuCapture {
    PsxPresentationSnapshotReady ready;
    void *user;
    uint64_t previous;
    int history;
} PgpuCapture;
static _Atomic unsigned s_pgpu_pending_captures;
static _Atomic unsigned s_pgpu_pending_history;

typedef void (APIENTRY *PgpuStencilFuncSeparate)(GLenum,GLenum,GLint,GLuint);
typedef void (APIENTRY *PgpuStencilMaskSeparate)(GLenum,GLuint);
typedef void (APIENTRY *PgpuStencilOpSeparate)(GLenum,GLenum,GLenum,GLenum);
static PgpuStencilFuncSeparate pgpu_stencil_func;
static PgpuStencilMaskSeparate pgpu_stencil_mask;
static PgpuStencilOpSeparate pgpu_stencil_op;

typedef struct PgpuState {
    GLint draw_fbo, read_fbo, program, vao, buffer, active, textures[3];
    GLint viewport[4], scissor[4], src_rgb, dst_rgb, src_a, dst_a, eq_rgb, eq_a;
    GLint stencil[2][7], stencil_clear, pack_buffer, pack_row, pack_alignment, unpack_buffer, renderbuffer;
    GLfloat blend_color[4], clear_color[4];
    GLboolean color_mask[4], depth_mask, enables[7];
} PgpuState;
static const GLenum pgpu_enables[7] = {
    GL_BLEND,GL_STENCIL_TEST,GL_DEPTH_TEST,GL_SCISSOR_TEST,GL_CULL_FACE,
    0x8DB9, /* FRAMEBUFFER_SRGB */ 0x8C89 /* RASTERIZER_DISCARD */
};
static void pgpu_state_save(PgpuState *s) {
    glGetIntegerv(0x8CA6,&s->draw_fbo);glGetIntegerv(0x8CAA,&s->read_fbo);
    glGetIntegerv(0x8B8D,&s->program);glGetIntegerv(0x85B5,&s->vao);
    glGetIntegerv(0x8894,&s->buffer);glGetIntegerv(0x84E0,&s->active);
    for(unsigned i=0;i<3;++i) {
        p_glActiveTexture(PSXGL_TEXTURE0+i);glGetIntegerv(GL_TEXTURE_BINDING_2D,&s->textures[i]);
    }
    p_glActiveTexture((GLenum)s->active);
    glGetIntegerv(GL_VIEWPORT,s->viewport);glGetIntegerv(GL_SCISSOR_BOX,s->scissor);
    glGetIntegerv(0x80C9,&s->src_rgb);glGetIntegerv(0x80C8,&s->dst_rgb);
    glGetIntegerv(0x80CB,&s->src_a);glGetIntegerv(0x80CA,&s->dst_a);
    glGetIntegerv(0x8009,&s->eq_rgb);glGetIntegerv(0x883D,&s->eq_a);
    glGetFloatv(0x8005,s->blend_color);glGetFloatv(GL_COLOR_CLEAR_VALUE,s->clear_color);
    glGetBooleanv(GL_COLOR_WRITEMASK,s->color_mask);glGetBooleanv(GL_DEPTH_WRITEMASK,&s->depth_mask);
    glGetIntegerv(GL_STENCIL_CLEAR_VALUE,&s->stencil_clear);
    const GLenum front[7]={GL_STENCIL_FUNC,GL_STENCIL_REF,GL_STENCIL_VALUE_MASK,
        GL_STENCIL_WRITEMASK,GL_STENCIL_FAIL,GL_STENCIL_PASS_DEPTH_FAIL,GL_STENCIL_PASS_DEPTH_PASS};
    const GLenum back[7]={0x8800,0x8CA3,0x8CA4,0x8CA5,0x8801,0x8802,0x8803};
    for(unsigned i=0;i<7;++i) {
        glGetIntegerv(front[i],&s->stencil[0][i]);glGetIntegerv(back[i],&s->stencil[1][i]);
        s->enables[i]=glIsEnabled(pgpu_enables[i]);
    }
    glGetIntegerv(0x88ED,&s->pack_buffer);glGetIntegerv(PSXGL_PACK_ROW_LENGTH,&s->pack_row);
    glGetIntegerv(GL_PACK_ALIGNMENT,&s->pack_alignment);
    glGetIntegerv(0x88EF,&s->unpack_buffer);glGetIntegerv(0x8CA7,&s->renderbuffer);
}
static void pgpu_state_restore(const PgpuState *s) {
    p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER,(GLuint)s->draw_fbo);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,(GLuint)s->read_fbo);
    p_glUseProgram((GLuint)s->program);p_glBindVertexArray((GLuint)s->vao);
    p_glBindBuffer(PSXGL_ARRAY_BUFFER,(GLuint)s->buffer);
    for(unsigned i=0;i<3;++i) {
        p_glActiveTexture(PSXGL_TEXTURE0+i);glBindTexture(GL_TEXTURE_2D,(GLuint)s->textures[i]);
    }
    p_glActiveTexture((GLenum)s->active);
    glViewport(s->viewport[0],s->viewport[1],s->viewport[2],s->viewport[3]);
    glScissor(s->scissor[0],s->scissor[1],s->scissor[2],s->scissor[3]);
    p_glBlendFuncSeparate(s->src_rgb,s->dst_rgb,s->src_a,s->dst_a);
    p_glBlendEquationSeparate(s->eq_rgb,s->eq_a);
    p_glBlendColor(s->blend_color[0],s->blend_color[1],s->blend_color[2],s->blend_color[3]);
    glClearColor(s->clear_color[0],s->clear_color[1],s->clear_color[2],s->clear_color[3]);
    glClearStencil(s->stencil_clear);glDepthMask(s->depth_mask);
    glColorMask(s->color_mask[0],s->color_mask[1],s->color_mask[2],s->color_mask[3]);
    for(unsigned i=0;i<2;++i) {
        const GLint *v=s->stencil[i];GLenum face=i?GL_BACK:GL_FRONT;
        pgpu_stencil_func(face,v[0],v[1],(GLuint)v[2]);pgpu_stencil_mask(face,(GLuint)v[3]);
        pgpu_stencil_op(face,v[4],v[5],v[6]);
    }
    for(unsigned i=0;i<7;++i) {
        if(s->enables[i])glEnable(pgpu_enables[i]);else glDisable(pgpu_enables[i]);
    }
    p_glBindBuffer(0x88EB,(GLuint)s->pack_buffer);
    p_glBindBuffer(0x88EC,(GLuint)s->unpack_buffer);
    p_glBindRenderbuffer(PSXGL_RENDERBUFFER,(GLuint)s->renderbuffer);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH,s->pack_row);glPixelStorei(GL_PACK_ALIGNMENT,s->pack_alignment);
}
static int pgpu_available(void) {
    if(!s_ctx || !s_raster_ok || gr_backend()!=GR_BACKEND_OPENGL || s_depth24_skip_up || s_pass_active)return 0;
    if(!pgpu_stencil_func) {
        pgpu_stencil_func=(PgpuStencilFuncSeparate)SDL_GL_GetProcAddress("glStencilFuncSeparate");
        pgpu_stencil_mask=(PgpuStencilMaskSeparate)SDL_GL_GetProcAddress("glStencilMaskSeparate");
        pgpu_stencil_op=(PgpuStencilOpSeparate)SDL_GL_GetProcAddress("glStencilOpSeparate");
    }
    return pgpu_stencil_func && pgpu_stencil_mask && pgpu_stencil_op;
}
static PgpuVersion *pgpu_version(uint64_t id) {
    if(!id)return NULL;
    for(unsigned i=0;i<PGPU_VERSIONS;++i)
        if(s_pgpu_versions[i].id==id && s_pgpu_versions[i].references)return &s_pgpu_versions[i];
    for(unsigned i=0;i<PGPU_HISTORY_VERSIONS;++i)
        if(s_pgpu_history[i].id==id && s_pgpu_history[i].references)return &s_pgpu_history[i];
    return NULL;
}
void psx_presentation_gpu_set_provider(PsxPresentationProvider provider,void *user) {
    GL_RT_SYNC("presentation_provider");s_pgpu_provider=provider;s_pgpu_provider_user=user;
#if defined(PSX_HAVE_VULKAN)
    vk_geometry_set_provider(provider,user);
#endif
}
uint64_t psx_presentation_gpu_output_version(void) {
    PGPU_VULKAN_RETURN(vk_geometry_output_version());
    GL_RT_SYNC("presentation_output_version");return s_pgpu_output?s_pgpu_output_version:0;
}
int psx_presentation_gpu_output_ready(uint64_t version) {
    PGPU_VULKAN_RETURN(vk_geometry_output_ready(version));
    GL_RT_SYNC("presentation_output_ready");
    if(!s_pgpu_output || version!=s_pgpu_output_version || !s_pgpu_output_fence)return 0;
    if(!pgpu_client_wait)pgpu_client_wait=(PgpuClientWait)SDL_GL_GetProcAddress("glClientWaitSync");
    if(!pgpu_client_wait)return 0;
    const GLenum result=pgpu_client_wait(s_pgpu_output_fence,0,0);
    return result==0x911A || result==0x911C; /* ALREADY_SIGNALED / CONDITION_SATISFIED */
}

static PsxPresentationPrepareFn s_display_prepare;
static _Atomic int s_display_rate_requested;
static _Atomic int s_display_rate_target_fps;
static _Atomic int s_pgpu_native_display_rate;
static _Atomic int s_pgpu_wide_display_rate;
static struct {
    GeometryTiming timing;
    PsxPresentationSlot slot;
    uint64_t version;
    unsigned index;
    int crop[4], linear, force_4_3, drawable_w, drawable_h;
    /* Side shutters (ws_shutter.h) of the native wide present these extras
     * follow; WS_SHUTTER_OPEN_FULL for every other present. */
    uint32_t shutter;
    int shutter_reveal, shutter_total;
} s_display_sample;
static uint64_t s_display_prepare_ns;

static void presentation_display_cancel(void) {
    s_display_sample.timing.native_ns = 0;
    s_display_sample.version = 0;
}

int psx_presentation_gpu_set_target_fps(int frames_per_second) {
    if (frames_per_second < 0 || frames_per_second > 1000) return 0;
    if (atomic_exchange(&s_display_rate_target_fps, frames_per_second) != frames_per_second)
        gl_renderer_invalidate_display_rate();
    return 1;
}

int psx_presentation_gpu_target_fps(void) {
    return atomic_load(&s_display_rate_target_fps);
}

#if defined(PSX_HAVE_VULKAN)
/* PSX_X_VK_UNLOCKED (main.cpp): on Vulkan the display-rate callback is driven
 * from the emulation thread's pacer wait instead of the GL render thread. */
static PsxPresentationPrepareFn s_vk_display_prepare;
uint64_t psx_presentation_vk_prepare(double alpha) {
    if (gr_backend() != GR_BACKEND_VULKAN || !s_vk_display_prepare) return 0;
    return s_vk_display_prepare(s_pgpu_provider_user, alpha);
}
int psx_presentation_vk_available(void) {
    return gr_backend() == GR_BACKEND_VULKAN && s_vk_display_prepare != NULL;
}
#else
uint64_t psx_presentation_vk_prepare(double alpha) { (void)alpha; return 0; }
int psx_presentation_vk_available(void) { return 0; }
#endif
void psx_presentation_gpu_set_display_rate(PsxPresentationPrepareFn prepare) {
    if (!prepare) (void)psx_presentation_gpu_set_target_fps(0);
    if (!prepare) psx_presentation_gpu_set_wide_display_rate(0);
#if defined(PSX_HAVE_VULKAN)
    if (gr_backend() == GR_BACKEND_VULKAN) {
        vk_geometry_invalidate();
        vk_ut_title_lock(1);   /* PSX_X_VK_UNLOCKED_THREAD: not while the sampler calls it */
        s_vk_display_prepare = prepare;   /* used only by PSX_X_VK_UNLOCKED(_THREAD) */
        vk_ut_title_lock(0);
        return;
    }
    /* Cold boot: the title activates (mod plan) before the renderer backend is
     * selected, so gr_backend() is still SOFTWARE here even when Vulkan follows.
     * Keep the callback for Vulkan too (psx_presentation_vk_prepare uses it only
     * once the backend is Vulkan); before this, PSX_X_VK_UNLOCKED(_THREAD) never
     * sampled after a cold boot (prep_avail=0) until a save state was loaded. */
    s_vk_display_prepare = prepare;
#endif
    GL_RT_SYNC("presentation_display_rate");
    presentation_display_cancel();
    s_display_prepare = prepare;
    s_display_prepare_ns = 0;
    atomic_store(&s_display_rate_requested, prepare != NULL);
}

void psx_presentation_gpu_set_native_display_rate(int enabled) {
    atomic_store(&s_pgpu_native_display_rate, enabled != 0);
}

int psx_presentation_gpu_display_rate_requested(void) {
    return atomic_load(&s_display_rate_requested);
}

static int presentation_native_display_rate(void) {
    return s_display_prepare && atomic_load(&s_pgpu_native_display_rate);
}

void psx_presentation_gpu_set_wide_display_rate(int enabled) {
    enabled = enabled != 0;
    if (atomic_exchange(&s_pgpu_wide_display_rate, enabled) != enabled)
        atomic_fetch_add(&s_display_rate_epoch, 1);
}

int psx_presentation_gpu_wide_display_rate_requested(void) {
    return atomic_load(&s_pgpu_wide_display_rate) && atomic_load(&s_display_rate_requested);
}

static int presentation_wide_display_rate(void) {
    return presentation_native_display_rate() && atomic_load(&s_pgpu_wide_display_rate);
}

static void presentation_display_arm(int w, int h, int linear, int force_4_3,
                                     const int crop[4], uint32_t shutter,
                                     int shutter_reveal, int shutter_total) {
    GeometryTiming timing = s_geometry_replay_timing;
    /* The guest paced this frame at midpoint_ns, but its native image is
     * shown later (after the render thread replayed it, and at its held
     * time: gl_present_swap).
     * Place the extra slots after the native image actually shown: timed
     * from the guest deadline they landed a render latency (about 4 ms in
     * Tomba) too close behind the native image and as far ahead of the next,
     * an uneven 4/12.6 ms cadence at 120 Hz. */
    {
        const uint64_t shown = s_native_shown_ns ? s_native_shown_ns : rt_now_ns();
        if (timing.native_ns > timing.midpoint_ns && shown > timing.midpoint_ns) {
            const uint64_t shift = shown - timing.midpoint_ns;
            if (shift >= timing.native_ns - timing.midpoint_ns) return;
            timing.midpoint_ns += shift;
            timing.native_ns += shift;
        }
    }
    if (!s_display_prepare || !s_pt_on || !rt_on_render_thread() ||
        !psx_presentation_grid_slot(timing.midpoint_ns, timing.native_ns,
                                    timing.interval_ns, 1, &s_display_sample.slot)) return;
    s_display_sample.timing = timing;
    s_display_sample.index = 1;
    s_display_sample.version = 0;
    s_display_sample.linear = linear;
    s_display_sample.force_4_3 = force_4_3;
    s_display_sample.shutter = shutter;
    s_display_sample.shutter_reveal = shutter_reveal;
    s_display_sample.shutter_total = shutter_total;
    s_display_sample.crop[0] = crop[0];
    s_display_sample.crop[1] = crop[1];
    s_display_sample.crop[2] = w;
    s_display_sample.crop[3] = h;
    SDL_GL_GetDrawableSize(s_win, &s_display_sample.drawable_w, &s_display_sample.drawable_h);
    atomic_fetch_add(&s_display_rate_armed, 1);
    rt_tick_at(rt_now_ns());
}

/* Diagnostics: why built in-between images did not reach the screen
 * (render_thread report, "display_rate_drop"). */
static _Atomic uint64_t s_dr_expired_built, s_dr_expired_unbuilt, s_dr_budget, s_dr_late_pending,
    s_dr_late_expired, s_dr_wait_pending, s_dr_wait_room, s_dr_wait_gpu, s_dr_cancel_epoch,
    s_dr_cancel_size, s_dr_cancel_prepare;
extern void pt_room_diag(uint64_t out[3]);
static int presentation_drop_json(char *out, size_t cap) {
    uint64_t room[3] = { 0, 0, 0 };
    pt_room_diag(room);
    return snprintf(out, cap,
        ",\"display_rate_drop\":{\"expired_built\":%llu,\"expired_unbuilt\":%llu,\"budget\":%llu,"
        "\"late_pending\":%llu,\"late_expired\":%llu,\"wait_pending\":%llu,\"wait_room\":%llu,"
        "\"wait_gpu\":%llu,\"cancel_epoch\":%llu,\"cancel_size\":%llu,\"cancel_prepare\":%llu,\"room_no_free\":%llu,\"room_presenting\":%llu,\"room_queued\":%llu}",
        (unsigned long long)atomic_load(&s_dr_expired_built),
        (unsigned long long)atomic_load(&s_dr_expired_unbuilt),
        (unsigned long long)atomic_load(&s_dr_budget),
        (unsigned long long)atomic_load(&s_dr_late_pending),
        (unsigned long long)atomic_load(&s_dr_late_expired),
        (unsigned long long)atomic_load(&s_dr_wait_pending),
        (unsigned long long)atomic_load(&s_dr_wait_room),
        (unsigned long long)atomic_load(&s_dr_wait_gpu),
        (unsigned long long)atomic_load(&s_dr_cancel_epoch),
        (unsigned long long)atomic_load(&s_dr_cancel_size),
        (unsigned long long)atomic_load(&s_dr_cancel_prepare),
        (unsigned long long)room[0], (unsigned long long)room[1], (unsigned long long)room[2]);
}
static uint64_t presentation_display_tick(void *user, uint64_t now) {
    (void)user;
    const GeometryTiming timing = s_display_sample.timing;
    if (!timing.native_ns) return 0;
    const PsxPresentationSlot slot = s_display_sample.slot;
    if (!s_pt_on || psx_host_ui_capture_active() || now >= slot.expires_ns ||
        timing.epoch != atomic_load(&s_display_rate_epoch)) {
        if (now >= slot.expires_ns)
            atomic_fetch_add(s_display_sample.version ? &s_dr_expired_built : &s_dr_expired_unbuilt, 1);
        else
            atomic_fetch_add(&s_dr_cancel_epoch, 1);
        presentation_display_cancel();
        return 0;
    }
    /* Queued native records never hold back an in-between. Its build goes
     * first, as soon as the slot is armed: the GPU runs commands in order, and
     * an in-between submitted behind the next native frame's work (Tomba's
     * top-down maps upload their whole background every frame) was still on
     * the GPU when its slot expired. A built image is presented at its target
     * time regardless of queued records: a quad and a present-thread hand-off. */

    if (!s_display_sample.version) {
        const uint64_t estimate = s_display_prepare_ns;
        /* Measure the build against the slot's expiry, not its target: a
         * late image is still presented before expires_ns (the present path
         * below), and the render thread often reaches the slot late behind
         * long native records. Giving up at the target dropped slots that
         * had time to spare, in bursts, as visible 60 fps steps. */
        const uint64_t budget = estimate > 1000000 ? estimate : 1000000;
        if (now >= slot.expires_ns || slot.expires_ns - now < budget) {
            atomic_fetch_add(&s_dr_budget, 1);
            s_display_prepare_ns = estimate * 7 / 8;
            presentation_display_cancel();
            return 0;
        }
        s_display_sample.version = s_display_prepare(s_pgpu_provider_user, slot.alpha);
        if (s_display_sample.version) glFlush();
        const uint64_t elapsed = rt_now_ns() - now;
        /* Track the typical cost. Jumping to every spike made one slow build
         * (a driver stall, a texture-version upload) cancel the next several
         * slots as "no time", which shows as a hitch; the deadline checks
         * below still drop a slot that really runs late. */
        s_display_prepare_ns = (estimate * 7 + elapsed) / 8;
        if (!s_display_sample.version) {
            atomic_fetch_add(&s_dr_cancel_prepare, 1);
            presentation_display_cancel();
            return 0;
        }
        now = rt_now_ns();
    }

    /* Composed and queued as soon as it is built: the present thread holds
     * it until its target time (pt_submit_at). Waiting on the render thread
     * for the target missed the slot whenever the next native frame's records
     * kept it busy through the slot's short window (about 1 in 40 at 120 Hz,
     * each a visible 17 ms step). */
    if (!pt_optional_room()) {
        atomic_fetch_add(&s_dr_wait_room, 1);
        return now + 250000;
    }
    /* The image must still be this slot's output; whether the GPU has
     * finished it is not a CPU question here. It was drawn and is composed in
     * this context, so GL orders them, and the present thread GPU-waits the
     * composed frame's fence before its blit and swap. Polling the fence from
     * the CPU only held the hand-off until expiry whenever the GPU queue was
     * waiting on the previous swap's vblank. */
    if (!s_pgpu_output || s_display_sample.version != s_pgpu_output_version) {
        atomic_fetch_add(&s_dr_wait_gpu, 1);
        presentation_display_cancel();
        return 0;
    }

    int ww = 0, wh = 0;
    SDL_GL_GetDrawableSize(s_win, &ww, &wh);
    if (ww <= 0 || wh <= 0 || ww != s_display_sample.drawable_w ||
        wh != s_display_sample.drawable_h || s_pgpu_scale != s_out_scale) {
        atomic_fetch_add(&s_dr_cancel_size, 1);
        presentation_display_cancel();
        return 0;
    }
    int lx, ly, lw, lh;
    if (s_display_sample.force_4_3)
        letterbox_pin_43(ww, wh, s_display_sample.crop[2], s_display_sample.crop[3], &lx, &ly, &lw, &lh);
    else
        letterbox_rect(ww, wh, s_display_sample.crop[2], s_display_sample.crop[3], &lx, &ly, &lw, &lh);
    const int *crop = s_display_sample.crop;
    p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, ww, wh);
    if (lx || ly || lw != ww || lh != wh) {
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    present_bezel(ww, wh, lx, ly, lw, lh);
    present_target_quad(s_pgpu_color, VRAM_W, VRAM_H, crop[0], crop[1], crop[2],
                        crop[3], s_display_sample.linear, lx, ly, lw, lh, 1, 1,
                        s_pgpu_scale);
    if (s_display_sample.shutter < WS_SHUTTER_OPEN_FULL && !s_display_sample.force_4_3)
        present_shutter_bars(s_display_sample.shutter, lx, ly, lw, lh,
                             s_display_sample.shutter_reveal, s_display_sample.shutter_total);
    psx_host_hud_draw(ww, wh);
    psx_host_overlay_draw(ww, wh);
    if (rt_now_ns() >= slot.expires_ns || psx_host_ui_capture_active() ||
        timing.epoch != atomic_load(&s_display_rate_epoch)) {
        if (rt_now_ns() >= slot.expires_ns) atomic_fetch_add(&s_dr_late_expired, 1);
        presentation_display_cancel();
        return 0;
    }
    seq_grab(s_pgpu_fbo, crop[0], crop[1], crop[2], crop[3], s_pgpu_scale, 1);
    gl_present_swap_at(slot.target_ns, slot.expires_ns);
    atomic_fetch_add(&s_display_rate_submitted, 1);

    s_display_sample.version = 0;
    if (psx_presentation_grid_slot(timing.midpoint_ns, timing.native_ns,
            timing.interval_ns, ++s_display_sample.index, &s_display_sample.slot))
        return rt_now_ns();
    presentation_display_cancel();
    return 0;
}
static int presentation_gpu_wide_source(int x,int y,int w,int h,int repeated) {
    if (!s_pgpu_provider || !pgpu_available() || psx_openxr_session_active()) return 0;
    int crop[4] = {0};
    /* A full-rate provider may return zero to retain the native image while
     * latching an immutable pair for its later display-rate samples. */
    (void)s_pgpu_provider(s_pgpu_provider_user,x,y,w,h,repeated,crop);
    return 1;
}

static int presentation_gpu_source(int x,int y,int w,int h,int repeated,int crop[4],
    GLuint *fbo,GLuint *texture,int *scale) {
    if(!s_pgpu_provider || !pgpu_available() || psx_openxr_session_active() ||
        !s_pgpu_provider(s_pgpu_provider_user,x,y,w,h,repeated,crop) || !s_pgpu_output ||
        crop[0]<0 || crop[1]<0 || crop[2]!=w || crop[3]!=h ||
        crop[0]>VRAM_W-w || crop[1]>VRAM_H-h || s_pgpu_scale!=s_out_scale)return 0;
    *fbo=s_pgpu_fbo;*texture=s_pgpu_color;*scale=s_pgpu_scale;return 1;
}
static void pgpu_uniform_i(GLuint p,const char *name,int value) {
    p_glUniform1i(p_glGetUniformLocation(p,name),value);
}
static void pgpu_uniform_f(GLuint p,const char *name,float value) {
    p_glUniform1f(p_glGetUniformLocation(p,name),value);
}
static void pgpu_layout(GLuint *vao,GLuint *vbo,const unsigned *sizes,unsigned count,unsigned stride) {
    p_glGenVertexArrays(1,vao);p_glGenBuffers(1,vbo);
    p_glBindVertexArray(*vao);p_glBindBuffer(PSXGL_ARRAY_BUFFER,*vbo);
    unsigned offset=0;
    for(unsigned i=0;i<count;++i) {
        p_glVertexAttribPointer(i,sizes[i],GL_FLOAT,GL_FALSE,stride*sizeof(float),(const void *)(uintptr_t)(offset*sizeof(float)));
        p_glEnableVertexAttribArray(i);offset+=sizes[i];
    }
}
static int pgpu_init(void) {
    if(s_pgpu_ready && s_pgpu_scale==s_out_scale)return 1;
    if(s_pgpu_init_failed)return 0;
    if(!s_pgpu_ready) {
        s_pgpu_init_failed=1;
        s_pgpu_geo_prog=build_program(GEO_VS,GEO_FS);
        s_pgpu_tex_prog=build_program_ex(TEX_VS,TEX_FS,1);
        if(!s_pgpu_geo_prog || !s_pgpu_tex_prog)return 0;
        const unsigned textured[14]={2,2,4,2,2,1,1,4,1,1,1,4,1,1},flat[2]={2,4};
        pgpu_layout(&s_pgpu_tex_vao,&s_pgpu_tex_vbo,textured,14,TEXV);
        pgpu_layout(&s_pgpu_geo_vao,&s_pgpu_geo_vbo,flat,2,6);
        s_pgpu_maskset=p_glGetUniformLocation(s_pgpu_tex_prog,"u_maskset");
        s_pgpu_semimode=p_glGetUniformLocation(s_pgpu_tex_prog,"u_semimode");
        s_pgpu_semipass=p_glGetUniformLocation(s_pgpu_tex_prog,"u_semipass");
        s_pgpu_ready=1;s_pgpu_init_failed=0;
    }
    const int scale=s_out_scale;
    if(scale<1 || (s_gl_max_dim>0 && (scale>s_gl_max_dim/VRAM_W || scale>s_gl_max_dim/VRAM_H)))return 0;
    GLuint color=make_tex(GL_RGBA8,VRAM_W*scale,VRAM_H*scale,GL_RGBA,GL_UNSIGNED_BYTE),stencil=0,fbo=0;
    p_glGenRenderbuffers(1,&stencil);p_glBindRenderbuffer(PSXGL_RENDERBUFFER,stencil);
    p_glRenderbufferStorage(PSXGL_RENDERBUFFER,PSXGL_DEPTH24_STENCIL8,VRAM_W*scale,VRAM_H*scale);
    p_glBindRenderbuffer(PSXGL_RENDERBUFFER,0);
    if(!make_fbo(&fbo,color,stencil)) {
        if(fbo)p_glDeleteFramebuffers(1,&fbo);if(color)glDeleteTextures(1,&color);
        if(stencil)p_glDeleteRenderbuffers(1,&stencil);return 0;
    }
    if(s_pgpu_output_fence && p_glDeleteSync)p_glDeleteSync(s_pgpu_output_fence);
    s_pgpu_output_fence=NULL;s_pgpu_output=0;++s_pgpu_output_version;
    if(s_pgpu_fbo)p_glDeleteFramebuffers(1,&s_pgpu_fbo);
    if(s_pgpu_color)glDeleteTextures(1,&s_pgpu_color);
    if(s_pgpu_stencil)p_glDeleteRenderbuffers(1,&s_pgpu_stencil);
    s_pgpu_fbo=fbo;s_pgpu_color=color;s_pgpu_stencil=stencil;s_pgpu_scale=scale;
    return 1;
}
static uint64_t pgpu_snapshot_pool(PgpuVersion *pool,unsigned capacity) {
    if(!pgpu_available())return 0;
    flush_cpu_upload();flush_flat_batch();flush_tex_batch();pack_flush();
    for(unsigned i=0;i<capacity;++i) {
        PgpuVersion *v=&pool[i];
        if(v->id && v->epoch==s_pgpu_raw_epoch) {
            if(v->references==UINT32_MAX)return 0;
            ++v->references;return v->id;
        }
    }
    PgpuVersion *v=NULL;
    for(unsigned i=0;i<capacity;++i)
        if(!pool[i].references) { v=&pool[i];break; }
    if(!v)return 0;
    PgpuState saved;pgpu_state_save(&saved);
    p_glBindBuffer(0x88EC,0);
    p_glActiveTexture(PSXGL_TEXTURE0);
    if(!v->tex)v->tex=make_tex(PSXGL_R16UI,VRAM_W,VRAM_H,PSXGL_RED_INTEGER,GL_UNSIGNED_SHORT);
    if(!v->fbo && !make_fbo(&v->fbo,v->tex,0)) {
        if(v->fbo)p_glDeleteFramebuffers(1,&v->fbo);v->fbo=0;
        pgpu_state_restore(&saved);return 0;
    }
    glDisable(GL_SCISSOR_TEST);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,s_raw_fbo);
    p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER,v->fbo);
    p_glBlitFramebuffer(0,0,VRAM_W,VRAM_H,0,0,VRAM_W,VRAM_H,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    v->epoch=s_pgpu_raw_epoch;v->id=s_pgpu_next_id++;v->references=1;
    pgpu_state_restore(&saved);return v->id;
}
uint64_t psx_presentation_gpu_snapshot(void) {
    PGPU_VULKAN_RETURN(vk_geometry_snapshot());
    GL_RT_SYNC("presentation_snapshot");
    return pgpu_snapshot_pool(s_pgpu_versions,PGPU_VERSIONS);
}
void psx_presentation_gpu_acquire(void) {
#if defined(PSX_HAVE_VULKAN)
    if (gr_backend() == GR_BACKEND_VULKAN) vk_ut_block();   /* PSX_X_VK_UNLOCKED_THREAD: title reset/activate */
#endif
    GL_RT_SYNC("presentation_owner");
}
static void presentation_gpu_capture_record(const void *payload) {
    PgpuCapture capture;memcpy(&capture,payload,sizeof capture);
    if(capture.previous)psx_presentation_gpu_release(capture.previous);
    capture.ready(capture.user,capture.history
        ? pgpu_snapshot_pool(s_pgpu_history,PGPU_HISTORY_VERSIONS)
        : psx_presentation_gpu_snapshot());
    atomic_fetch_sub(capture.history?&s_pgpu_pending_history:&s_pgpu_pending_captures,1);
}
static int pgpu_snapshot_async(uint64_t previous,int history,
    PsxPresentationSnapshotReady ready,void *user) {
    if(!ready)return 0;
    if(rth_record_mode()) {
        _Atomic unsigned *pending=history?&s_pgpu_pending_history:&s_pgpu_pending_captures;
        if(atomic_load(pending)>=4)return 0;
        PgpuCapture *capture=(PgpuCapture *)rt_cmd_begin(RTH_PRESENTATION_CAPTURE,0,sizeof(PgpuCapture));
        if(!capture)return 0;
        capture->ready=ready;capture->user=user;
        capture->previous=previous;capture->history=history;
        atomic_fetch_add(pending,1);rt_cmd_commit();rt_kick();return 1;
    }
    if(!pgpu_available())return 0;
    if(previous)psx_presentation_gpu_release(previous);
    ready(user,history?pgpu_snapshot_pool(s_pgpu_history,PGPU_HISTORY_VERSIONS)
                      :psx_presentation_gpu_snapshot());return 1;
}
#if defined(PSX_HAVE_VULKAN)
uint64_t vk_diag_thread_cycles(void);   /* diag, gpu_vk_geometry.inc */
double vk_diag_snap_pre_ms(void);
double vk_diag_snap_log_ms(void);
#endif
int psx_presentation_gpu_snapshot_async(PsxPresentationSnapshotReady ready,void *user) {
#if defined(PSX_HAVE_VULKAN)
    if (gr_backend() == GR_BACKEND_VULKAN) {
        if (!ready) return 0;
        const uint64_t snap_t0 = SDL_GetPerformanceCounter(), snap_c0 = vk_diag_thread_cycles();
        vk_ut_snapshot_begin();   /* PSX_X_VK_UNLOCKED_THREAD: title frames change under this lock */
        const uint64_t output_before = vk_geometry_output_version();
        const uint64_t version = vk_geometry_snapshot();
        if (!version) { vk_ut_snapshot_end(0); return 0; }
        const uint64_t snap_t1 = SDL_GetPerformanceCounter();
        ready(user,version);
        {
            const uint64_t output_after = vk_geometry_output_version();
            vk_ut_snapshot_end(output_after && output_after != output_before);
        }
        {   /* diag (PSX_RUNTIME_PERF_DIAG=1): snapshot vs ready-callback split, events >= 4 ms. */
            static int enabled = -1;
            if (enabled < 0) { const char *e = getenv("PSX_RUNTIME_PERF_DIAG"); enabled = e && e[0] == '1'; }
            if (enabled) {
                const double f = 1000.0 / (double)SDL_GetPerformanceFrequency();
                const double snap = (snap_t1 - snap_t0) * f, cb = (SDL_GetPerformanceCounter() - snap_t1) * f;
                if (snap + cb >= 4.0) {
                    fprintf(stderr, "[snapready-event] t=%.3fs snapshot=%.2fms ready_cb=%.2fms | snapshot pre=%.2f log=%.2f "
                            "| cpu=%.1fMcyc\n", SDL_GetTicks() / 1000.0, snap, cb, vk_diag_snap_pre_ms(),
                            vk_diag_snap_log_ms(), (vk_diag_thread_cycles() - snap_c0) / 1e6);
                    fflush(stderr);
                }
            }
        }
        return 1;
    }
#endif
    return pgpu_snapshot_async(0,0,ready,user);
}
int psx_presentation_gpu_history_replace_async(uint64_t previous,
    PsxPresentationSnapshotReady ready,void *user) {
    return pgpu_snapshot_async(previous,1,ready,user);
}
void psx_presentation_gpu_history_set_shutdown(void (*preserve)(void)) {
    s_pgpu_history_preserve=preserve;
}
int psx_presentation_gpu_snapshot_read_vram(uint64_t id,uint16_t *out) {
    GL_RT_SYNC("history_export");
    PgpuVersion *v=pgpu_version(id);
    if(!s_ctx || !v || !out)return 0;
    PgpuState saved;pgpu_state_save(&saved);
    p_glBindBuffer(0x88EB,0);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,v->fbo);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH,0);glPixelStorei(GL_PACK_ALIGNMENT,2);
    glReadPixels(0,0,VRAM_W,VRAM_H,PSXGL_RED_INTEGER,GL_UNSIGNED_SHORT,out);
    pgpu_state_restore(&saved);return 1;
}
int psx_presentation_gpu_retain(uint64_t id) {
    PGPU_VULKAN_RETURN(vk_geometry_retain(id));
    GL_RT_SYNC("presentation_retain");
    PgpuVersion *v=pgpu_version(id);if(!v || v->references==UINT32_MAX)return 0;
    ++v->references;return 1;
}
void psx_presentation_gpu_release(uint64_t id) {
#if defined(PSX_HAVE_VULKAN)
    if (gr_backend() == GR_BACKEND_VULKAN) { vk_geometry_release(id); return; }
#endif
    GL_RT_SYNC("presentation_release");PgpuVersion *v=pgpu_version(id);if(v)--v->references;
}
static int pgpu_validate(const PsxPresentationTriangle *tri,uint32_t count,
    const PsxPresentationMaterial *mat,uint32_t materials) {
    if((count && (!tri || !mat)) || count>262144 || materials>65536)return 0;
    for(uint32_t i=0;i<count;++i) {
        if(tri[i].resource>=materials)return 0;
        const PsxPresentationMaterial *m=&mat[tri[i].resource];
        if(m->semi< -1 || m->semi>3 || m->filter>3 || (m->flags&~31u) ||
            (m->texture_window&~0xFFFFFu) || m->clip[0]<0 || m->clip[1]<0 ||
            m->clip[2]>=VRAM_W || m->clip[3]>=VRAM_H ||
            ((m->flags&PSX_PRESENTATION_TEXTURED) && (!pgpu_version(m->texture_version) ||
                ((m->texpage>>7)&3)==3 || m->clut_x>=VRAM_W || m->clut_y>=VRAM_H)))return 0;
        for(unsigned j=0;j<4;++j)if(m->uv_limits[j]>255)return 0;
        for(unsigned j=0;j<3;++j) {
            const PsxPresentationDrawVertex *v=&tri[i].vertices[j];
            if(!isfinite(v->x) || !isfinite(v->y) || fabs(v->x)>1e7 || fabs(v->y)>1e7 ||
                !isfinite(v->reciprocal_z) || v->reciprocal_z<0 || v->reciprocal_z>1e7)return 0;
            for(unsigned k=0;k<2;++k)if(!isfinite(v->uv[k]))return 0;
            for(unsigned k=0;k<4;++k)if(!isfinite(v->color[k]))return 0;
        }
    }
    return 1;
}
static void pgpu_program_state(GLuint p) {
    p_glUseProgram(p);pgpu_uniform_f(p,"u_shift",0.5f/s_pgpu_scale-1.0f/64.0f);
    pgpu_uniform_f(p,"u_xoff",0);pgpu_uniform_f(p,"u_xhalf",512);
    pgpu_uniform_f(p,"u_xscale",1);pgpu_uniform_f(p,"u_xcenter",0);pgpu_uniform_f(p,"u_zbias",0);
    pgpu_uniform_i(p,"u_bcls",0);pgpu_uniform_i(p,"u_badd",0);
    pgpu_uniform_i(p,"u_dither",s_dither_mode);pgpu_uniform_i(p,"u_accurate",s_accurate_blend);
}
static void pgpu_texture_vertices(float *vertices,const PsxPresentationTriangle *tri,const PsxPresentationMaterial *m) {
    memset(vertices,0,3*TEXV*sizeof(float));
    for(unsigned j=0;j<3;++j) {
        const PsxPresentationDrawVertex *v=&tri->vertices[j];float *out=vertices+j*TEXV;
        out[0]=(float)v->x;out[1]=(float)v->y;out[2]=v->uv[0];out[3]=v->uv[1];
        for(unsigned k=0;k<3;++k)out[4+k]=v->color[k];out[7]=1;
        out[8]=(m->texpage&15)*64;out[9]=((m->texpage>>4)&1)*256;
        out[10]=m->clut_x;out[11]=m->clut_y;out[12]=(m->texpage>>7)&3;
        out[13]=(m->flags&PSX_PRESENTATION_RAW_TEXTURE)!=0;
        for(unsigned k=0;k<4;++k)out[14+k]=m->uv_limits[k];
        out[18]=(m->semi<0?0:m->semi+1)+((m->flags&PSX_PRESENTATION_DITHER)?8:0);
        out[19]=(tri->flags&PSX_PRESENTATION_AFFINE_UV)?0:(float)v->reciprocal_z;
        out[20]=(float)m->texture_window;out[26]=m->filter;
    }
}
static int pgpu_render(const PsxPresentationTriangle *tri,uint32_t count,
    const PsxPresentationMaterial *mat,uint32_t materials,int strict) {
    GL_RT_SYNC("presentation_render");
    if(!pgpu_available() || !pgpu_validate(tri,count,mat,materials))return 0;
    PgpuState saved;pgpu_state_save(&saved);
    p_glBindBuffer(0x88EC,0);
    p_glActiveTexture(PSXGL_TEXTURE0);
    if(!pgpu_init()) { pgpu_state_restore(&saved);return 0; }
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER,s_pgpu_fbo);glViewport(0,0,VRAM_W*s_pgpu_scale,VRAM_H*s_pgpu_scale);
    glDisable(GL_SCISSOR_TEST);glDisable(GL_DEPTH_TEST);glDisable(GL_CULL_FACE);
    glDisable(0x8DB9);glDisable(0x8C89);glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glStencilMask(0xFF);
    glClearColor(0,0,0,0);glClearStencil(0);glClear(GL_COLOR_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);
    pgpu_program_state(s_pgpu_geo_prog);pgpu_program_state(s_pgpu_tex_prog);
    pgpu_uniform_i(s_pgpu_tex_prog,"u_vram",0);pgpu_uniform_i(s_pgpu_tex_prog,"u_palette",1);
    pgpu_uniform_i(s_pgpu_tex_prog,"u_hd_texture",2);pgpu_uniform_i(s_pgpu_tex_prog,"u_aniso",1);
    int needs_stencil=strict;
    for(uint32_t i=0;i<count && !needs_stencil;++i)
        needs_stencil=(mat[tri[i].resource].flags&PSX_PRESENTATION_MASK_CHECK)!=0;
    for(uint32_t i=0;i<count;++i) {
        const PsxPresentationMaterial *m=&mat[tri[i].resource];
        if(m->clip[2]<m->clip[0] || m->clip[3]<m->clip[1])continue;
        glEnable(GL_SCISSOR_TEST);glScissor(m->clip[0]*s_pgpu_scale,m->clip[1]*s_pgpu_scale,
            (m->clip[2]-m->clip[0]+1)*s_pgpu_scale,(m->clip[3]-m->clip[1]+1)*s_pgpu_scale);
        const int mask=(m->flags&PSX_PRESENTATION_MASK_SET)!=0,check=(m->flags&PSX_PRESENTATION_MASK_CHECK)!=0;
        if(m->flags&PSX_PRESENTATION_TEXTURED) {
            float vertices[128*3*TEXV];uint32_t batch=1;
            pgpu_texture_vertices(vertices,&tri[i],m);
            if(!needs_stencil && m->semi<0) {
                // Preserve command order. When this entire private image has
                // no destination-mask reads, opaque STP classes can share one
                // draw; alpha still comes from the exact shader STP/mask bit.
                while(batch<128 && i+batch<count) {
                    const PsxPresentationMaterial *next=&mat[tri[i+batch].resource];
                    if(!(next->flags&PSX_PRESENTATION_TEXTURED) || next->semi>=0 ||
                        next->texture_version!=m->texture_version ||
                        ((next->flags^m->flags)&PSX_PRESENTATION_MASK_SET) || memcmp(next->clip,m->clip,sizeof m->clip))break;
                    pgpu_texture_vertices(vertices+batch*3*TEXV,&tri[i+batch],next);++batch;
                }
            }
            p_glUseProgram(s_pgpu_tex_prog);
            p_glUniform1i(s_pgpu_maskset,mask);p_glUniform1i(s_pgpu_semimode,m->semi<0?0:m->semi);
            const PgpuVersion *version=pgpu_version(m->texture_version);
            p_glActiveTexture(PSXGL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,version->tex);
            p_glActiveTexture(PSXGL_TEXTURE0+1);glBindTexture(GL_TEXTURE_2D,version->tex);
            p_glBindVertexArray(s_pgpu_tex_vao);p_glBindBuffer(PSXGL_ARRAY_BUFFER,s_pgpu_tex_vbo);
            p_glBufferData(PSXGL_ARRAY_BUFFER,batch*3*TEXV*sizeof(float),vertices,PSXGL_STREAM_DRAW);
            if(!needs_stencil && m->semi<0) {
                glDisable(GL_BLEND);glDisable(GL_STENCIL_TEST);
                p_glUniform1i(s_pgpu_semipass,0);glDrawArrays(GL_TRIANGLES,0,(GLsizei)(batch*3));
                i+=batch-1;continue;
            }
            // Explicit STP classes keep the private stencil exact, including
            // destination masking, without deferred native-stencil state.
            glDisable(GL_BLEND);mask_stencil_ex(mask,check);
            p_glUniform1i(s_pgpu_semipass,1);glDrawArrays(GL_TRIANGLES,0,3);
            if(m->semi<0)glDisable(GL_BLEND);else apply_psx_blend(m->semi);
            mask_stencil_ex(1,check);p_glUniform1i(s_pgpu_semipass,2);
            glDrawArrays(GL_TRIANGLES,0,3);
        } else {
            float vertices[18];
            for(unsigned j=0;j<3;++j) {
                const PsxPresentationDrawVertex *v=&tri[i].vertices[j];float *out=vertices+j*6;
                out[0]=(float)v->x;out[1]=(float)v->y;
                for(unsigned k=0;k<3;++k)out[2+k]=v->color[k];
                out[5]=(float)mask+((m->flags&PSX_PRESENTATION_DITHER)?262144.0f:0);
            }
            p_glUseProgram(s_pgpu_geo_prog);
            p_glBindVertexArray(s_pgpu_geo_vao);p_glBindBuffer(PSXGL_ARRAY_BUFFER,s_pgpu_geo_vbo);
            p_glBufferData(PSXGL_ARRAY_BUFFER,sizeof vertices,vertices,PSXGL_STREAM_DRAW);
            if(m->semi<0)glDisable(GL_BLEND);else apply_psx_blend(m->semi);
            mask_stencil_ex(mask,check);glDrawArrays(GL_TRIANGLES,0,3);
        }
    }
    if(s_pgpu_output_fence && p_glDeleteSync)p_glDeleteSync(s_pgpu_output_fence);
    s_pgpu_output_fence=p_glFenceSync?p_glFenceSync(0x9117,0):NULL;
    ++s_pgpu_output_version;s_pgpu_output=1;pgpu_state_restore(&saved);return 1;
}
int psx_presentation_gpu_render(const PsxPresentationTriangle *tri,uint32_t count,
    const PsxPresentationMaterial *mat,uint32_t materials) {
    PGPU_VULKAN_RETURN(vk_geometry_render(tri,count,mat,materials));
    return pgpu_render(tri,count,mat,materials,0);
}
/* Display-sequence capture (debug server "present_seq"): the next N images
 * the player sees, in display order -- each native image's source crop and
 * each in-between -- read back on the render thread when composed, at the
 * internal resolution. Rows bottom-up (glReadPixels). */
enum { SEQ_MAX = 32 };
static struct { uint8_t *px; int w, h, kind; uint64_t t; } s_seq[SEQ_MAX];
static _Atomic int s_seq_want, s_seq_n;
static void seq_grab(GLuint fbo, int x, int y, int w, int h, int scale, int kind) {
    if (atomic_load(&s_seq_want) <= 0 || fbo == 0 || scale < 1 || w <= 0 || h <= 0) return;
    const int n = atomic_load(&s_seq_n);
    if (n >= SEQ_MAX) { atomic_store(&s_seq_want, 0); return; }
    const int W = w * scale, H = h * scale;
    uint8_t *px = (uint8_t *)realloc(s_seq[n].px, (size_t)W * H * 4);
    if (!px) return;
    GLint rf = 0, pb = 0, row = 0, al = 4;
    glGetIntegerv(0x8CAA, &rf); glGetIntegerv(0x88ED, &pb);
    glGetIntegerv(PSXGL_PACK_ROW_LENGTH, &row); glGetIntegerv(GL_PACK_ALIGNMENT, &al);
    p_glBindFramebuffer_raw(PSXGL_READ_FRAMEBUFFER, fbo); p_glBindBuffer(0x88EB, 0);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH, 0); glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(x * scale, y * scale, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
    p_glBindFramebuffer_raw(PSXGL_READ_FRAMEBUFFER, (GLuint)rf); p_glBindBuffer(0x88EB, (GLuint)pb);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH, row); glPixelStorei(GL_PACK_ALIGNMENT, al);
    s_seq[n].px = px; s_seq[n].w = W; s_seq[n].h = H; s_seq[n].kind = kind; s_seq[n].t = rt_now_ns();
    atomic_store(&s_seq_n, n + 1);
    atomic_fetch_sub(&s_seq_want, 1);
}
void psx_present_seq_start(int n) {
    atomic_store(&s_seq_n, 0);
    atomic_store(&s_seq_want, n < 0 ? 0 : n > SEQ_MAX ? SEQ_MAX : n);
}
/* Returns the image (NULL past the captured count). */
const uint8_t *psx_present_seq_get(int i, int *w, int *h, int *kind, uint64_t *t) {
    if (i < 0 || i >= atomic_load(&s_seq_n)) return NULL;
    *w = s_seq[i].w; *h = s_seq[i].h; *kind = s_seq[i].kind; *t = s_seq[i].t;
    return s_seq[i].px;
}
int psx_present_seq_count(void) { return atomic_load(&s_seq_n); }

int psx_presentation_gpu_read_rgba(uint8_t *out,size_t capacity,int x,int y,int w,int h) {
    PGPU_VULKAN_RETURN(vk_geometry_read_rgba(out,capacity,x,y,w,h));
    GL_RT_SYNC("presentation_read");
    if(!pgpu_available() || !s_pgpu_output || !out || x<0 || y<0 || w<=0 || h<=0 ||
        x>VRAM_W-w || y>VRAM_H-h || (size_t)w*h>capacity/4)return 0;
    PgpuState saved;pgpu_state_save(&saved);
    p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,s_pgpu_fbo);p_glBindBuffer(0x88EB,0);
    glPixelStorei(PSXGL_PACK_ROW_LENGTH,0);glPixelStorei(GL_PACK_ALIGNMENT,1);
    GLuint tex=0,fbo=0;
    if(s_pgpu_scale>1) {
        // Debug exports retain their native-pixel contract. Resolve only the
        // requested rectangle; regular presentation samples the full surface.
        tex=make_tex(GL_RGBA8,w,h,GL_RGBA,GL_UNSIGNED_BYTE);
        if(!make_fbo(&fbo,tex,0)) {
            if(fbo)p_glDeleteFramebuffers(1,&fbo);if(tex)glDeleteTextures(1,&tex);
            pgpu_state_restore(&saved);return 0;
        }
        glDisable(GL_SCISSOR_TEST);p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,s_pgpu_fbo);
        p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER,fbo);
        p_glBlitFramebuffer(x*s_pgpu_scale,y*s_pgpu_scale,(x+w)*s_pgpu_scale,(y+h)*s_pgpu_scale,
            0,0,w,h,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,fbo);x=y=0;
    }
    glReadPixels(x,y,w,h,GL_RGBA,GL_UNSIGNED_BYTE,out);
    if(fbo)p_glDeleteFramebuffers(1,&fbo);if(tex)glDeleteTextures(1,&tex);
    pgpu_state_restore(&saved);return 1;
}
static void presentation_gpu_shutdown(void) {
    presentation_display_cancel();
    if(s_pgpu_history_preserve)s_pgpu_history_preserve();
    if(s_ctx) {
        if(s_pgpu_output_fence && p_glDeleteSync)p_glDeleteSync(s_pgpu_output_fence);
        for(unsigned i=0;i<PGPU_VERSIONS;++i) {
            if(s_pgpu_versions[i].fbo)p_glDeleteFramebuffers(1,&s_pgpu_versions[i].fbo);
            if(s_pgpu_versions[i].tex)glDeleteTextures(1,&s_pgpu_versions[i].tex);
        }
        for(unsigned i=0;i<PGPU_HISTORY_VERSIONS;++i) {
            if(s_pgpu_history[i].fbo)p_glDeleteFramebuffers(1,&s_pgpu_history[i].fbo);
            if(s_pgpu_history[i].tex)glDeleteTextures(1,&s_pgpu_history[i].tex);
        }
        if(s_pgpu_fbo)p_glDeleteFramebuffers(1,&s_pgpu_fbo);
        if(s_pgpu_color)glDeleteTextures(1,&s_pgpu_color);
        if(s_pgpu_stencil)p_glDeleteRenderbuffers(1,&s_pgpu_stencil);
        if(s_pgpu_tex_prog)p_glDeleteProgram(s_pgpu_tex_prog);
        if(s_pgpu_geo_prog)p_glDeleteProgram(s_pgpu_geo_prog);
        if(s_pgpu_tex_vbo)p_glDeleteBuffers(1,&s_pgpu_tex_vbo);
        if(s_pgpu_geo_vbo)p_glDeleteBuffers(1,&s_pgpu_geo_vbo);
        if(s_pgpu_tex_vao)p_glDeleteVertexArrays(1,&s_pgpu_tex_vao);
        if(s_pgpu_geo_vao)p_glDeleteVertexArrays(1,&s_pgpu_geo_vao);
    }
    memset(s_pgpu_versions,0,sizeof s_pgpu_versions);
    memset(s_pgpu_history,0,sizeof s_pgpu_history);
    s_pgpu_tex_prog=s_pgpu_geo_prog=s_pgpu_tex_vao=s_pgpu_geo_vao=0;
    s_pgpu_tex_vbo=s_pgpu_geo_vbo=s_pgpu_color=s_pgpu_fbo=s_pgpu_stencil=0;
    s_pgpu_output=s_pgpu_ready=s_pgpu_init_failed=s_pgpu_scale=0;++s_pgpu_raw_epoch;
    s_pgpu_output_fence=NULL;pgpu_client_wait=NULL;++s_pgpu_output_version;
    pgpu_stencil_func=NULL;pgpu_stencil_mask=NULL;pgpu_stencil_op=NULL;
}
int psx_presentation_gpu_write_png(const char *path,int x,int y,int w,int h) {
    GL_RT_SYNC("presentation_write_png");
    if(!pgpu_available() || !s_pgpu_output || !path || x<0 || y<0 || w<=0 || h<=0 ||
        x>VRAM_W-w || y>VRAM_H-h || s_pgpu_scale<1)return 0;
    const int width=w*s_pgpu_scale,height=h*s_pgpu_scale;
    const size_t pixels=(size_t)width*height;
    if(pixels>SIZE_MAX/4)return 0;
    uint8_t *rgba=(uint8_t *)malloc(pixels*4),*rgb=(uint8_t *)malloc(pixels*3);
    int ok=0;
    if(rgba && rgb) {
        // Export the actual internal-resolution pixels. The native-sized RGBA
        // readback API remains separate for exact texel/resource assertions.
        PgpuState saved;pgpu_state_save(&saved);
        p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,s_pgpu_fbo);p_glBindBuffer(0x88EB,0);
        glPixelStorei(PSXGL_PACK_ROW_LENGTH,0);glPixelStorei(GL_PACK_ALIGNMENT,1);
        glReadPixels(x*s_pgpu_scale,y*s_pgpu_scale,width,height,GL_RGBA,GL_UNSIGNED_BYTE,rgba);
        pgpu_state_restore(&saved);
        for(size_t i=0;i<pixels;++i)memcpy(rgb+i*3,rgba+i*4,3);
        FILE *f=fopen(path,"wb");if(f) { ok=png_write_rgb(f,rgb,(uint32_t)width,(uint32_t)height);fclose(f); }
    }
    free(rgba);free(rgb);return ok;
}
int psx_presentation_gpu_test_versions(void) {
#ifndef PSX_NO_DEBUG_TOOLS
    GL_RT_SYNC("presentation_version_test");
    if(!pgpu_available())return 0;
    const uint16_t original=gr_vram_read(960,496);
    const uint16_t original_next=gr_vram_read(961,496);
    gr_vram_write(961,496,0x001F);
    gr_vram_write(960,496,0xFFFF);const uint64_t white=psx_presentation_gpu_snapshot();
    gr_vram_write(960,496,0x001F);const uint64_t red=psx_presentation_gpu_snapshot();
    int ok=white && red && white!=red;
    // Force cache turnover while two old versions remain retained.
    for(unsigned i=0;i<PGPU_VERSIONS+1 && ok;++i) {
        gr_vram_write(960,496,(uint16_t)(0x400+i));
        const uint64_t v=psx_presentation_gpu_snapshot();ok=v!=0;
        psx_presentation_gpu_release(v);
    }
    PsxPresentationMaterial material={0};material.flags=PSX_PRESENTATION_TEXTURED|PSX_PRESENTATION_RAW_TEXTURE;
    material.texpage=0x11F;material.semi=-1;material.clip[2]=1023;material.clip[3]=511;
    material.uv_limits[1]=material.uv_limits[3]=240;
    PsxPresentationTriangle triangle={0};triangle.flags=PSX_PRESENTATION_AFFINE_UV;
    triangle.vertices[0].x=10;triangle.vertices[0].y=10;
    triangle.vertices[1].x=40;triangle.vertices[1].y=10;
    triangle.vertices[2].x=10;triangle.vertices[2].y=40;
    for(unsigned i=0;i<3;++i)triangle.vertices[i].uv[1]=240;
    uint8_t a[4]={0},b[4]={0};material.texture_version=white;
    ok=ok && psx_presentation_gpu_render(&triangle,1,&material,1) &&
        psx_presentation_gpu_read_rgba(a,sizeof a,20,20,1,1);
    material.texture_version=red;
    ok=ok && psx_presentation_gpu_render(&triangle,1,&material,1) &&
        psx_presentation_gpu_read_rgba(b,sizeof b,20,20,1,1);
    ok=ok && a[0]>240 && a[1]>240 && a[2]>240 && b[0]>240 && b[1]<8 && b[2]<8;
    // Ordered opaque batching must preserve overlapping STP0/STP1 texels,
    // mask-set alpha and the strict fallback when any later draw reads masks.
    PsxPresentationTriangle overlap[4];PsxPresentationMaterial mixed[2]={material,material};
    mixed[0].texture_version=mixed[1].texture_version=white;
    mixed[0].uv_limits[0]=mixed[1].uv_limits[0]=0;
    mixed[0].uv_limits[2]=mixed[1].uv_limits[2]=1;
    mixed[1].flags|=PSX_PRESENTATION_MASK_SET;
    for(unsigned i=0;i<4;++i) {
        overlap[i]=triangle;overlap[i].resource=i/2;
        for(unsigned j=0;j<3;++j) {
            overlap[i].vertices[j].x+=i*2;overlap[i].vertices[j].uv[0]=(float)(i&1);
        }
    }
    uint8_t batched[48*40*4],strict[48*40*4];
    for(unsigned masks=0;masks<2 && ok;++masks) {
        if(masks)mixed[1].flags|=PSX_PRESENTATION_MASK_CHECK;
        ok=pgpu_render(overlap,4,mixed,2,0) && psx_presentation_gpu_read_rgba(batched,sizeof batched,8,8,48,40) &&
            pgpu_render(overlap,4,mixed,2,1) && psx_presentation_gpu_read_rgba(strict,sizeof strict,8,8,48,40) &&
            !memcmp(batched,strict,sizeof batched);
    }
    psx_presentation_gpu_release(white);psx_presentation_gpu_release(red);
    gr_vram_write(960,496,original);gr_vram_write(961,496,original_next);flush_cpu_upload();
    return ok;
#else
    return 0;
#endif
}
