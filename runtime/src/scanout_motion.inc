// SPDX-License-Identifier: MIT
// Presentation-only motion estimation. Adapted from gcnllr's MIT-licensed
// third_party/lle/runtime/native/gx/scanout_interpolation.inc. GL 3.3 uses
// fragment passes instead of compute and samples the pre-overlay drawable.
// The previous and current images are always original, never synthesized.

static const char motion_vs[] =
    "#version 330\n"
    "void main() {\n"
    "    vec2 xy = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);\n"
    "    gl_Position = vec4(xy * 2.0 - 1.0, 0.0, 1.0);\n"
    "}\n";
static const char motion_estimate[] =
    "#version 330\n"
    "uniform sampler2D prior, current;\n"
    "uniform int tile;\n"
    "out vec4 result;\n"
    "// Anchor the patch on a real image. Moving both ends of a search\n"
    "// lets a feature disappear if the samples both land on its background.\n"
    "float cost(vec2 p, vec2 v, float level) {\n"
    "    vec2 inv=1.0/vec2(textureSize(current,0));\n"
    "    float spacing=max(2.0,exp2(level));\n"
    "    float sum=0.0;\n"
    "    for(int y=-1;y<=1;++y) for(int x=-1;x<=1;++x) {\n"
    "        vec2 q=p+vec2(x,y)*spacing;\n"
    "        vec3 d=abs(textureLod(current,q*inv,level).rgb-textureLod(prior,(q-v)*inv,level).rgb);\n"
    "        sum+=dot(d,vec3(.27,.55,.18));\n"
    "    }\n"
    "    return sum/9.0+.0015*length(v)/float(tile);\n"
    "}\n"
    "void main() {\n"
    "    vec2 p=gl_FragCoord.xy*float(tile)+.5;\n"
    "    float still=cost(p,vec2(0),0.0);\n"
    "    vec2 best=vec2(0);\n"
    "    float score=still;\n"
    "    if(still>.002) {\n"
    "        // Start with an area large enough to track a turning camera.\n"
    "        // Reduce the search pitch and filter footprint together.\n"
    "        for(int i=0;i<6;i++) {\n"
    "            float stepSize=float(tile>>i);\n"
    "            if(stepSize<1.) break;\n"
    "            float lod=log2(stepSize);\n"
    "            vec2 center=best;\n"
    "            best=vec2(0);\n"
    "            score=cost(p,best,lod);\n"
    "            int radius=i==0 ? 5 : 1;\n"
    "            for(int y=-radius;y<=radius;++y) for(int x=-radius;x<=radius;++x) {\n"
    "                vec2 v=center+vec2(x,y)*stepSize;\n"
    "                float s=cost(p,v,lod);\n"
    "                if(s<score) {best=v;score=s;}\n"
    "            }\n"
    "        }\n"
    "        // A small scroll may be invisible at the coarsest scale.\n"
    "        for(int i=-7;i<=7;i++) for(int axis=0;axis<2;axis++) {\n"
    "            vec2 v=axis==0 ? vec2(i,0) : vec2(0,i);\n"
    "            float s=cost(p,v,0.0);\n"
    "            if(s<score) {best=v;score=s;}\n"
    "        }\n"
    "    }\n"
    "    result=vec4(best,still,score);\n"
    "}\n";
static const char motion_refine[] =
    "#version 330\n"
    "uniform sampler2D prior, current, proposals;\n"
    "uniform int tile;\n"
    "out vec4 result;\n"
    "// Check each candidate against the current tile. Use a wide patch to\n"
    "// distinguish isolated details from the repeated texture behind them.\n"
    "float fit(vec2 p, vec2 v, float lod) {\n"
    "    vec2 inv=1.0/vec2(textureSize(current,0));\n"
    "    float sum=0.0;\n"
    "    for(int y=-2;y<=2;++y) for(int x=-2;x<=2;++x) {\n"
    "        vec2 q=p+vec2(x,y)*float(tile)*.375;\n"
    "        vec3 d=abs(textureLod(current,q*inv,lod).rgb-textureLod(prior,(q-v)*inv,lod).rgb);\n"
    "        sum+=min(.42,dot(d,vec3(.27,.55,.18)));\n"
    "    }\n"
    "    return sum/25.0;\n"
    "}\n"
    "void main() {\n"
    "    ivec2 id=ivec2(gl_FragCoord.xy);\n"
    "    vec2 p=gl_FragCoord.xy*float(tile);\n"
    "    float lod=log2(float(tile)) - 2.;\n"
    "    vec2 best=vec2(0);\n"
    "    float base=fit(p,best,lod);\n"
    "    float score=base;\n"
    "    vec2 candidates[25];\n"
    "    int count=0;\n"
    "    for(int y=-2;y<=2;y++) for(int x=-2;x<=2;x++) {\n"
    "        ivec2 n=id+ivec2(x,y);\n"
    "        if(any(lessThan(n,ivec2(0))) || any(greaterThanEqual(n,textureSize(proposals,0)))) continue;\n"
    "        vec4 f=texelFetch(proposals,n,0);\n"
    "        if(f.z>.002) candidates[count++]=f.xy;\n"
    "    }\n"
    "    float confidence=0.0;\n"
    "    if(base>.001) for(int i=0;i<count;++i) {\n"
    "        vec2 v=candidates[i];\n"
    "        if(all(equal(v,vec2(0)))) continue;\n"
    "        bool seen=false;\n"
    "        float support=0.;\n"
    "        for(int j=0;j<count;++j) {\n"
    "            vec2 delta=v-candidates[j];\n"
    "            if(j<i && all(equal(delta,vec2(0)))) seen=true;\n"
    "            support+=1./(1.+dot(delta,delta)*.25);\n"
    "        }\n"
    "        if(seen) continue;\n"
    "        float extent=length(v)/float(tile);\n"
    "        if(support<1.8 && extent>1.25) continue;\n"
    "        float cost=fit(p,v,lod)+(.009+.008*extent)/support;\n"
    "        if(cost<score) {score=cost;best=v;confidence=support;}\n"
    "    }\n"
    "    float trust=smoothstep(.0,.55,1.-score/max(.001,base))*min(1.,confidence*.4);\n"
    "    // A new animation pose can give a weak best match despite high\n"
    "    // local contrast. Keep its artwork where the game drew it.\n"
    "    trust*=1.-smoothstep(.045,.12,score);\n"
    "    result=vec4(best,trust,score);\n"
    "}\n";
static const char motion_smooth[] =
    "#version 330\n"
    "uniform sampler2D flow;\n"
    "uniform int tile;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "    ivec2 id=ivec2(gl_FragCoord.xy);\n"
    "    ivec2 edge=textureSize(flow,0)-1;\n"
    "    // Fit the neighborhood first. A distant copy of a repeating sprite\n"
    "    // can have a lower patch error than the right copy. An isolated\n"
    "    // estimate must not be able to pull the rest of the image with it.\n"
    "    vec2 mean=vec2(0);\n"
    "    float weights=0.;\n"
    "    for(int y=-2;y<=2;++y) for(int x=-2;x<=2;++x) {\n"
    "        vec4 v=texelFetch(flow,clamp(id+ivec2(x,y),ivec2(0),edge),0);\n"
    "        float w=v.z/(1.+.3*float(x*x+y*y));\n"
    "        mean+=w*v.xy;\n"
    "        weights+=w;\n"
    "    }\n"
    "    mean/=max(.001,weights);\n"
    "    vec2 sum=vec2(0);\n"
    "    float total=0.;\n"
    "    float radius=float(tile)*.6;\n"
    "    for(int y=-2;y<=2;++y) for(int x=-2;x<=2;++x) {\n"
    "        vec4 v=texelFetch(flow,clamp(id+ivec2(x,y),ivec2(0),edge),0);\n"
    "        float nearWeight=1./(1.+.55*float(x*x+y*y));\n"
    "        vec2 delta=(mean-v.xy)/radius;\n"
    "        float w=nearWeight*v.z/(1.+dot(delta,delta));\n"
    "        sum+=w*v.xy;\n"
    "        total+=w;\n"
    "    }\n"
    "    vec2 v=sum/max(total,.001);\n"
    "    vec4 local=texelFetch(flow,id,0);\n"
    "    float confidence=1.-smoothstep(.08,.17,local.w);\n"
    "    result=vec4(v*smoothstep(.14,.9,total)*confidence,0.,1.);\n"
    "}\n";
static const char motion_warp[] =
    "#version 330\n"
    "uniform sampler2D prior, current, proposals, cut;\n"
    "uniform int tile;\n"
    "uniform float phase;\n"
    "out vec4 result;\n"
    "bool fixedPixel(ivec2 p) {\n"
    "    // Coincidental palette matches are common on moving scenery. A\n"
    "    // stationary edge must also be present in the surrounding texels.\n"
    "    ivec2 end=textureSize(current,0)-1;\n"
    "    if(any(notEqual(texelFetch(prior,p,0).rgb,texelFetch(current,p,0).rgb))) return false;\n"
    "    int matches=0;\n"
    "    for(int i=0;i<4;i++) {\n"
    "        int signum=(i%2==0) ? -1 : 1;\n"
    "        ivec2 n=i<2 ? ivec2(signum,0) : ivec2(0,signum);\n"
    "        ivec2 q=clamp(p+n*2,ivec2(0),end);\n"
    "        if(all(equal(texelFetch(prior,q,0).rgb,texelFetch(current,q,0).rgb))) ++matches;\n"
    "    }\n"
    "    return matches>=3;\n"
    "}\n"
    "// Antialiasing mixes a HUD outline with moving scenery. The blended\n"
    "// fringe is not identical, even though the glyph inside it is. Detect\n"
    "// a nearby stationary, textured region in the original images.\n"
    "bool fixedRegion(vec2 p) {\n"
    "    ivec2 edge=textureSize(current,1)-1;\n"
    "    ivec2 center=ivec2(p*.5);\n"
    "    int stable=0;\n"
    "    vec3 low=vec3(1.),high=vec3(0.);\n"
    "    int radius=max(tile/4,2);\n"
    "    for(int j=-1;j<=1;++j) for(int i=-1;i<=1;++i) {\n"
    "        ivec2 q=clamp(center+ivec2(i,j)*radius,ivec2(0),edge);\n"
    "        vec3 color=texelFetch(current,q,1).rgb;\n"
    "        if(all(equal(color,texelFetch(prior,q,1).rgb))) {\n"
    "            ++stable;\n"
    "            low=min(low,color);\n"
    "            high=max(high,color);\n"
    "        }\n"
    "    }\n"
    "    return stable>=2 && length(high-low)>.12;\n"
    "}\n"
    "void main() {\n"
    "    vec2 p=gl_FragCoord.xy;\n"
    "    vec2 size=vec2(textureSize(current,0));\n"
    "    vec4 a=texelFetch(prior,ivec2(p),0), b=texelFetch(current,ivec2(p),0);\n"
    "    result=phase<.5 ? a : b;\n"
    "    if(texelFetch(cut,ivec2(0),0).r>.5) return;\n"
    "    // Flow is defined on the newer image. Invert the displacement at\n"
    "    // this display time, then sample a single pose to keep edges crisp.\n"
    "    vec2 grid=vec2(textureSize(proposals,0))*float(tile);\n"
    "    vec2 v=textureLod(proposals,p/grid,0.).xy;\n"
    "    vec2 v2=textureLod(proposals,(p+(1.-phase)*v)/grid,0.).xy;\n"
    "    float d=length(v2-v)/float(tile);\n"
    "    v=mix(v,v2,1./(1.+d*d));\n"
    "    if(length(v)<.5) return;\n"
    "    vec2 pa=p-phase*v, pb=pa+v;\n"
    "    if(any(lessThan(min(pa,pb),vec2(0))) || any(greaterThanEqual(max(pa,pb),size))) return;\n"
    "    // Preserve fixed artwork at its original position. Reject it as a\n"
    "    // source for the moving layer too: otherwise a camera pan makes a\n"
    "    // second copy of the HUD beside the first one.\n"
    "    vec2 src=phase<.5 ? pa : pb;\n"
    "    if(fixedPixel(ivec2(p)) || fixedRegion(src) || fixedRegion(p)) return;\n"
    "    // Bilinear filtering touches four texels. Testing only the nearest\n"
    "    // donor can leave a one-pixel copy of a fixed HUD outline.\n"
    "    ivec2 origin=ivec2(floor(src-.5));\n"
    "    ivec2 limit=ivec2(size)-1;\n"
    "    for(int j=0;j<2;++j) for(int i=0;i<2;++i) {\n"
    "        ivec2 tap=clamp(origin+ivec2(i,j),ivec2(0),limit);\n"
    "        if(fixedPixel(tap)) return;\n"
    "    }\n"
    "    result=phase<.5 ? textureLod(prior,src/size,0.) : textureLod(current,src/size,0.);\n"
    "}\n";
static const char motion_cut[] =
    "#version 330\n"
    "uniform sampler2D flow;\n"
    "out vec4 result;\n"
    "void main() {\n"
    "    int changed=0, unmatched=0;\n"
    "    for(int y=0;y<8;++y) for(int x=0;x<8;++x) {\n"
    "        ivec2 p=(ivec2(x,y)*2+1)*textureSize(flow,0)/16;\n"
    "        vec2 m=texelFetch(flow,p,0).zw;\n"
    "        if(abs(m.x)>.14) ++changed;\n"
    "        if(m.y>.10) ++unmatched;\n"
    "    }\n"
    "    result=vec4(changed>=36 && unmatched>=25 ? 1.0 : 0.0);\n"
    "}\n";

typedef struct ScanoutMotion {
    GLuint previous, latest, proposals, field, cut, fbo;
    GLuint estimate, refine, smooth, detect, warp;
    int w, h, tile, path, valid, failed;
    int age, period, matches, pair, delayed;
    uint64_t epoch, deadline;
} ScanoutMotion;
static ScanoutMotion motion;

static void motion_release(void) {
    GLuint textures[] = {motion.previous, motion.latest, motion.field, motion.cut, motion.proposals};
    if (motion.fbo) p_glDeleteFramebuffers(1, &motion.fbo);
    if (motion.previous) glDeleteTextures(5, textures);
    if (p_glDeleteProgram) {
        if (motion.estimate) p_glDeleteProgram(motion.estimate);
        if (motion.refine) p_glDeleteProgram(motion.refine);
        if (motion.smooth) p_glDeleteProgram(motion.smooth);
        if (motion.detect) p_glDeleteProgram(motion.detect);
        if (motion.warp) p_glDeleteProgram(motion.warp);
    }
    motion = (ScanoutMotion){0};
}

static void motion_texture(GLuint *name, int w, int h, int field) {
    if (!*name) glGenTextures(1, name);
    glBindTexture(GL_TEXTURE_2D, *name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, field ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, field ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, field ? 0x881A /* RGBA16F */ : GL_RGBA8,
                 w, h, 0, GL_RGBA, field ? GL_FLOAT : GL_UNSIGNED_BYTE, NULL);
}

static int motion_target(GLuint tex) {
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER, motion.fbo);
    p_glFramebufferTexture2D(PSXGL_FRAMEBUFFER, PSXGL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    return p_glCheckFramebufferStatus(PSXGL_FRAMEBUFFER) == PSXGL_FRAMEBUFFER_COMPLETE;
}

static int motion_ready(int w, int h) {
    if (motion.failed || !p_glGenerateMipmap) return 0;
    if (!motion.warp) {
        motion.estimate = build_program(motion_vs, motion_estimate);
        motion.refine = build_program(motion_vs, motion_refine);
        motion.smooth = build_program(motion_vs, motion_smooth);
        motion.detect = build_program(motion_vs, motion_cut);
        motion.warp = build_program(motion_vs, motion_warp);
        p_glGenFramebuffers(1, &motion.fbo);
    }
    if (w == motion.w && h == motion.h) return 1;
    motion.valid = 0;
    motion.w = w;
    motion.h = h;
    motion.tile = h <= 800 ? 8 : h <= 1600 ? 16 : 32;
    const int t = motion.tile;
    p_glActiveTexture(PSXGL_TEXTURE0);
    motion_texture(&motion.previous,w,h,0);
    motion_texture(&motion.latest,w,h,0);
    motion_texture(&motion.proposals,(w+t-1)/t,(h+t-1)/t,1);
    motion_texture(&motion.field,(w+t-1)/t,(h+t-1)/t,1);
    motion_texture(&motion.cut,1,1,0);
    glBindTexture(GL_TEXTURE_2D,0);
    const int ok = motion.estimate && motion.refine && motion.smooth && motion.detect && motion.warp && motion.fbo &&
        motion_target(motion.previous) && motion_target(motion.latest) &&
        motion_target(motion.proposals) && motion_target(motion.field) && motion_target(motion.cut);
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER,0);
    if (!ok) {
        fprintf(stderr,"Frame interpolation unavailable: GL programs or targets could not be created.\n");
        motion_release();
        motion.failed = 1;
    }
    return ok;
}

static void motion_pass(GLuint program, GLuint target, int w, int h, float phase) {
    if (target) (void)motion_target(target);
    else p_glBindFramebuffer(PSXGL_FRAMEBUFFER,0);
    glViewport(0,0,w,h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    p_glUseProgram(program);
    const GLuint flow = program == motion.detect ? motion.proposals : motion.field;
    const GLuint textures[] = {motion.previous, motion.latest, flow, motion.cut, motion.proposals};
    const char *names[] = {"prior", "current", "flow", "cut", "proposals"};
    for (int i=0;i<5;i++) {
        const GLint u = p_glGetUniformLocation(program,names[i]);
        if (u < 0) continue;
        p_glActiveTexture(PSXGL_TEXTURE0+i);
        glBindTexture(GL_TEXTURE_2D,textures[i]);
        p_glUniform1i(u,i);
    }
    p_glUniform1i(p_glGetUniformLocation(program,"tile"),motion.tile);
    p_glUniform1f(p_glGetUniformLocation(program,"phase"),phase);
    p_glBindVertexArray(s_present_vao);
    glDrawArrays(GL_TRIANGLES,0,3);
    p_glBindVertexArray(0);
    p_glUseProgram(0);
    for (int i=4;i>=0;i--) {
        p_glActiveTexture(PSXGL_TEXTURE0+i);
        glBindTexture(GL_TEXTURE_2D,0);
    }
}

static void motion_draw(float phase) {
    if (phase > 0.f && phase < 1.f) {
        motion_pass(motion.warp,0,motion.w,motion.h,phase);
    } else {
        (void)motion_target(phase == 0.f ? motion.previous : motion.latest);
        p_glBindFramebuffer(PSXGL_DRAW_FRAMEBUFFER,0);
        glDisable(GL_SCISSOR_TEST);
        p_glBlitFramebuffer(0,0,motion.w,motion.h,0,0,motion.w,motion.h,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,0);
    }
}

/* Classify actual source changes, not the refresh rate. A 60 Hz game
 * may update a fixed framebuffer. An unchanged address with no display
 * writes marks a repeat. Lock after two matching intervals and unlock
 * immediately on a different interval or discontinuity. Guest fields
 * can arrive late under load. A late field cannot request extra swaps. */
static void motion_present(int path, int repeat, int w, int h, int linear,
                           int dx, int dy, int dw, int dh) {
    if (atomic_load(&s_motion_enabled)) atomic_fetch_add(&s_motion_fields,1);
    const GeometryTiming t = s_geometry_replay_timing;
    if (!gl_renderer_scanout_motion() || !s_pt_on || !rt_on_render_thread() ||
        !t.midpoint_ns || t.native_ns <= t.midpoint_ns || !t.interval_ns ||
        t.epoch != atomic_load(&s_display_rate_epoch) || s_hold_kind != HOLD_DRAWABLE ||
        w <= 0 || h <= 0 || w != s_hold_tw || h != s_hold_th ||
        postfx_active() || GL_REMIX_ACTIVE() || psx_host_ui_capture_active() ||
        psx_openxr_session_active() ||
        !motion_ready(w,h)) {
        motion.valid = 0;
        layers.armed=layers.pending=0;
        layers.frame[layers.index].failed=1;
        gl_swap_with_osd();
        return;
    }
    const uint64_t field = t.native_ns - t.midpoint_ns;
    const int continuous = motion.valid && path == motion.path && motion.epoch == t.epoch &&
        t.midpoint_ns > motion.deadline && t.midpoint_ns - motion.deadline < field*4;
    motion.valid = 1;
    motion.path = path;
    motion.epoch = t.epoch;
    motion.deadline = t.midpoint_ns;
    if (!continuous) {
        motion.matches = motion.age = motion.period = motion.pair = motion.delayed = 0;
        repeat = 0;
    }
    if (motion.age < 3) ++motion.age;
    const int second = repeat && motion.pair;
    const int owed = !repeat && (motion.pair || motion.delayed);
    motion.pair = 0;
    motion.delayed = 0;
    if (repeat) atomic_fetch_add(&s_motion_repeats,1);
    if (!repeat) {
        atomic_fetch_add(&s_motion_sources,1);
        if (continuous) {
            if (motion.age != motion.period) {
                motion.period = motion.age;
                motion.matches = 1;
            } else if (motion.matches < 2) ++motion.matches;
        }
        motion.age = 0;
        const GLuint prior = motion.previous;
        motion.previous = motion.latest;
        motion.latest = prior;
        p_glActiveTexture(PSXGL_TEXTURE0);
        p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,s_hold_fbo);
        glBindTexture(GL_TEXTURE_2D,motion.latest);
        glCopyTexSubImage2D(GL_TEXTURE_2D,0,0,0,0,0,w,h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glGenerateMipmap(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D,0);
        p_glBindFramebuffer(PSXGL_READ_FRAMEBUFFER,0);
    } else if (motion.age >= motion.period) motion.matches = 0;

    const int first = !repeat && motion.matches == 2 && motion.period == 2;
    const int single = !repeat && motion.matches == 2 && motion.period == 1;
    const int use_layers = repeat ? 0 : layer_finish(path,single,continuous,t.epoch,dx,dy,dw,dh);
    /* At most one extra swap per field. Require space for BOTH slots
     * before building anything. Never make the endpoint an expiring
     * optional image or hold up the game waiting for a free slot. */
    const int double_rate = (first || second || single || owed) && t.interval_ns <= field/2 + 100000 &&
        rt_now_ns() < t.midpoint_ns + field/2 && pt_optional_room();
    /* The next field after a midpoint can unexpectedly contain a new
     * picture. Show the prior endpoint before the new one. With one
     * slot per field carry a single-field delay until the next repeat. */
    if (owed) {
        motion_draw(0.f);
        gl_swap_with_osd();
        if (double_rate) {
            motion_draw(1.f);
            s_motion_due = (s_native_shown_ns ? s_native_shown_ns : rt_now_ns()) + field/2;
            gl_swap_with_osd();
        } else motion.delayed = 1;
        return;
    }
    if (use_layers<0 || (!first && !double_rate)) {
        gl_swap_with_osd();
        return;
    }
    if (!second && !use_layers) {
        const int tile = motion.tile;
        motion_pass(motion.estimate,motion.proposals,(w+tile-1)/tile,(h+tile-1)/tile,0);
        motion_pass(motion.refine,motion.field,(w+tile-1)/tile,(h+tile-1)/tile,0);
        motion_pass(motion.detect,motion.cut,1,1,0);
        motion_pass(motion.smooth,motion.proposals,(w+tile-1)/tile,(h+tile-1)/tile,0);
    }
    if (first) motion.pair = 1;
    if (double_rate && rt_now_ns() < t.midpoint_ns + field/2) {
        if (use_layers) layer_present(path,linear,dx,dy,dw,dh);
        else motion_draw(second ? .75f : first ? .25f : .5f);
        atomic_fetch_add(&s_display_rate_armed,1);
        gl_swap_with_osd_kind(1);
        /* A free slot remains for the following native present. The
         * regular 30-to-60 midpoint is the endpoint of the first field. */
        motion_draw(first ? .5f : 1.f);
        s_motion_due = (s_native_shown_ns ? s_native_shown_ns : rt_now_ns()) + field/2;
        gl_swap_with_osd_kind(first);
        atomic_fetch_add(&s_display_rate_submitted,1);
    } else if (first) {
        motion_draw(.5f);
        gl_swap_with_osd_kind(1);
    } else {
        p_glBindFramebuffer(PSXGL_FRAMEBUFFER,0);
        glViewport(0,0,w,h);
        gl_swap_with_osd();
    }
}
