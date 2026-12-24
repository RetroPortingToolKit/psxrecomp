/* gpu_vk_unlocked_thread.inc — PSX_X_VK_UNLOCKED_THREAD (OFF by default).
 *
 * Real unlocked presentation (120/240 Hz or a cap) without tying presents to
 * the guest vblank work. Included at the end of gpu_vk_renderer.c.
 *
 * Threads: E = emulation (guest, VRAM rendering, snapshot + the title's
 * prepare_live midpoint), P = the PSX_X_VK_PRESENT_THREAD present thread,
 * S = the sampler thread below.
 *
 * 1. E registers every interpolatable pair at its snapshot (presentation_gpu.inc
 *    calls vk_ut_snapshot_begin/end around snapshot + ready callback) with its
 *    window in pacer-deadline time [d0, d0 + 2P): d0 = the pacer deadline of the
 *    guest work that published the pair (display shows the old frame at d0, the
 *    midpoint at d0 + P, the new frame at d0 + 2P).
 * 2. S renders the samples for ALL display slots of the window right away
 *    (the title keeps only the latest pair: it is gone at the next snapshot,
 *    before the late slots are due), through the title's display-rate entry
 *    (psx_presentation_vk_prepare -> prepare_display_sample) under s_ut_pmx,
 *    into its own ring of colour images (vk_geometry_render routes S here).
 * 3. ~lead ms before a slot's display time S acquires a swapchain image,
 *    records the opaque present pass from the ring image, submits and queues
 *    the present to P at slot + lag (the PRESENT_THREAD lag, same as ON4).
 * 4. E skips its own present when its deadline lies inside a pair window S
 *    serves (ut_e_cover); otherwise it vetoes that window and presents itself.
 * Grid: compositor vblank (DwmGetCompositionTimingInfo) / DIV, presents aimed at
 * mid-refresh; or a free-running cap PSX_X_VK_UNLOCKED_THREAD_HZ. */

#include <stdatomic.h>

#define UT_RING_MAX 24
#define UT_FR 6
#define UT_SLOTS 64
#define UT_PAIRS 8
#define UT_MAXV 98304u   /* vertices per ring image (32768 triangles) */

typedef struct UtImg {
    VkGeometryImage color;
    VkFramebuffer fb;
    VkBuffer vbuf; VkDeviceMemory vmem; unsigned char *map;
    VkCommandBuffer cb; VkFence fence; int submitted;
    VkDescriptorSet ds[2];   /* present pass: nearest, linear */
    int busy;
} UtImg;

typedef struct UtPair {
    uint64_t seq, d0, period;   /* window [d0, d0 + 2*period), QPC deadline time */
    _Atomic int status;         /* 0 pending, 1 first sample rendered, -1 failed */
    _Atomic int veto;           /* E presents inside the window: S must not */
    _Atomic int crop_ok;
    int crop[4], linear, force43;
} UtPair;

typedef struct UtSlot { uint64_t tau, pair_seq; int img; } UtSlot;
typedef struct UtFrame { VkCommandBuffer cb; VkSemaphore acq; VkFence fence; int submitted; } UtFrame;

static int s_ut_env = -1;           /* -1 unread, 0 off, 1 requested */
static int s_ut_div = 1;            /* PSX_X_VK_UNLOCKED_THREAD_DIV: refreshes per present */
static double s_ut_cap_hz;          /* PSX_X_VK_UNLOCKED_THREAD_HZ: free-running cap, 0 = refresh grid */
static int s_ut_dwm = 1;            /* PSX_X_VK_UNLOCKED_THREAD_DWM=0: no compositor phase lock */
static double s_ut_lead_ms = 2.5;   /* PSX_X_VK_UNLOCKED_THREAD_LEAD_MS: present stage ahead of display */
static SDL_Thread *s_ut_thread;
static _Thread_local int t_ut_sampler;   /* 1 on the sampler thread */
static _Atomic int s_ut_quit, s_ut_blocked;
static SDL_mutex *s_ut_pmx;         /* title presentation: snapshot + ready (E) vs samples (S) */
static SDL_mutex *s_ut_scmx;        /* swapchain objects: S present stage vs E destroy/framebuffers */
static _Atomic uint64_t s_ut_gd, s_ut_gp;   /* guest deadline / period (QPC), from main.cpp */
static UtPair s_ut_pairs[UT_PAIRS];
static _Atomic uint64_t s_ut_seq;   /* latest registered pair, 0 = none */
/* S thread only */
static UtImg s_ut_img[UT_RING_MAX];
static int s_ut_nimg, s_ut_res_scale, s_ut_res_failed;
static VkGeometryImage s_ut_stencil;
static VkCommandPool s_ut_pool;
static VkDescriptorPool s_ut_dpool;
static UtFrame s_ut_fr[UT_FR];
static int s_ut_fr_i;
static UtSlot s_ut_slot[UT_SLOTS];
static int s_ut_nslot;
static int s_ut_cur_img = -1;
static uint64_t s_ut_out_version, s_ut_next_version = 1, s_ut_last_target;
static uint64_t s_ut_grid_ticks, s_ut_grid_phase, s_ut_dwm_at, s_ut_last_tau;
static int s_ut_dwm_ok;
static double s_ut_dwm_period_ms;
/* stats: S thread (plain) and E (atomic) */
static uint32_t st_bursts, st_samples, st_sample_fail, st_ring_full, st_aborted, st_late_render,
                st_presented, st_late, st_vetoed, st_nocrop, st_present_fail, st_acq_fail, st_fr_busy, st_order;
static uint32_t st_fail_skip, st_fail_prep;   /* diag: sample not attempted (blocked/superseded/vetoed) vs title returned 0 */
static double st_burst_max_ms, st_burst_sum_ms, st_sample_max_ms, st_phase_err_max_ms;
static uint32_t st_grid_snap, st_phase_n, st_dwm_bogus;
static double st_phase_err_sum_ms;
static _Atomic uint32_t st_pairs, st_pair_stale, st_e_skipped, st_e_veto_osd, st_e_veto_fail,
                        st_e_veto_crop, st_e_veto_other, st_e_wait_max_us;
static uint64_t st_cyc0;

static int ut_is_sampler_thread(void) { return t_ut_sampler; }
static uint64_t ut_output_version(void) { return s_ut_out_version; }
static uint64_t ut_ms_ticks(double ms) { return (uint64_t)(ms * (double)SDL_GetPerformanceFrequency() / 1000.0); }
static double ut_ticks_ms(uint64_t t) { return (double)t * 1000.0 / (double)SDL_GetPerformanceFrequency(); }

static void ut_read_env(void) {
    if (s_ut_env >= 0) return;
    const char *e = getenv("PSX_X_VK_UNLOCKED_THREAD");
    s_ut_env = e && e[0] && strcmp(e, "0") != 0;
    const char *d = getenv("PSX_X_VK_UNLOCKED_THREAD_DIV");
    if (d && d[0]) { s_ut_div = atoi(d); if (s_ut_div < 1) s_ut_div = 1; if (s_ut_div > 8) s_ut_div = 8; }
    const char *h = getenv("PSX_X_VK_UNLOCKED_THREAD_HZ");
    if (h && h[0]) { s_ut_cap_hz = atof(h); if (s_ut_cap_hz < 30.0 || s_ut_cap_hz > 1000.0) s_ut_cap_hz = 0.0; }
    const char *w = getenv("PSX_X_VK_UNLOCKED_THREAD_DWM");
    if (w && w[0] == '0') s_ut_dwm = 0;
    const char *l = getenv("PSX_X_VK_UNLOCKED_THREAD_LEAD_MS");
    if (l && l[0]) { s_ut_lead_ms = atof(l); if (s_ut_lead_ms < 0.5) s_ut_lead_ms = 0.5; if (s_ut_lead_ms > 8.0) s_ut_lead_ms = 8.0; }
    dp_read_env();
    const char *f = getenv("PSX_X_VK_FENCE_PACE");
    const int fence = f && f[0] && strcmp(f, "0") != 0;
    s_ut_ok = s_ut_env && s_dp_env > 0 && fence;
    if (s_ut_ok) {
        s_ut_pmx = SDL_CreateMutex();
        s_ut_scmx = SDL_CreateMutex();
        if (!s_ut_pmx || !s_ut_scmx) s_ut_ok = 0;
    }
    if (!s_ut_env)
        fprintf(stderr, "[x] PSX_X_VK_UNLOCKED_THREAD=OFF\n");
    else if (!s_ut_ok)
        fprintf(stderr, "[x] PSX_X_VK_UNLOCKED_THREAD=OFF (needs PSX_X_VK_PRESENT_THREAD=1 and PSX_X_VK_FENCE_PACE=1)\n");
    else
        fprintf(stderr, "[x] PSX_X_VK_UNLOCKED_THREAD=ON (sampler thread; grid %s, div %d, cap %.1f Hz, lead %.1f ms; "
                "swapchain +3 images)\n", s_ut_cap_hz > 0.0 ? "free-running cap" : s_ut_dwm ? "compositor vblank" : "refresh timer",
                s_ut_div, s_ut_cap_hz, s_ut_lead_ms);
    fflush(stderr);
}

int vk_renderer_ut_active(void) { ut_read_env(); return s_ut_ok; }

void vk_renderer_ut_note_guest_deadline(uint64_t deadline, uint64_t period_ticks) {
    atomic_store(&s_ut_gd, deadline);
    atomic_store(&s_ut_gp, period_ticks);
}

static void ut_sc_lock(void) { if (s_ut_scmx) SDL_LockMutex(s_ut_scmx); }
static void ut_sc_unlock(void) { if (s_ut_scmx) SDL_UnlockMutex(s_ut_scmx); }

/* ---- E side: title lock + pair registration (presentation_gpu.inc) ---- */
static int ut_thread_main(void *user);
void vk_ut_snapshot_begin(void) {
    ut_read_env();
    if (!s_ut_ok) return;
    SDL_LockMutex(s_ut_pmx);
    atomic_store(&s_ut_blocked, 0);   /* reset() finished before this snapshot */
}
void vk_ut_snapshot_end(int prepared) {
    if (!s_ut_ok) return;
    if (prepared) {
        const uint64_t gd = atomic_load(&s_ut_gd), gp = atomic_load(&s_ut_gp);
        const uint64_t now = SDL_GetPerformanceCounter();
        if (!gd || !gp || gd + 2 * gp < now) {
            atomic_fetch_add(&st_pair_stale, 1);   /* no wall pacing (turbo, loads): stay native */
        } else {
            const uint64_t seq = atomic_load(&s_ut_seq) + 1;
            UtPair *p = &s_ut_pairs[seq % UT_PAIRS];
            p->seq = seq; p->d0 = gd; p->period = gp;
            atomic_store(&p->status, 0); atomic_store(&p->veto, 0); atomic_store(&p->crop_ok, 0);
            atomic_store(&s_ut_seq, seq);
            atomic_fetch_add(&st_pairs, 1);
            if (!s_ut_thread && !atomic_load(&s_ut_quit)) {
                atomic_store(&s_ut_quit, 0);
                s_ut_thread = SDL_CreateThread(ut_thread_main, "psx-vk-sampler", NULL);
                if (!s_ut_thread) {
                    fprintf(stderr, "[x] PSX_X_VK_UNLOCKED_THREAD: thread creation failed -> OFF\n");
                    s_ut_ok = 0;
                }
            }
        }
    }
    SDL_UnlockMutex(s_ut_pmx);
}
/* psx_presentation_gpu_acquire (title reset/activate): S must not read the title
 * frames until the next snapshot; every registered window is dropped. */
void vk_ut_block(void) {
    if (!s_ut_ok || !s_ut_pmx) return;
    SDL_LockMutex(s_ut_pmx);
    atomic_store(&s_ut_blocked, 1);
    for (int i = 0; i < UT_PAIRS; i++) atomic_store(&s_ut_pairs[i].veto, 1);
    SDL_UnlockMutex(s_ut_pmx);
}
void vk_ut_title_lock(int lock) {
    if (!s_ut_ok || !s_ut_pmx) return;
    if (lock) SDL_LockMutex(s_ut_pmx); else SDL_UnlockMutex(s_ut_pmx);
}

/* The latest registered pair whose window holds deadline D (1 ms tolerance). */
static UtPair *ut_pair_at(uint64_t D) {
    const uint64_t seq = atomic_load(&s_ut_seq), tol = ut_ms_ticks(1.0);
    for (uint64_t s = seq; s && s + UT_PAIRS > seq; s--) {
        UtPair *p = &s_ut_pairs[s % UT_PAIRS];
        if (p->seq != s) continue;
        if (D + tol >= p->d0 && D + tol < p->d0 + 2 * p->period) return p;
    }
    return NULL;
}

static int vk_osd_any(void) {
    const uint32_t *px = NULL; int w = 0, h = 0;
    if (host_osd_image(&px, &w, &h) && px) return 1;
    px = NULL; if (host_osd_volume_image(&px, &w, &h) && px) return 1;
    px = NULL; if (psx_rewind_overlay_image(&px, &w, &h) && px) return 1;
    px = NULL; if (psx_host_menu_overlay_image(&px, &w, &h) && px) return 1;
    return 0;
}

/* Other E presents (FMV, wide, blank, extras): a window they fall in is E's. */
static void ut_e_veto_at(uint64_t D) {
    if (!s_ut_ok || !D) return;
    UtPair *p = ut_pair_at(D);
    if (p && !atomic_exchange(&p->veto, 1)) atomic_fetch_add(&st_e_veto_other, 1);
}

/* present_vram, after the frame's GPU work was submitted: 1 = S presents this
 * deadline (E skips its acquire/record/present). */
static int ut_e_cover(int dx, int dy, int w, int h, int linear, int force43) {
    if (!s_ut_ok || !s_ut_thread) return 0;
    const uint64_t D = s_dp_target_next;
    if (!D) return 0;
    UtPair *p = ut_pair_at(D);
    if (!p || atomic_load(&p->veto)) return 0;
    if (!s_dp_on || !s_dp_thread || force43 || vk_osd_any()) {
        if (!atomic_exchange(&p->veto, 1)) atomic_fetch_add(&st_e_veto_osd, 1);
        return 0;
    }
    if (atomic_load(&p->status) == 0) {   /* S renders the first sample right after the snapshot */
        const uint64_t t0 = SDL_GetPerformanceCounter(), lim = ut_ms_ticks(3.0);
        while (atomic_load(&p->status) == 0 && SDL_GetPerformanceCounter() - t0 < lim) psx_host_sleep_micros(100);
        const uint32_t us = (uint32_t)(ut_ticks_ms(SDL_GetPerformanceCounter() - t0) * 1000.0);
        if (us > atomic_load(&st_e_wait_max_us)) atomic_store(&st_e_wait_max_us, us);
    }
    if (atomic_load(&p->status) != 1) {
        if (!atomic_exchange(&p->veto, 1)) atomic_fetch_add(&st_e_veto_fail, 1);
        return 0;
    }
    if (!atomic_load(&p->crop_ok)) {
        /* The title's provider gives the pair's crop on a repeated display: ask it
         * now (display = the old frame, as at the midpoint vblank). */
        int sel[4] = {0};
        const int ok = s_geometry_provider && vk_renderer_geometry_wait(2000000ull) &&
            s_geometry_provider(s_geometry_provider_user, dx, dy, w, h, 1, sel) &&
            sel[0] >= 0 && sel[1] >= 0 && sel[2] == w && sel[3] == h &&
            sel[0] <= VRAM_W - w && sel[1] <= VRAM_H - h;
        if (!ok) {
            if (!atomic_exchange(&p->veto, 1)) atomic_fetch_add(&st_e_veto_crop, 1);
            return 0;
        }
        memcpy(p->crop, sel, sizeof sel);
        p->linear = linear; p->force43 = force43;
        atomic_store(&p->crop_ok, 1);
    }
    atomic_fetch_add(&st_e_skipped, 1);
    return 1;
}

/* ---- S side: resources ---- */
static void ut_destroy(void) {
    for (int i = 0; i < s_ut_nimg; i++) {
        UtImg *m = &s_ut_img[i];
        if (m->fb) p_vkDestroyFramebuffer(s_dev, m->fb, NULL);
        destroy_geometry_image(&m->color);
        if (m->map) p_vkUnmapMemory(s_dev, m->vmem);
        if (m->vbuf) p_vkDestroyBuffer(s_dev, m->vbuf, NULL);
        if (m->vmem) p_vkFreeMemory(s_dev, m->vmem, NULL);
        if (m->fence) p_vkDestroyFence(s_dev, m->fence, NULL);
    }
    memset(s_ut_img, 0, sizeof s_ut_img);
    s_ut_nimg = 0;
    destroy_geometry_image(&s_ut_stencil);
    memset(&s_ut_stencil, 0, sizeof s_ut_stencil);
    for (int i = 0; i < UT_FR; i++) {
        if (s_ut_fr[i].acq) p_vkDestroySemaphore(s_dev, s_ut_fr[i].acq, NULL);
        if (s_ut_fr[i].fence) p_vkDestroyFence(s_dev, s_ut_fr[i].fence, NULL);
    }
    memset(s_ut_fr, 0, sizeof s_ut_fr);
    if (s_ut_dpool) p_vkDestroyDescriptorPool(s_dev, s_ut_dpool, NULL);
    if (s_ut_pool) p_vkDestroyCommandPool(s_dev, s_ut_pool, NULL);
    s_ut_dpool = VK_NULL_HANDLE; s_ut_pool = VK_NULL_HANDLE;
    s_ut_res_scale = 0;
}

static int ut_ring_size(void) {
    const uint64_t gp = atomic_load(&s_ut_gp);
    if (!s_ut_grid_ticks || !gp) return 12;
    const int per_pair = (int)((2 * gp) / s_ut_grid_ticks) + 2;
    int n = 2 * per_pair + 2;
    if (n < 6) n = 6;
    if (n > UT_RING_MAX) n = UT_RING_MAX;
    return n;
}

static int ut_resources(void) {
    if (s_ut_res_failed) return 0;
    if (s_ut_res_scale == s_scale && s_ut_nimg) return 1;
    if (!s_ctx_ok || !s_ready || !s_pp_pl || !s_pp_dsl || !s_pp_near || !s_pp_lin) return 0;   /* E presents first */
    if (s_ut_nimg) {   /* scale changed: rebuild when our work is done */
        for (int i = 0; i < s_ut_nimg; i++)
            if (s_ut_img[i].submitted) p_vkWaitForFences(s_dev, 1, &s_ut_img[i].fence, VK_TRUE, 100000000ull);
        for (int i = 0; i < UT_FR; i++)
            if (s_ut_fr[i].submitted) p_vkWaitForFences(s_dev, 1, &s_ut_fr[i].fence, VK_TRUE, 100000000ull);
        ut_destroy();
    }
    const int n = ut_ring_size();
    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = s_qfam;
    if (p_vkCreateCommandPool(s_dev, &pi, NULL, &s_ut_pool) != VK_SUCCESS) goto fail;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (uint32_t)(2 * n) };
    VkDescriptorPoolCreateInfo dci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
    dci.maxSets = (uint32_t)(2 * n); dci.poolSizeCount = 1; dci.pPoolSizes = &ps;
    if (p_vkCreateDescriptorPool(s_dev, &dci, NULL, &s_ut_dpool) != VK_SUCCESS) goto fail;
    if (!create_geometry_image(&s_ut_stencil, s_ds_format, s_scale,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, DS_ASPECT)) goto fail;
    for (int i = 0; i < n; i++) {
        UtImg *m = &s_ut_img[i];
        s_ut_nimg = i + 1;
        if (!create_geometry_image(&m->color, VK_FORMAT_R8G8B8A8_UNORM, s_scale,
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT)) goto fail;
        VkImageView views[] = { m->color.view, s_ut_stencil.view };
        VkFramebufferCreateInfo fi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
        fi.renderPass = s_rpass; fi.attachmentCount = 2; fi.pAttachments = views;
        fi.width = VRAM_W * s_scale; fi.height = VRAM_H * s_scale; fi.layers = 1;
        if (p_vkCreateFramebuffer(s_dev, &fi, NULL, &m->fb) != VK_SUCCESS) goto fail;
        void *map = NULL;
        if (!create_buffer_mapped((VkDeviceSize)UT_MAXV * (sizeof(Vert) + sizeof(TexVert)), &m->vbuf, &m->vmem, &map)) goto fail;
        m->map = map;
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = s_ut_pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
        if (p_vkAllocateCommandBuffers(s_dev, &ai, &m->cb) != VK_SUCCESS) goto fail;
        VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (p_vkCreateFence(s_dev, &fc, NULL, &m->fence) != VK_SUCCESS) goto fail;
        for (int k = 0; k < 2; k++) {
            VkDescriptorSetAllocateInfo da = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
            da.descriptorPool = s_ut_dpool; da.descriptorSetCount = 1; da.pSetLayouts = &s_pp_dsl;
            if (p_vkAllocateDescriptorSets(s_dev, &da, &m->ds[k]) != VK_SUCCESS) goto fail;
            VkDescriptorImageInfo ii = { k ? s_pp_lin : s_pp_near, m->color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            wr.dstSet = m->ds[k]; wr.dstBinding = 0; wr.descriptorCount = 1;
            wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; wr.pImageInfo = &ii;
            p_vkUpdateDescriptorSets(s_dev, 1, &wr, 0, NULL);
        }
    }
    for (int i = 0; i < UT_FR; i++) {
        VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = s_ut_pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
        if (p_vkAllocateCommandBuffers(s_dev, &ai, &s_ut_fr[i].cb) != VK_SUCCESS) goto fail;
        VkSemaphoreCreateInfo si = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        if (p_vkCreateSemaphore(s_dev, &si, NULL, &s_ut_fr[i].acq) != VK_SUCCESS) goto fail;
        VkFenceCreateInfo fc = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        if (p_vkCreateFence(s_dev, &fc, NULL, &s_ut_fr[i].fence) != VK_SUCCESS) goto fail;
    }
    s_ut_res_scale = s_scale;
    fprintf(stderr, "[ut] resources: ring %d images %dx%d (scale %d), %u vertices each\n",
            n, VRAM_W * s_scale, VRAM_H * s_scale, s_scale, UT_MAXV);
    fflush(stderr);
    return 1;
fail:
    fprintf(stderr, "[ut] resource creation failed -> sampler disabled\n");
    fflush(stderr);
    ut_destroy();
    s_ut_res_failed = 1;
    return 0;
}

static int ut_img_alloc(void) {
    for (int i = 0; i < s_ut_nimg; i++)
        if (!s_ut_img[i].busy) { s_ut_img[i].busy = 1; return i; }
    return -1;
}

/* vk_geometry_render on the S thread (title code, s_ut_pmx held). */
static int ut_geometry_render(const PsxPresentationTriangle *tri, uint32_t count,
                              const PsxPresentationMaterial *mat, uint32_t materials) {
    if (s_ut_cur_img < 0 || s_ut_res_scale != s_scale) return 0;
    UtImg *m = &s_ut_img[s_ut_cur_img];
    if (m->submitted) {
        if (p_vkWaitForFences(s_dev, 1, &m->fence, VK_TRUE, 50000000ull) != VK_SUCCESS) return 0;
        m->submitted = 0;
    }
    const VkGeomTarget t = { &m->color, &s_ut_stencil, m->fb, m->vbuf, m->map, UT_MAXV, 1 };
    int any_mask_check = 0;
    if (!geometry_validate(&t, tri, count, mat, materials, &any_mask_check)) return 0;
    p_vkResetCommandBuffer(m->cb, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    p_vkBeginCommandBuffer(m->cb, &bi);
    geometry_record(m->cb, &t, tri, count, mat, any_mask_check);
    if (p_vkEndCommandBuffer(m->cb) != VK_SUCCESS) return 0;
    p_vkResetFences(s_dev, 1, &m->fence);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1; si.pCommandBuffers = &m->cb;
    if (p_vkQueueSubmit(s_queue, 1, &si, m->fence) != VK_SUCCESS) return 0;
    m->submitted = 1;
    s_ut_out_version = s_ut_next_version++;
    return 1;
}

/* ---- S side: grid ---- */
static uint64_t ut_lag_ticks(void) { return ut_ms_ticks(s_dp_lag_ms); }

static void ut_grid_update(uint64_t now) {
    const uint64_t freq = SDL_GetPerformanceFrequency();
    if (s_ut_cap_hz > 0.0) {
        s_ut_grid_ticks = (uint64_t)((double)freq / s_ut_cap_hz);
        if (!s_ut_grid_phase) s_ut_grid_phase = now;
        return;
    }
    if (s_ut_dwm && now - s_ut_dwm_at > freq / 2) {
        uint64_t vb = 0, per = 0;
        s_ut_dwm_at = now;
        /* The compositor sometimes reports a bogus period (2.09 / 2.86 ms seen on the
         * 240 Hz panel): use a reading only when it is within 0.5% of the panel rate. */
        const double nominal = s_vk_refresh_hz > 0.0 ? (double)freq / s_vk_refresh_hz : 0.0;
        const int got = psx_host_vblank_info(&vb, &per);
        const int sane = got && nominal > 0.0 && fabs((double)per - nominal) < nominal * 0.005;
        if (got && !sane) st_dwm_bogus++;
        if (sane) s_ut_dwm_ok = 1;
        if (sane) {
            s_ut_dwm_period_ms = ut_ticks_ms(per);
            s_ut_grid_ticks = per * (uint64_t)s_ut_div;
            /* display target = vblank + half a refresh; deadline time = display - lag */
            s_ut_grid_phase = vb + per / 2 - ut_lag_ticks();
            return;
        }
    }
    if (s_ut_dwm_ok) return;
    const double hz = s_vk_refresh_hz > 0.0 ? s_vk_refresh_hz : 60.0;
    s_ut_grid_ticks = (uint64_t)((double)freq / hz) * (uint64_t)s_ut_div;
    if (!s_ut_grid_phase) s_ut_grid_phase = now;
}

/* First grid point >= t (deadline time). The lag may have moved since the phase
 * was taken: the phase is re-based on the current lag. */
static uint64_t ut_grid_first(uint64_t t) {
    const uint64_t g = s_ut_grid_ticks ? s_ut_grid_ticks : 1;
    const int64_t diff = (int64_t)(t - s_ut_grid_phase);
    const int64_t n = diff >= 0 ? (diff + (int64_t)g - 1) / (int64_t)g : -((-diff) / (int64_t)g);
    return s_ut_grid_phase + (uint64_t)(n * (int64_t)g);
}

/* First slot of a window starting at d0. The grid continues from the last
 * scheduled slot (constant spacing across pairs; the compositor phase is read
 * again every 0.5 s and is jittery), pulled toward the compositor phase by at
 * most 1/32 refresh per pair. A fresh start (no recent slot) snaps to it. */
static uint64_t ut_slot_first(uint64_t d0) {
    const uint64_t g = s_ut_grid_ticks ? s_ut_grid_ticks : 1;
    const uint64_t last = s_ut_last_tau;
    if (!last || d0 > last + 4 * g || last > d0 + 4 * g) {
        st_grid_snap++;
        return ut_grid_first(d0);
    }
    uint64_t tau = last >= d0 ? last - ((last - d0) / g) * g : last + ((d0 - last + g - 1) / g) * g;
    /* signed distance to the compositor grid, in (-g/2, g/2] */
    int64_t e = (int64_t)((tau - s_ut_grid_phase) % g);
    if (e > (int64_t)g / 2) e -= (int64_t)g;
    const double ems = ut_ticks_ms((uint64_t)(e < 0 ? -e : e));
    if (ems > st_phase_err_max_ms) st_phase_err_max_ms = ems;
    const int64_t lim = (int64_t)g / 32;
    if (e > lim) e = lim;
    if (e < -lim) e = -lim;
    st_phase_err_sum_ms += ut_ticks_ms((uint64_t)(e < 0 ? -e : e)); st_phase_n++;
    /* the pull may move the first slot a little before d0 (alpha clamps to 0):
     * stepping a whole slot forward would leave a 2-refresh gap */
    return (uint64_t)((int64_t)tau - e);
}

/* ---- S side: present stage ---- */

/* ---- diag: PSX_X_VK_UT_DUMP=<dir> (OFF by default) + live key PSX_X_VK_UT_DUMP=<n> ----
 * Captures the next n S presents (n <= 480) exactly as presented: the pair crop of
 * the ring image, downscaled to 2x native (1x when the crop is wider than 368 px),
 * blitted + copied into host memory inside each present command buffer (no CPU
 * stall while capturing). When the n-th present is submitted S waits for its
 * frames and writes <dir>\ut<burst>_<k>.ppm plus <dir>\ut<burst>.csv
 * (k, tau/target/d0 ms since the first frame, pair seq, alpha, w, h). Writing stalls
 * S for a moment (E presents natively meanwhile); diag only. */
#define UT_DUMP_MAX 480
#define UT_DUMP_W 736
#define UT_DUMP_H 512
typedef struct { uint64_t tau, target, d0, period, seq; int w, h, cx, cy; } UtDumpRec;
static int s_ut_dump_env = -1;
static char s_ut_dump_dir[512];
static _Atomic int s_ut_dump_req;
static int s_ut_dump_n, s_ut_dump_k, s_ut_dump_burst;
static VkImage s_ut_dimg[UT_FR];
static VkDeviceMemory s_ut_dimem[UT_FR];
static VkImageLayout s_ut_dlayout[UT_FR];
static VkBuffer s_ut_dbuf;
static VkDeviceMemory s_ut_dmem;
static unsigned char *s_ut_dmap;
static UtDumpRec *s_ut_drec;

static void ut_dump_read_env(void) {
    if (s_ut_dump_env >= 0) return;
    const char *d = getenv("PSX_X_VK_UT_DUMP");
    s_ut_dump_env = d && d[0] && strcmp(d, "0") != 0 && strlen(d) < sizeof s_ut_dump_dir - 32;
    if (s_ut_dump_env) strcpy(s_ut_dump_dir, d);
    fprintf(stderr, "[ut-dump] PSX_X_VK_UT_DUMP %s%s%s (diag; live key PSX_X_VK_UT_DUMP=<frames>)\n",
            s_ut_dump_env ? "ON dir=" : "OFF", s_ut_dump_env ? s_ut_dump_dir : "", "");
    fflush(stderr);
}

int vk_renderer_ut_dump_request(int n, char *msg, size_t cap) {
    ut_dump_read_env();
    if (!s_ut_dump_env) { snprintf(msg, cap, "PSX_X_VK_UT_DUMP not set (no directory)"); return 0; }
    if (n < 0) return -1;
    if (n > UT_DUMP_MAX) n = UT_DUMP_MAX;
    atomic_store(&s_ut_dump_req, n);
    snprintf(msg, cap, "capturing the next %d sampler presents to %s", n, s_ut_dump_dir);
    return 0;
}

static void ut_dump_free(void) {
    for (int i = 0; i < UT_FR; i++) {
        if (s_ut_dimg[i]) p_vkDestroyImage(s_dev, s_ut_dimg[i], NULL);
        if (s_ut_dimem[i]) p_vkFreeMemory(s_dev, s_ut_dimem[i], NULL);
        s_ut_dimg[i] = VK_NULL_HANDLE; s_ut_dimem[i] = VK_NULL_HANDLE;
    }
    if (s_ut_dmap) p_vkUnmapMemory(s_dev, s_ut_dmem);
    if (s_ut_dbuf) p_vkDestroyBuffer(s_dev, s_ut_dbuf, NULL);
    if (s_ut_dmem) p_vkFreeMemory(s_dev, s_ut_dmem, NULL);
    s_ut_dbuf = VK_NULL_HANDLE; s_ut_dmem = VK_NULL_HANDLE; s_ut_dmap = NULL;
    free(s_ut_drec); s_ut_drec = NULL;
    s_ut_dump_n = s_ut_dump_k = 0;
}

static int ut_dump_alloc(int n) {
    const VkDeviceSize slot = (VkDeviceSize)UT_DUMP_W * UT_DUMP_H * 4;
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
    bci.size = slot * (VkDeviceSize)n; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (p_vkCreateBuffer(s_dev, &bci, NULL, &s_ut_dbuf) != VK_SUCCESS) { s_ut_dbuf = VK_NULL_HANDLE; goto fail; }
    VkMemoryRequirements req; p_vkGetBufferMemoryRequirements(s_dev, s_ut_dbuf, &req);
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mi.allocationSize = req.size;
    mi.memoryTypeIndex = find_mem_type(req.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mi.memoryTypeIndex == UINT32_MAX || p_vkAllocateMemory(s_dev, &mi, NULL, &s_ut_dmem) != VK_SUCCESS) {
        s_ut_dmem = VK_NULL_HANDLE; goto fail;
    }
    p_vkBindBufferMemory(s_dev, s_ut_dbuf, s_ut_dmem, 0);
    void *map = NULL;
    if (p_vkMapMemory(s_dev, s_ut_dmem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS) goto fail;
    s_ut_dmap = (unsigned char *)map;
    for (int i = 0; i < UT_FR; i++) {
        VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
        ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.extent.width = UT_DUMP_W; ci.extent.height = UT_DUMP_H; ci.extent.depth = 1;
        ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (p_vkCreateImage(s_dev, &ci, NULL, &s_ut_dimg[i]) != VK_SUCCESS) { s_ut_dimg[i] = VK_NULL_HANDLE; goto fail; }
        VkMemoryRequirements ir; p_vkGetImageMemoryRequirements(s_dev, s_ut_dimg[i], &ir);
        VkMemoryAllocateInfo im = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        im.allocationSize = ir.size;
        im.memoryTypeIndex = find_mem_type(ir.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (im.memoryTypeIndex == UINT32_MAX || p_vkAllocateMemory(s_dev, &im, NULL, &s_ut_dimem[i]) != VK_SUCCESS) {
            s_ut_dimem[i] = VK_NULL_HANDLE; goto fail;
        }
        p_vkBindImageMemory(s_dev, s_ut_dimg[i], s_ut_dimem[i], 0);
        s_ut_dlayout[i] = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    s_ut_drec = (UtDumpRec *)calloc((size_t)n, sizeof *s_ut_drec);
    if (!s_ut_drec) goto fail;
    s_ut_dump_n = n; s_ut_dump_k = 0;
    return 1;
fail:
    fprintf(stderr, "[ut-dump] allocation of %d frames failed\n", n);
    fflush(stderr);
    ut_dump_free();
    return 0;
}

/* Inside ut_present_slot's command buffer, before the present pass. */
static void ut_dump_record(VkCommandBuffer cb, UtImg *m, const UtPair *p, const UtSlot *sl, uint64_t target) {
    if (!s_ut_dump_n) {
        const int req = atomic_exchange(&s_ut_dump_req, 0);
        if (req <= 0 || !ut_dump_alloc(req)) return;
    }
    if (s_ut_dump_k >= s_ut_dump_n) return;
    const int *c = p->crop;
    const int ds = (c[2] * 2 <= UT_DUMP_W && c[3] * 2 <= UT_DUMP_H) ? 2 : 1;
    const int w = c[2] * ds > UT_DUMP_W ? UT_DUMP_W : c[2] * ds, h = c[3] * ds > UT_DUMP_H ? UT_DUMP_H : c[3] * ds;
    const int sc = s_ut_res_scale, fr = s_ut_fr_i;
    img_to(cb, m->color.image, &m->color.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    img_to(cb, s_ut_dimg[fr], &s_ut_dlayout[fr], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b = {0};
    b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; b.srcSubresource.layerCount = 1;
    b.dstSubresource = b.srcSubresource;
    b.srcOffsets[0] = (VkOffset3D){ c[0] * sc, c[1] * sc, 0 };
    b.srcOffsets[1] = (VkOffset3D){ (c[0] + c[2]) * sc, (c[1] + c[3]) * sc, 1 };
    b.dstOffsets[1] = (VkOffset3D){ w, h, 1 };
    p_vkCmdBlitImage(cb, m->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_ut_dimg[fr],
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    img_to(cb, m->color.image, &m->color.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    img_to(cb, s_ut_dimg[fr], &s_ut_dlayout[fr], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy = {0};
    copy.bufferOffset = (VkDeviceSize)s_ut_dump_k * UT_DUMP_W * UT_DUMP_H * 4;
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; copy.imageSubresource.layerCount = 1;
    copy.imageExtent = (VkExtent3D){ (uint32_t)w, (uint32_t)h, 1 };
    p_vkCmdCopyImageToBuffer(cb, s_ut_dimg[fr], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s_ut_dbuf, 1, &copy);
    VkBufferMemoryBarrier vis = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
    vis.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; vis.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vis.srcQueueFamilyIndex = vis.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    vis.buffer = s_ut_dbuf; vis.offset = copy.bufferOffset; vis.size = (VkDeviceSize)UT_DUMP_W * UT_DUMP_H * 4;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &vis, 0, NULL);
    UtDumpRec *r = &s_ut_drec[s_ut_dump_k++];
    r->tau = sl->tau; r->target = target; r->d0 = p->d0; r->period = p->period; r->seq = p->seq; r->w = w; r->h = h; r->cx = c[0]; r->cy = c[1];
}

/* After the n-th capture was submitted: wait, write, free. */
static void ut_dump_finish(void) {
    if (!s_ut_dump_n || s_ut_dump_k < s_ut_dump_n) return;
    for (int i = 0; i < UT_FR; i++)
        if (s_ut_fr[i].submitted) p_vkWaitForFences(s_dev, 1, &s_ut_fr[i].fence, VK_TRUE, 1000000000ull);
    const uint64_t t0 = SDL_GetPerformanceCounter();
    char path[600];
    snprintf(path, sizeof path, "%s/ut%02d.csv", s_ut_dump_dir, s_ut_dump_burst);
    FILE *idx = fopen(path, "w");
    if (idx) fprintf(idx, "k,tau_ms,target_ms,d0_ms,period_ms,seq,alpha,w,h,crop_x,crop_y\n");
    const uint64_t base = s_ut_drec[0].tau;
    int written = 0;
    unsigned char *row = (unsigned char *)malloc((size_t)UT_DUMP_W * 3);
    for (int k = 0; k < s_ut_dump_n && row; k++) {
        const UtDumpRec *r = &s_ut_drec[k];
        const double alpha = r->tau > r->d0 ? (double)(r->tau - r->d0) / (double)(2 * r->period) : 0.0;
        if (idx) fprintf(idx, "%d,%.3f,%.3f,%.3f,%.3f,%llu,%.4f,%d,%d,%d,%d\n", k, ut_ticks_ms(r->tau - base),
                         ut_ticks_ms(r->target - base), r->d0 >= base ? ut_ticks_ms(r->d0 - base) : -ut_ticks_ms(base - r->d0),
                         ut_ticks_ms(r->period), (unsigned long long)r->seq, alpha, r->w, r->h, r->cx, r->cy);
        snprintf(path, sizeof path, "%s/ut%02d_%03d.ppm", s_ut_dump_dir, s_ut_dump_burst, k);
        FILE *f = fopen(path, "wb");
        if (!f) continue;
        fprintf(f, "P6\n%d %d\n255\n", r->w, r->h);
        const unsigned char *src = s_ut_dmap + (size_t)k * UT_DUMP_W * UT_DUMP_H * 4;
        for (int y = 0; y < r->h; y++) {
            for (int x = 0; x < r->w; x++) {
                row[x * 3] = src[((size_t)y * r->w + x) * 4];
                row[x * 3 + 1] = src[((size_t)y * r->w + x) * 4 + 1];
                row[x * 3 + 2] = src[((size_t)y * r->w + x) * 4 + 2];
            }
            fwrite(row, 1, (size_t)r->w * 3, f);
        }
        fclose(f);
        written++;
    }
    free(row);
    if (idx) fclose(idx);
    fprintf(stderr, "[ut-dump] burst %d: %d/%d frames written to %s in %.0f ms\n", s_ut_dump_burst, written,
            s_ut_dump_n, s_ut_dump_dir, ut_ticks_ms(SDL_GetPerformanceCounter() - t0));
    fflush(stderr);
    s_ut_dump_burst++;
    ut_dump_free();
}

static int ut_present_slot(const UtSlot *sl, const UtPair *p, uint64_t target) {
    int ok = 0;
    SDL_LockMutex(s_ut_scmx);
    if (!s_swapchain || !s_pp_pipe || !s_pp_rp || !s_dp_thread || !s_dp_on) goto out;
    UtFrame *f = &s_ut_fr[s_ut_fr_i];
    if (f->submitted) {
        if (p_vkWaitForFences(s_dev, 1, &f->fence, VK_TRUE, 2000000ull) != VK_SUCCESS) { st_fr_busy++; goto out; }
        f->submitted = 0;
    }
    uint32_t idx = 0;
    const VkResult r = p_vkAcquireNextImageKHR(s_dev, s_swapchain, 2000000ull, f->acq, VK_NULL_HANDLE, &idx);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) { st_acq_fail++; goto out; }
    VkFramebuffer fb = pp_framebuffer(idx);
    UtImg *m = &s_ut_img[sl->img];
    VkCommandBuffer cb = f->cb;
    p_vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    p_vkBeginCommandBuffer(cb, &bi);
    VkImage sc = s_sc_images[idx];
    if (fb && s_ut_dump_env > 0) ut_dump_record(cb, m, p, sl, target);   /* diag PSX_X_VK_UT_DUMP */
    if (fb) {
        VkOffset3D dst[2];
        letterbox((int)s_sc_extent.width, (int)s_sc_extent.height,
                  p->force43 ? s_base_num : s_aspect_num, p->force43 ? s_base_den : s_aspect_den,
                  p->crop[2], p->crop[3], dst);
        VkClearValue clear = {0};
        clear.color.float32[3] = 1.0f;
        VkRenderPassBeginInfo rb = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        rb.renderPass = s_pp_rp; rb.framebuffer = fb;
        rb.renderArea.extent = s_sc_extent;
        rb.clearValueCount = 1; rb.pClearValues = &clear;
        p_vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport view = { (float)dst[0].x, (float)dst[0].y,
                            (float)(dst[1].x - dst[0].x), (float)(dst[1].y - dst[0].y), 0.0f, 1.0f };
        VkRect2D sci = { { dst[0].x, dst[0].y },
                         { (uint32_t)(dst[1].x - dst[0].x), (uint32_t)(dst[1].y - dst[0].y) } };
        p_vkCmdSetViewport(cb, 0, 1, &view);
        p_vkCmdSetScissor(cb, 0, 1, &sci);
        p_vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pp_pipe);
        p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pp_pl, 0, 1, &m->ds[p->linear ? 1 : 0], 0, NULL);
        const int *c = p->crop;
        PresentPush pc = { { c[0] / (float)VRAM_W, c[1] / (float)VRAM_H,
                             (c[0] + c[2]) / (float)VRAM_W, (c[1] + c[3]) / (float)VRAM_H } };
        p_vkCmdPushConstants(cb, s_pp_pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        p_vkCmdDraw(cb, 3, 1, 0, 0);
        p_vkCmdEndRenderPass(cb);   /* leaves the image TRANSFER_DST_OPTIMAL */
    } else {
        /* no framebuffer: present black rather than leave the image acquired */
        img_barrier(cb, sc, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        sc_clear_black(cb, sc);
        st_present_fail++;
    }
    img_barrier(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    p_vkEndCommandBuffer(cb);
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.waitSemaphoreCount = 1; si.pWaitSemaphores = &f->acq; si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    si.signalSemaphoreCount = 1; si.pSignalSemaphores = &s_sem_present[idx];
    p_vkResetFences(s_dev, 1, &f->fence);
    p_vkQueueSubmit(s_queue, 1, &si, f->fence);
    f->submitted = 1;
    s_ut_fr_i = (s_ut_fr_i + 1) % UT_FR;
    DpItem it;
    it.sc = s_swapchain; it.sem = s_sem_present[idx]; it.img = idx; it.kind = 3; it.target = target;
    dp_enqueue(&it);
    ok = fb != VK_NULL_HANDLE;
out:
    SDL_UnlockMutex(s_ut_scmx);
    return ok;
}

static void ut_slot_pop(int i) {
    if (s_ut_slot[i].img >= 0) s_ut_img[s_ut_slot[i].img].busy = 0;
    memmove(&s_ut_slot[i], &s_ut_slot[i + 1], sizeof(UtSlot) * (size_t)(s_ut_nslot - i - 1));
    s_ut_nslot--;
}

static UtPair *ut_pair_seq(uint64_t seq) {
    UtPair *p = &s_ut_pairs[seq % UT_PAIRS];
    return p->seq == seq ? p : NULL;
}

/* Present every slot whose stage time has come. */
static void ut_service(void) {
    const uint64_t lead = ut_ms_ticks(s_ut_lead_ms), late = ut_ms_ticks(0.3);
    while (s_ut_nslot > 0) {
        const uint64_t now = SDL_GetPerformanceCounter(), lag = ut_lag_ticks();
        UtSlot *sl = &s_ut_slot[0];
        const uint64_t target = sl->tau + lag;
        if (target > now + lead) break;
        UtPair *p = ut_pair_seq(sl->pair_seq);
        if (!p || atomic_load(&p->veto)) st_vetoed++;
        else if (!atomic_load(&p->crop_ok)) {
            if (target > now + late) break;   /* E has not reached its present yet */
            st_nocrop++;
        } else if (target < now + late) st_late++;
        else if (target <= s_ut_last_target) st_order++;
        else if (ut_present_slot(sl, p, target)) { st_presented++; s_ut_last_target = target; }
        else st_present_fail++;
        ut_slot_pop(0);
        if (s_ut_dump_n) ut_dump_finish();
    }
}

static void ut_report(void) {
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("PSX_RUNTIME_PERF_DIAG"); enabled = e && e[0] == '1'; }
    if (!enabled) return;
    static uint64_t win;
    const uint64_t now = SDL_GetTicks();
    if (!win) { win = now; st_cyc0 = diag_thread_cycles(); }
    if (now - win < 5000) return;
    const double secs = (now - win) / 1000.0;
    const uint64_t cyc = diag_thread_cycles();
    fprintf(stderr, "[ut] t=%.1fs grid=%.3fms dwm=%d(%.4fms) phase_err avg/max=%.3f/%.3fms dwm_bogus=%u snaps=%u lag=%.2fms pairs=%u stale=%u bursts=%u samples=%u fail=%u "
            "ring_full=%u aborted=%u late_render=%u burst avg/max=%.2f/%.2fms sample_max=%.2fms | presented=%u (%.1f/s) "
            "late=%u vetoed=%u nocrop=%u present_fail=%u acq_fail=%u fr_busy=%u order=%u | E skipped=%u veto osd=%u fail=%u "
            "crop=%u other=%u wait_max=%.2fms | S cpu=%.0fMcyc/s | fail_skip=%u fail_prep=%u prep_avail=%d\n",
            now / 1000.0, ut_ticks_ms(s_ut_grid_ticks), s_ut_dwm_ok, s_ut_dwm_period_ms, st_phase_n ? st_phase_err_sum_ms / st_phase_n : 0.0, st_phase_err_max_ms, st_dwm_bogus, st_grid_snap, s_dp_lag_ms,
            (unsigned)atomic_exchange(&st_pairs, 0), (unsigned)atomic_exchange(&st_pair_stale, 0), st_bursts, st_samples,
            st_sample_fail, st_ring_full, st_aborted, st_late_render, st_bursts ? st_burst_sum_ms / st_bursts : 0.0,
            st_burst_max_ms, st_sample_max_ms, st_presented, st_presented / secs, st_late, st_vetoed, st_nocrop,
            st_present_fail, st_acq_fail, st_fr_busy, st_order,
            (unsigned)atomic_exchange(&st_e_skipped, 0), (unsigned)atomic_exchange(&st_e_veto_osd, 0),
            (unsigned)atomic_exchange(&st_e_veto_fail, 0), (unsigned)atomic_exchange(&st_e_veto_crop, 0),
            (unsigned)atomic_exchange(&st_e_veto_other, 0), atomic_exchange(&st_e_wait_max_us, 0) / 1000.0,
            (double)(cyc - st_cyc0) / 1e6 / secs, st_fail_skip, st_fail_prep, psx_presentation_vk_available());
    fflush(stderr);
    st_fail_skip = st_fail_prep = 0;
    st_bursts = st_samples = st_sample_fail = st_ring_full = st_aborted = st_late_render = 0;
    st_presented = st_late = st_vetoed = st_nocrop = st_present_fail = st_acq_fail = st_fr_busy = st_order = 0;
    st_burst_max_ms = st_burst_sum_ms = st_sample_max_ms = st_phase_err_max_ms = 0.0;
    st_grid_snap = st_phase_n = st_dwm_bogus = 0; st_phase_err_sum_ms = 0.0;
    st_cyc0 = cyc;
    win = now;
}

static void ut_burst(uint64_t seq) {
    UtPair *p = ut_pair_seq(seq);
    if (!p) return;
    const uint64_t d0 = p->d0, span = 2 * p->period, t0 = SDL_GetPerformanceCounter();
    ut_grid_update(t0);
    if (!ut_resources()) { atomic_store(&p->status, -1); return; }
    /* slots of older pairs at/after this window's start are superseded */
    for (int i = s_ut_nslot - 1; i >= 0; i--)
        if (s_ut_slot[i].tau >= d0) ut_slot_pop(i);
    st_bursts++;
    int first = 1;
    const uint64_t margin = ut_ms_ticks(0.5);
    for (uint64_t tau = ut_slot_first(d0); tau < d0 + span; tau += s_ut_grid_ticks) {
        ut_service();
        if (atomic_load(&s_ut_seq) != seq) { st_aborted++; break; }
        if (tau + ut_lag_ticks() <= SDL_GetPerformanceCounter() + margin) { st_late_render++; continue; }
        if (s_ut_nslot >= UT_SLOTS) { st_ring_full++; break; }
        const int ii = ut_img_alloc();
        if (ii < 0) { st_ring_full++; continue; }
        const double alpha = tau > d0 ? (double)(tau - d0) / (double)span : 0.0;
        const uint64_t s0 = SDL_GetPerformanceCounter();
        uint64_t v = 0;
        SDL_LockMutex(s_ut_pmx);
        if (!atomic_load(&s_ut_blocked) && atomic_load(&s_ut_seq) == seq && !atomic_load(&p->veto)) {
            s_ut_cur_img = ii;
            v = psx_presentation_vk_prepare(alpha);
            s_ut_cur_img = -1;
            if (!v) st_fail_prep++;
        } else st_fail_skip++;
        SDL_UnlockMutex(s_ut_pmx);
        const double sms = ut_ticks_ms(SDL_GetPerformanceCounter() - s0);
        if (sms > st_sample_max_ms) st_sample_max_ms = sms;
        if (!v) {
            s_ut_img[ii].busy = 0;
            st_sample_fail++;
            if (first) break;
            continue;
        }
        st_samples++;
        if (first) { atomic_store(&p->status, 1); first = 0; }
        UtSlot *sl = &s_ut_slot[s_ut_nslot++];
        sl->tau = tau; sl->pair_seq = seq; sl->img = ii;
        s_ut_last_tau = tau;
    }
    if (first) atomic_store(&p->status, -1);
    const double ms = ut_ticks_ms(SDL_GetPerformanceCounter() - t0);
    st_burst_sum_ms += ms;
    if (ms > st_burst_max_ms) st_burst_max_ms = ms;
}

static int ut_thread_main(void *user) {
    (void)user;
    t_ut_sampler = 1;
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    ut_dump_read_env();
    uint64_t handled = 0;
    while (!atomic_load(&s_ut_quit)) {
        const uint64_t seq = atomic_load(&s_ut_seq);
        if (seq != handled) { handled = seq; ut_burst(seq); continue; }
        ut_service();
        ut_report();
        unsigned us = 500;
        if (s_ut_nslot) {
            const uint64_t now = SDL_GetPerformanceCounter();
            const uint64_t at = s_ut_slot[0].tau + ut_lag_ticks() - ut_ms_ticks(s_ut_lead_ms);
            if (at <= now) us = 0;
            else { const double d = ut_ticks_ms(at - now) * 1000.0; if (d < us) us = (unsigned)d; }
        }
        if (us >= 100) psx_host_sleep_micros(us);
    }
    while (s_ut_nslot) ut_slot_pop(0);
    if (s_ut_dump_n) {
        for (int i = 0; i < UT_FR; i++)
            if (s_ut_fr[i].submitted) p_vkWaitForFences(s_dev, 1, &s_ut_fr[i].fence, VK_TRUE, 1000000000ull);
        ut_dump_free();
    }
    return 0;
}

static void ut_stop(void) {
    if (!s_ut_thread) return;
    atomic_store(&s_ut_quit, 1);
    SDL_WaitThread(s_ut_thread, NULL);
    s_ut_thread = NULL;
}
