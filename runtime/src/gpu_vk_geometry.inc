/* Private source-geometry output. Textures are retained copies of raw VRAM.
 * Only the swapchain present consumes the resulting color attachment. */
enum { VK_GEOMETRY_TEXTURES = 4, VK_GEOMETRY_VERTICES = 192000 };
typedef struct VkGeometryImage {
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkImageLayout layout;
} VkGeometryImage;

typedef struct VkGeometryTexture {
    VkGeometryImage image;
    VkDescriptorSet descriptor;
    uint64_t id;
    uint32_t references;
} VkGeometryTexture;

static struct {
    VkGeometryTexture textures[VK_GEOMETRY_TEXTURES];
    VkDescriptorPool pool;
    VkGeometryImage color, stencil;
    VkFramebuffer framebuffer;
    VkBuffer vertices;
    VkDeviceMemory memory;
    unsigned char *mapped;
    VkFence ready;
    uint64_t output;
    int scale, failed, have_display;
    int display[4];
} s_geometry;
static uint64_t s_geometry_next_id = 1;
static int vk_geometry_render_body(const PsxPresentationTriangle *tri, uint32_t count,
                                   const PsxPresentationMaterial *mat, uint32_t materials);
/* diag: CPU cycles used by this thread (wall time vs CPU time tells a wait from work). */
#if defined(_WIN32) && !defined(_WINDOWS_)
__declspec(dllimport) int __stdcall QueryThreadCycleTime(void *thread, unsigned long long *cycles);
__declspec(dllimport) void *__stdcall GetCurrentThread(void);
#endif
uint64_t vk_diag_thread_cycles(void);
double vk_diag_snap_pre_ms(void);
double vk_diag_snap_log_ms(void);
static uint64_t diag_thread_cycles(void) {
#if defined(_WIN32)
    unsigned long long c = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c);
    return c;
#else
    return 0;
#endif
}
static PsxPresentationProvider s_geometry_provider;
static void *s_geometry_provider_user;

static void destroy_geometry_image(VkGeometryImage *image) {
    if (image->view) p_vkDestroyImageView(s_dev, image->view, NULL);
    if (image->image) p_vkDestroyImage(s_dev, image->image, NULL);
    if (image->memory) p_vkFreeMemory(s_dev, image->memory, NULL);
}

static void vk_geometry_shutdown(void) {
    if (s_geometry.pool) p_vkDestroyDescriptorPool(s_dev, s_geometry.pool, NULL);
    for (int i = 0; i < VK_GEOMETRY_TEXTURES; ++i)
        destroy_geometry_image(&s_geometry.textures[i].image);
    if (s_geometry.ready) p_vkDestroyFence(s_dev, s_geometry.ready, NULL);
    if (s_geometry.framebuffer) p_vkDestroyFramebuffer(s_dev, s_geometry.framebuffer, NULL);
    if (s_geometry.mapped) p_vkUnmapMemory(s_dev, s_geometry.memory);
    if (s_geometry.vertices) p_vkDestroyBuffer(s_dev, s_geometry.vertices, NULL);
    if (s_geometry.memory) p_vkFreeMemory(s_dev, s_geometry.memory, NULL);
    destroy_geometry_image(&s_geometry.color);
    destroy_geometry_image(&s_geometry.stencil);
    memset(&s_geometry, 0, sizeof s_geometry);
}

void vk_geometry_set_provider(PsxPresentationProvider provider, void *user) {
    s_geometry_provider = provider;
    s_geometry_provider_user = user;
    vk_geometry_invalidate();
}

void vk_geometry_invalidate(void) {
    s_geometry.have_display = 0;
    s_geometry.output = 0;
}

static int create_geometry_image(VkGeometryImage *image, VkFormat format, int scale,
                                 VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    return make_image(format, VRAM_W * scale, VRAM_H * scale, usage, aspect,
                      &image->image, &image->memory, &image->view);
}

static int create_geometry_resources(void) {
    if (!s_ctx_ok || !s_ready || s_geometry.failed || gpu_display_is_depth24()) return 0;
    if (s_geometry.pool) return s_geometry.scale == s_scale;
    s_geometry.scale = s_scale;

    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_GEOMETRY_TEXTURES};
    VkDescriptorPoolCreateInfo pool = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = VK_GEOMETRY_TEXTURES;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    if (p_vkCreateDescriptorPool(s_dev, &pool, NULL, &s_geometry.pool) != VK_SUCCESS) goto fail;
    for (int i = 0; i < VK_GEOMETRY_TEXTURES; ++i) {
        VkGeometryTexture *texture = &s_geometry.textures[i];
        if (!create_geometry_image(&texture->image, VK_FORMAT_R16_UINT, 1,
                VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                VK_IMAGE_ASPECT_COLOR_BIT)) goto fail;
        VkDescriptorSetAllocateInfo alloc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        alloc.descriptorPool = s_geometry.pool;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &s_dsl_tex;
        if (p_vkAllocateDescriptorSets(s_dev, &alloc, &texture->descriptor) != VK_SUCCESS) goto fail;
        VkDescriptorImageInfo image = {s_samp, texture->image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = texture->descriptor;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        p_vkUpdateDescriptorSets(s_dev, 1, &write, 0, NULL);
    }

    if (!create_geometry_image(&s_geometry.color, VK_FORMAT_R8G8B8A8_UNORM, s_scale,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT) ||
        !create_geometry_image(&s_geometry.stencil, s_ds_format, s_scale,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, DS_ASPECT))
        goto fail;
    VkImageView views[] = {s_geometry.color.view, s_geometry.stencil.view};
    VkFramebufferCreateInfo framebuffer = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = s_rpass;
    framebuffer.attachmentCount = 2;
    framebuffer.pAttachments = views;
    framebuffer.width = VRAM_W * s_scale;
    framebuffer.height = VRAM_H * s_scale;
    framebuffer.layers = 1;
    if (p_vkCreateFramebuffer(s_dev, &framebuffer, NULL, &s_geometry.framebuffer) != VK_SUCCESS) goto fail;
    void *mapped = NULL;
    if (!create_buffer_mapped((VkDeviceSize)VK_GEOMETRY_VERTICES * (sizeof(Vert) + sizeof(TexVert)),
            &s_geometry.vertices, &s_geometry.memory, &mapped)) goto fail;
    s_geometry.mapped = mapped;
    VkFenceCreateInfo fence = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (p_vkCreateFence(s_dev, &fence, NULL, &s_geometry.ready) == VK_SUCCESS) return 1;
fail:
    vk_geometry_shutdown();
    s_geometry.failed = 1;
    return 0;
}

static VkGeometryTexture *geometry_texture(uint64_t id) {
    if (!id) return NULL;
    for (int i = 0; i < VK_GEOMETRY_TEXTURES; ++i) {
        VkGeometryTexture *texture = &s_geometry.textures[i];
        if (texture->references && texture->id == id) return texture;
    }
    return NULL;
}

/* diag: snapshot split (PSX_RUNTIME_PERF_DIAG=1). One line per ~5 s window with the
 * worst snapshot and its split, plus an event line for every snapshot >= 4 ms:
 *   [snapsplit] t=..s n=N max=..ms [upload .. tex .. geo .. pack .. rec ..] d_allocs=.. d_syncs=.. ...
 * Log only. */
static uint64_t s_snap_pre_ticks, s_snap_log_ticks;   /* diag: resources+slot search, the split log itself */
uint64_t vk_diag_thread_cycles(void) { return diag_thread_cycles(); }
double vk_diag_snap_pre_ms(void) { return s_snap_pre_ticks * 1000.0 / (double)SDL_GetPerformanceFrequency(); }
double vk_diag_snap_log_ms(void) { return s_snap_log_ticks * 1000.0 / (double)SDL_GetPerformanceFrequency(); }
static uint64_t s_snap_rec[3];  /* diag: after begin_oneshot, after barriers, after copy */
static int s_snap_rec_newcb;     /* diag: begin_oneshot allocated a new command buffer */
static void vk_snap_split_log(uint64_t t0, uint64_t t1, uint64_t t2, uint64_t t3, uint64_t t4,
                              uint64_t t5, const VkPerf *p0, uint32_t pipes0) {
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("PSX_RUNTIME_PERF_DIAG"); enabled = e && e[0] == '1'; }
    if (!enabled) return;
    const double f = 1000.0 / (double)SDL_GetPerformanceFrequency();
    const double ms[5] = {(t1 - t0) * f, (t2 - t1) * f, (t3 - t2) * f, (t4 - t3) * f, (t5 - t4) * f};
    const double total = (t5 - t0) * f;
    const VkPerf *p1 = &s_perf_cur;
    static uint64_t win_ms; static uint32_t n; static double worst, worst_ms[5], sum;
    const uint64_t now = SDL_GetTicks();
    if (!win_ms) win_ms = now;
    ++n; sum += total;
    if (total > worst) { worst = total; for (int i = 0; i < 5; ++i) worst_ms[i] = ms[i]; }
    if (total >= 4.0) {
        fprintf(stderr, "[snapsplit-event] t=%.3fs total=%.2fms upload=%.2f tex=%.2f geo=%.2f pack=%.2f rec=%.2f "
                "d_allocs=%u d_alloc_kb=%u d_syncs=%u d_wait_us=%u d_submits=%u d_upload_blocks=%u d_copy_rects=%u "
                "d_tex_flushes=%u d_geo_flushes=%u d_pipes=%u present=%u | rec: begin=%.2f%s barriers=%.2f copy=%.2f tail=%.2f\n",
                now / 1000.0, total, ms[0], ms[1], ms[2], ms[3], ms[4],
                p1->allocs - p0->allocs, p1->alloc_kb - p0->alloc_kb, p1->syncs - p0->syncs,
                p1->wait_us - p0->wait_us, p1->submits - p0->submits,
                p1->upload_blocks - p0->upload_blocks, p1->copy_rects - p0->copy_rects,
                p1->tex_flushes - p0->tex_flushes, p1->geo_flushes - p0->geo_flushes,
                s_pipeline_creates - pipes0, s_present_idx,
                (s_snap_rec[0] - t4) * f, s_snap_rec_newcb ? "(new cb)" : "", (s_snap_rec[1] - s_snap_rec[0]) * f,
                (s_snap_rec[2] - s_snap_rec[1]) * f, (t5 - s_snap_rec[2]) * f);
        fflush(stderr);
    }
    if (now - win_ms >= 5000) {
        fprintf(stderr, "[snapsplit] t=%.1fs n=%u avg=%.2fms max=%.2fms [upload %.2f tex %.2f geo %.2f pack %.2f rec %.2f] pipes_total=%u\n",
                now / 1000.0, n, n ? sum / n : 0.0, worst, worst_ms[0], worst_ms[1], worst_ms[2],
                worst_ms[3], worst_ms[4], s_pipeline_creates);
        fflush(stderr);
        win_ms = now; n = 0; sum = 0; worst = 0;
    }
}

uint64_t vk_geometry_snapshot(void) {
    const uint64_t snap_pre0 = SDL_GetPerformanceCounter();
    s_snap_pre_ticks = s_snap_log_ticks = 0;
    if (!create_geometry_resources()) return 0;
    VkGeometryTexture *texture = NULL;
    for (int i = 0; i < VK_GEOMETRY_TEXTURES; ++i) {
        if (!s_geometry.textures[i].references) { texture = &s_geometry.textures[i]; break; }
    }
    if (!texture) return 0;
    s_snap_pre_ticks = SDL_GetPerformanceCounter() - snap_pre0;
    /* diag (PSX_RUNTIME_PERF_DIAG=1): per-step split of the snapshot cost. */
    const VkPerf snap_perf0 = s_perf_cur;
    const uint32_t snap_pipes0 = s_pipeline_creates;
    const uint64_t snap_t0 = SDL_GetPerformanceCounter();
    flush_cpu_upload();
    const uint64_t snap_t1 = SDL_GetPerformanceCounter();
    flush_tex_batch();
    const uint64_t snap_t2 = SDL_GetPerformanceCounter();
    flush_geometry();
    const uint64_t snap_t3 = SDL_GetPerformanceCounter();
    pack_flush();
    const uint64_t snap_t4 = SDL_GetPerformanceCounter();
    s_snap_rec_newcb = s_work_cb == VK_NULL_HANDLE;
    VkCommandBuffer cb = begin_oneshot();
    if (!cb) return 0;
    s_snap_rec[0] = SDL_GetPerformanceCounter();
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    img_to(cb, texture->image.image, &texture->image.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    s_snap_rec[1] = SDL_GetPerformanceCounter();
    VkImageCopy copy = {0};
    copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.srcSubresource.layerCount = 1;
    copy.dstSubresource = copy.srcSubresource;
    copy.extent = (VkExtent3D){VRAM_W, VRAM_H, 1};
    p_vkCmdCopyImage(cb, s_raw_img, s_raw_layout, texture->image.image, texture->image.layout, 1, &copy);
    s_snap_rec[2] = SDL_GetPerformanceCounter();
    img_to(cb, s_raw_img, &s_raw_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    img_to(cb, texture->image.image, &texture->image.layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    end_oneshot(cb);
    texture->references = 1;
    texture->id = s_geometry_next_id++;
    const uint64_t snap_log0 = SDL_GetPerformanceCounter();
    vk_snap_split_log(snap_t0, snap_t1, snap_t2, snap_t3, snap_t4, snap_log0,
                      &snap_perf0, snap_pipes0);
    s_snap_log_ticks = SDL_GetPerformanceCounter() - snap_log0;
    return texture->id;
}

int vk_geometry_retain(uint64_t version) {
    VkGeometryTexture *texture = geometry_texture(version);
    if (!texture || texture->references == UINT32_MAX) return 0;
    ++texture->references;
    return 1;
}

void vk_geometry_release(uint64_t version) {
    VkGeometryTexture *texture = geometry_texture(version);
    if (texture) --texture->references;
}

static int geometry_same_batch(const PsxPresentationMaterial *a, const PsxPresentationMaterial *b) {
    const uint32_t keys = PSX_PRESENTATION_TEXTURED | PSX_PRESENTATION_MASK_SET | PSX_PRESENTATION_MASK_CHECK;
    return a->semi == b->semi && !((a->flags ^ b->flags) & keys) &&
           memcmp(a->clip, b->clip, sizeof a->clip) == 0 &&
           (!(a->flags & PSX_PRESENTATION_TEXTURED) ||
            (a->texture_version == b->texture_version && a->texture_window == b->texture_window &&
             a->filter == b->filter));
}

static void geometry_tex_vertices(TexVert *out, const PsxPresentationTriangle *triangle,
                                  const PsxPresentationMaterial *material) {
    const uint16_t tpage = material->texpage;
    for (int v = 0; v < 3; ++v) {
        const PsxPresentationDrawVertex *vertex = &triangle->vertices[v];
        out[v] = (TexVert){{
            (float)vertex->x, (float)vertex->y, vertex->uv[0], vertex->uv[1],
            vertex->color[0], vertex->color[1], vertex->color[2], vertex->color[3],
            (float)((tpage & 15) * 64), (float)((tpage & 16) * 16),
            (float)material->clut_x, (float)material->clut_y, (float)((tpage >> 7) & 3),
            (float)((material->flags & PSX_PRESENTATION_RAW_TEXTURE) != 0),
            (float)material->uv_limits[0], (float)material->uv_limits[1],
            (float)material->uv_limits[2], (float)material->uv_limits[3],
            (triangle->flags & PSX_PRESENTATION_AFFINE_UV) ? 0.f : (float)vertex->reciprocal_z,
        }};
    }
}

static uint64_t s_rnd_t[5];  /* diag: entry, after validation, after pipelines, after record, after submit */
static uint64_t s_rnd_cyc0;
static void vk_render_split_log(int ok) {
    static int enabled = -1;
    if (enabled < 0) { const char *e = getenv("PSX_RUNTIME_PERF_DIAG"); enabled = e && e[0] == '1'; }
    if (!enabled) return;
    const uint64_t end = SDL_GetPerformanceCounter();
    const double f = 1000.0 / (double)SDL_GetPerformanceFrequency();
    const double total = (end - s_rnd_t[0]) * f;
    if (total < 4.0) return;
    double part[4];
    uint64_t prev = s_rnd_t[0];
    for (int i = 0; i < 4; ++i) {
        const uint64_t t = s_rnd_t[i + 1] ? s_rnd_t[i + 1] : prev;
        part[i] = (t - prev) * f; prev = t;
    }
    fprintf(stderr, "[renderslow-event] t=%.3fs total=%.2fms validate=%.2f pipelines=%.2f record=%.2f submit=%.2f ok=%d "
            "cpu=%.1fMcyc present_thread=%d\n", SDL_GetTicks() / 1000.0, total, part[0], part[1], part[2], part[3], ok,
            (diag_thread_cycles() - s_rnd_cyc0) / 1e6, s_dp_qmx != NULL);
    fflush(stderr);
}
int vk_geometry_render(const PsxPresentationTriangle *tri, uint32_t count,
                       const PsxPresentationMaterial *mat, uint32_t materials) {
    if (ut_is_sampler_thread()) return ut_geometry_render(tri, count, mat, materials);   /* PSX_X_VK_UNLOCKED_THREAD */
    memset(s_rnd_t, 0, sizeof s_rnd_t);
    s_rnd_t[0] = SDL_GetPerformanceCounter(); s_rnd_cyc0 = diag_thread_cycles();
    const int rendered = vk_geometry_render_body(tri, count, mat, materials);
    vk_render_split_log(rendered);
    return rendered;
}

/* Render target of a geometry sample: the emulation thread's private output
 * (s_geometry) or a PSX_X_VK_UNLOCKED_THREAD ring image (own colour image,
 * framebuffer and vertex buffer; shared stencil of the sampler thread). */
typedef struct VkGeomTarget {
    VkGeometryImage *color, *stencil;
    VkFramebuffer framebuffer;
    VkBuffer vertices;
    unsigned char *mapped;
    uint32_t max_vertices;
    int lookup_only;   /* sampler thread: never create pipelines, a missing one fails the sample */
} VkGeomTarget;

static VkPipeline geometry_pipeline(const VkGeomTarget *t, int prog, int topo, int blend, int stencil, int cmask) {
    if (!t->lookup_only) return get_pipeline(prog, topo, blend, stencil, cmask);
    const int key = (((prog * PIPE_TOPOS + topo) * PIPE_BLENDS + blend) * PIPE_STENCILS + stencil)
                    * PIPE_CMASKS + cmask;
    return key >= 0 && key < PIPE_CACHE_N ? s_pipe_cache[key] : VK_NULL_HANDLE;
}

/* Validate the draw list and make sure every pipeline the record step binds exists. */
static int geometry_validate(const VkGeomTarget *t, const PsxPresentationTriangle *tri, uint32_t count,
                             const PsxPresentationMaterial *mat, uint32_t materials, int *any_mask_check_out) {
    if (!tri || !mat || !count || count > t->max_vertices / 3) return 0;
    int any_mask_check = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (tri[i].resource >= materials) return 0;
        const PsxPresentationMaterial *m = &mat[tri[i].resource];
        if (m->semi < -1 || m->semi > 3 || m->clip[0] < 0 || m->clip[1] < 0 ||
            m->clip[2] < m->clip[0] || m->clip[3] < m->clip[1] ||
            m->clip[2] >= VRAM_W || m->clip[3] >= VRAM_H) return 0;
        if ((m->flags & PSX_PRESENTATION_TEXTURED) &&
            (!geometry_texture(m->texture_version) || m->filter > 1)) return 0;
        if (m->flags & PSX_PRESENTATION_MASK_CHECK) any_mask_check = 1;
        for (int j = 0; j < 3; ++j) {
            const PsxPresentationDrawVertex *v = &tri[i].vertices[j];
            if (!isfinite(v->x) || !isfinite(v->y) ||
                !isfinite(v->uv[0]) || !isfinite(v->uv[1]) ||
                !isfinite(v->reciprocal_z)) return 0;
        }
    }
    if (!t->lookup_only) s_rnd_t[1] = SDL_GetPerformanceCounter();
    for (uint32_t i = 0; i < count; ++i) {
        const PsxPresentationMaterial *m = &mat[tri[i].resource];
        const int texture = (m->flags & PSX_PRESENTATION_TEXTURED) != 0;
        const int mask = (m->flags & PSX_PRESENTATION_MASK_SET) != 0;
        const int check = (m->flags & PSX_PRESENTATION_MASK_CHECK) != 0;
        if (!geometry_pipeline(t, texture, 0, texture ? 0 : m->semi + 1, check ? 1 + mask : 0, 0))
            return 0;
        if (texture && (m->semi >= 0 || any_mask_check) &&
            !geometry_pipeline(t, 1, 0, m->semi + 1, check ? 2 : 0, 0)) return 0;
    }
    *any_mask_check_out = any_mask_check;
    return 1;
}

/* Record one geometry sample into cb (clear, draw, leave the colour image SHADER_READ_ONLY). */
static void geometry_record(VkCommandBuffer cb, const VkGeomTarget *t, const PsxPresentationTriangle *tri,
                            uint32_t count, const PsxPresentationMaterial *mat, int any_mask_check) {
    VkGeometryImage *color = t->color, *stencil = t->stencil;
    img_to(cb, color->image, &color->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue black = {{0.f, 0.f, 0.f, 0.f}};
    const VkImageSubresourceRange color_range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    p_vkCmdClearColorImage(cb, color->image, color->layout, &black, 1, &color_range);
    img_to(cb, color->image, &color->layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const VkClearDepthStencilValue zero = {1.f, 0};
    const VkImageSubresourceRange stencil_range = {DS_ASPECT, 0, 1, 0, 1};
    const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                       VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkImageMemoryBarrier ds = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ds.image = stencil->image;
    ds.subresourceRange = stencil_range;
    ds.srcQueueFamilyIndex = ds.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ds.oldLayout = stencil->layout;
    ds.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ds.srcAccessMask = stencil->layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 :
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    ds.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb, tests, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &ds);
    p_vkCmdClearDepthStencilImage(cb, stencil->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                  &zero, 1, &stencil_range);
    stencil->layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    ds.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ds.newLayout = stencil->layout;
    ds.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ds.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                       VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, tests, 0, 0, NULL, 0, NULL, 1, &ds);
    VkRenderPassBeginInfo rp = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rp.renderPass = s_rpass;
    rp.framebuffer = t->framebuffer;
    rp.renderArea.extent = (VkExtent2D){VRAM_W * s_scale, VRAM_H * s_scale};
    p_vkCmdBeginRenderPass(cb, &rp, VK_SUBPASS_CONTENTS_INLINE);
    set_vp_full(cb);

    const VkDeviceSize flat_offset = 0, tex_offset = sizeof(Vert) * (VkDeviceSize)t->max_vertices;
    Vert *flat = (Vert *)t->mapped;
    TexVert *textured = (TexVert *)(t->mapped + tex_offset);
    for (uint32_t first = 0; first < count;) {
        const PsxPresentationMaterial *m = &mat[tri[first].resource];
        const int textured_batch = (m->flags & PSX_PRESENTATION_TEXTURED) != 0;
        const int mask = (m->flags & PSX_PRESENTATION_MASK_SET) != 0;
        const int check = (m->flags & PSX_PRESENTATION_MASK_CHECK) != 0;
        uint32_t last = first + 1;
        if (!textured_batch || (m->semi < 0 && !any_mask_check)) {
            while (last < count && geometry_same_batch(m, &mat[tri[last].resource])) ++last;
        }
        const uint32_t base = first * 3, vertices = (last - first) * 3;
        set_scissor_px(cb, m->clip[0], m->clip[1],
                       m->clip[2] - m->clip[0] + 1, m->clip[3] - m->clip[1] + 1);
        if (textured_batch) {
            for (uint32_t i = first; i < last; ++i)
                geometry_tex_vertices(textured + i * 3, &tri[i], &mat[tri[i].resource]);
            const VkDescriptorSet descriptor = geometry_texture(m->texture_version)->descriptor;
            p_vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s_pl_tex, 0, 1, &descriptor, 0, NULL);
            p_vkCmdBindVertexBuffers(cb, 0, 1, &t->vertices, &tex_offset);
            TexPush push = {0};
            const VkShaderStageFlags stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
            const int split = m->semi >= 0 || any_mask_check;
            push.shift = px_shift();
            push.xhalf = 512.f;
            push.maskset = mask;
            push.filter = m->filter;
            for (int j = 0; j < 4; ++j) push.twin[j] = (m->texture_window >> (5 * j)) & 31;
            push.semipass = split ? 1 : 0;
            bind_masked(cb, 1, 0, 0, check, mask);
            p_vkCmdPushConstants(cb, s_pl_tex, stages, 0, sizeof push, &push);
            p_vkCmdDraw(cb, vertices, 1, base, 0);
            if (split) {
                push.semipass = 2;
                bind_masked(cb, 1, 0, m->semi + 1, check, 1);
                p_vkCmdPushConstants(cb, s_pl_tex, stages, 0, sizeof push, &push);
                p_vkCmdDraw(cb, vertices, 1, base, 0);
            }
        } else {
            for (uint32_t i = first; i < last; ++i)
                for (int j = 0; j < 3; ++j) {
                    const PsxPresentationDrawVertex *v = &tri[i].vertices[j];
                    flat[i * 3 + j] = (Vert){(float)v->x, (float)v->y,
                                             v->color[0], v->color[1], v->color[2], (float)mask};
                }
            const GeoPush push = {px_shift(), 0.f, 512.f};
            bind_masked(cb, 0, 0, m->semi + 1, check, mask);
            p_vkCmdPushConstants(cb, s_pl_geo, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof push, &push);
            p_vkCmdBindVertexBuffers(cb, 0, 1, &t->vertices, &flat_offset);
            p_vkCmdDraw(cb, vertices, 1, base, 0);
        }
        first = last;
    }
    p_vkCmdEndRenderPass(cb);
    img_to(cb, color->image, &color->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static int vk_geometry_render_body(const PsxPresentationTriangle *tri, uint32_t count,
                       const PsxPresentationMaterial *mat, uint32_t materials) {
    if (!tri || !mat || !count || count > VK_GEOMETRY_VERTICES / 3 || !create_geometry_resources() ||
        p_vkGetFenceStatus(s_dev, s_geometry.ready) != VK_SUCCESS) return 0;
    const VkGeomTarget target = { &s_geometry.color, &s_geometry.stencil, s_geometry.framebuffer,
                                  s_geometry.vertices, s_geometry.mapped, VK_GEOMETRY_VERTICES, 0 };
    int any_mask_check = 0;
    if (!geometry_validate(&target, tri, count, mat, materials, &any_mask_check)) return 0;
    s_rnd_t[2] = SDL_GetPerformanceCounter();

    VkCommandBuffer cb = begin_oneshot();
    if (!cb) return 0;
    geometry_record(cb, &target, tri, count, mat, any_mask_check);
    end_oneshot(cb);
    s_rnd_t[3] = SDL_GetPerformanceCounter();
    s_geometry.output = 0;
    if (p_vkResetFences(s_dev, 1, &s_geometry.ready) != VK_SUCCESS ||
        !submit_work(s_geometry.ready)) {
        s_geometry.failed = 1;
        return 0;
    }
    s_rnd_t[4] = SDL_GetPerformanceCounter();
    s_geometry.output = s_geometry_next_id++;
    return 1;
}

uint64_t vk_geometry_output_version(void) {
    if (ut_is_sampler_thread()) return ut_output_version();   /* PSX_X_VK_UNLOCKED_THREAD */
    return s_geometry.output;
}

/* PSX_X_VK_UNLOCKED_FENCE: vk_geometry_render refuses (-> interp "GPU render")
 * while the previous geometry render's fence is unsignalled. With FENCE_PACE
 * the queue is no longer drained per present, so an unlocked sample rendered
 * right after another one (the alpha-0.5 re-render after first-half extras)
 * always found it pending. Wait for it, bounded. Returns 1 = was already
 * signalled, 2 = waited and signalled, 0 = still pending / no resources. */
int vk_renderer_geometry_wait(uint64_t timeout_ns) {
    if (!s_ctx_ok || !s_ready || !s_geometry.ready) return 0;
    if (p_vkGetFenceStatus(s_dev, s_geometry.ready) == VK_SUCCESS) return 1;
    return p_vkWaitForFences(s_dev, 1, &s_geometry.ready, VK_TRUE, timeout_ns) == VK_SUCCESS ? 2 : 0;
}

/* PSX_X_VK_UNLOCKED: extra samples rendered before the midpoint vblank replace
 * the output the title prepared for it; the alias lets that prepared version
 * resolve to the re-rendered midpoint (while it is still the current output). */
static uint64_t s_geometry_alias_from, s_geometry_alias_to;
void vk_renderer_geometry_alias(uint64_t from, uint64_t to) {
    s_geometry_alias_from = from;
    s_geometry_alias_to = to;
}

int vk_geometry_output_ready(uint64_t version) {
    if (version && version == s_geometry_alias_from && s_geometry.output == s_geometry_alias_to)
        version = s_geometry_alias_to;
    return version && version == s_geometry.output && s_geometry.scale == s_scale &&
           p_vkGetFenceStatus(s_dev, s_geometry.ready) == VK_SUCCESS;
}

static int vk_geometry_source(int x, int y, int w, int h, int force_4_3, int crop[4],
                              VkImage *image, VkImageView *view, VkImageLayout **layout) {
    if (!s_geometry_provider) return 0;
    const int display[] = {x, y, w, h};
    const int repeated = s_geometry.have_display &&
                         memcmp(s_geometry.display, display, sizeof display) == 0;
    memcpy(s_geometry.display, display, sizeof display);
    s_geometry.have_display = !force_4_3;
    int selected[4] = {0};
    if (!repeated || force_4_3 || !vk_geometry_output_ready(s_geometry.output) ||
        !s_geometry_provider(s_geometry_provider_user, x, y, w, h, repeated, selected) ||
        selected[0] < 0 || selected[1] < 0 || selected[2] != w || selected[3] != h ||
        selected[0] > VRAM_W - w || selected[1] > VRAM_H - h) return 0;
    memcpy(crop, selected, sizeof selected);
    *image = s_geometry.color.image;
    *view = s_geometry.color.view;
    *layout = &s_geometry.color.layout;
    return 1;
}

/* Debug export reads only the private image. Live presentation never reads it back. */
int vk_geometry_read_rgba(uint8_t *out, size_t capacity, int x, int y, int w, int h) {
    if (!out || !s_geometry.output || x < 0 || y < 0 || w <= 0 || h <= 0 ||
        x > VRAM_W - w || y > VRAM_H - h || (size_t)w * h > capacity / 4) return 0;
    const int scale = s_geometry.scale;
    const size_t stride = (size_t)w * scale * 4;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void *mapped = NULL;
    if (!make_staging(stride * h * scale, &buffer, &memory, &mapped)) return 0;
    VkCommandBuffer cb = begin_oneshot();
    if (!cb) { free_staging(buffer, memory); return 0; }
    VkGeometryImage *color = &s_geometry.color;
    img_to(cb, color->image, &color->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy copy = {0};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageOffset = (VkOffset3D){x * scale, y * scale, 0};
    copy.imageExtent = (VkExtent3D){w * scale, h * scale, 1};
    p_vkCmdCopyImageToBuffer(cb, color->image, color->layout, buffer, 1, &copy);
    VkBufferMemoryBarrier visible = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    visible.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    visible.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    visible.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    visible.buffer = buffer;
    visible.size = VK_WHOLE_SIZE;
    p_vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                          0, NULL, 1, &visible, 0, NULL);
    img_to(cb, color->image, &color->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    end_oneshot(cb);
    gpu_sync();
    for (int row = 0; row < h; ++row)
        for (int col = 0; col < w; ++col)
            memcpy(out + ((size_t)row * w + col) * 4,
                   (const uint8_t *)mapped + (size_t)(row * scale) * stride + col * scale * 4u, 4);
    free_staging(buffer, memory);
    return 1;
}
