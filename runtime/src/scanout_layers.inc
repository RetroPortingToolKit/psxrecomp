// SPDX-License-Identifier: MIT
// On layered 2D scenes the final image loses the obscured part of each
// sprite. Mirror the real batches into a private midpoint while the exact
// textures and palettes are still bound. Never defer reads of mutable VRAM.
// Retain only positions and sprite signatures across source pictures.
enum { MOTION_BUCKETS = 4096, MOTION_QUADS = 8192, MOTION_RADIUS = 16,
       MOTION_RUNNER_UP = 3*MOTION_RADIUS/2 };
typedef struct {
    int index, best, second; // one-based index, squared pixel distances
} MotionChoice;
typedef struct {
    uint64_t key;
    int x, y, next;
    MotionChoice claim;
} MotionQuad;
typedef struct {
    int vertex, right, bottom, source;
} MotionPiece;
typedef struct {
    MotionQuad quad[MOTION_QUADS];
    int head[MOTION_BUCKETS];
    int count, triangles, matches, moved, failed, ambiguous, conflicts;
    int clear_y, clear_end;
    float clear[3];
} MotionLayer;
static struct {
    MotionLayer frame[2];
    unsigned index;
    GLuint fbo, color, stencil;
    int w, h, scale, wide, armed, started;
    int x, y, right, bottom, pending, pending_x, pending_y, pending_w, pending_h;
    uint64_t epoch;
    MotionPiece pieces[TEXBATCH_MAXV/6];
    float vertices[TEXBATCH_MAXV*TEXV];
} layers;

static void layer_release(void) {
    pass_free_color_fbo(&layers.color,&layers.stencil,&layers.fbo,&layers.w,&layers.h);
    memset(&layers,0,sizeof layers);
}

// Only translate whole, axis-aligned pairs. Animated artwork that no
// longer matches its source cell keeps the new pose. Coordinates are
// relative to the draw area to account for flipped framebuffer pages.
static int layer_quad(const float *v, int *x, int *y, int *right, int *bottom,
                      uint64_t *signature) {
    float l=v[0], r=l, t=v[1], b=t;
    for (int i=1;i<6;i++) {
        const float *p=v+i*TEXV;
        l=fminf(l,p[0]); r=fmaxf(r,p[0]);
        t=fminf(t,p[1]); b=fmaxf(b,p[1]);
    }
    if (r<=l || b<=t || r-l>1024 || b-t>512) return 0;
    unsigned mask=0, first=0;
    uint64_t key=14695981039346656037ull;
    for (int i=0;i<6;i++) {
        const float *p=v+i*TEXV;
        if ((p[0]!=l && p[0]!=r) || (p[1]!=t && p[1]!=b) ||
            p[19]!=0 || memcmp(v+8,p+8,6*sizeof(float))) return 0;
        unsigned corner=(p[0]==r)+2u*(p[1]==b);
        if (mask & (1u<<corner)) return 0;
        mask |= 1u<<corner;
        if (i==2) { first=mask; mask=0; }
        uint64_t uv; memcpy(&uv,p+2,sizeof uv);
        key=(key^uv^corner)*1099511628211ull;
    }
    if ((first|mask)!=15 || ((first&mask)!=6 && (first&mask)!=9)) return 0;
    for (int i=8;i<=13;i++) key=(key^(unsigned)v[i])*1099511628211ull;
    key=(key^(unsigned)(r-l))*1099511628211ull;
    key=(key^(unsigned)(b-t))*1099511628211ull;
    *x=(int)l-s_area_x1; *y=(int)t-s_area_y1;
    *right=(int)r-s_area_x1; *bottom=(int)b-s_area_y1;
    *signature=key^(key>>32);
    return 1;
}

// An animated pose can reuse an atlas cell for a different body part.
// Moving its pieces independently makes the new artwork overlap itself.
// Group adjacent pieces of the same palette, including regular tiles.
// A scrolling strip can gain a new tile at its edge. Use a majority
// vote with cancellation so a few missing matches don't split it.
typedef struct {
    int start, l, t, r, b, dx, dy, votes;
} MotionPose;

static void layer_move_pose(MotionLayer *next, float *v, int end, const MotionPose *pose) {
    const int pieces=(end-pose->start)/6;
    if (!(pose->dx || pose->dy) || pose->votes*4 < pieces*3) return;
    for (int k=pose->start;k<end;k++) {
        v[k*TEXV]+=pose->dx*.5f;
        v[k*TEXV+1]+=pose->dy*.5f;
    }
    next->moved+=pieces;
}

static void layer_offer(MotionChoice *choice, int index, int d) {
    if (!choice->index || d<choice->best) {
        choice->second=choice->index ? choice->best : MOTION_RUNNER_UP*MOTION_RUNNER_UP;
        choice->index=index;
        choice->best=d;
    } else if (d<choice->second) {
        choice->second=d;
    }
}

// Match Ape's near-tie rule without taking square roots. Beyond two
// pixels the runner-up must be at least 1.5 times as far away.
static int layer_clear_choice(MotionChoice choice) {
    return choice.index && choice.best<choice.second &&
           (choice.best<=4 || 9*choice.best<=4*choice.second);
}

static void layer_match(MotionLayer *next, MotionLayer *prev, float *v, int n) {
    next->triangles+=n/3;
    const int base=next->count;
    for (int i=0;i+6<=n;i+=3) {
        float *q=v+i*TEXV;
        int x,y,r,b;
        uint64_t key;
        if (!layer_quad(q,&x,&y,&r,&b,&key)) continue;
        if (next->count>=MOTION_QUADS) { next->failed=1; return; }
        const int bucket=(int)(key&(MOTION_BUCKETS-1));
        MotionQuad *entry=&next->quad[next->count++];
        *entry=(MotionQuad){key,x,y,next->head[bucket],{0}};
        next->head[bucket]=next->count;
        MotionPiece *piece=&layers.pieces[next->count-base-1];
        *piece=(MotionPiece){i,r,b,0};
        MotionChoice source={0};
        int count=0;
        for (int j=prev->head[bucket];j && ++count<=128;) {
            const int index=j;
            const MotionQuad *a=&prev->quad[j-1];
            j=a->next;
            if (a->key!=key) continue;
            int u=a->x-x, w=a->y-y, d=u*u+w*w;
            // A competitor just outside the travel limit can still be a near tie.
            if (d<=MOTION_RUNNER_UP*MOTION_RUNNER_UP) layer_offer(&source,index,d);
        }
        // Never substitute a farther source when the nearest was already
        // claimed. Earlier batches have drawn with their original textures.
        if (count<=128 && source.index && source.best<=MOTION_RADIUS*MOTION_RADIUS) {
            if (!layer_clear_choice(source)) {
                next->ambiguous++;
            } else {
                MotionChoice *claim=&prev->quad[source.index-1].claim;
                if (claim->index) next->conflicts++;
                if (!claim->index || claim->index>base) {
                    layer_offer(claim,next->count,source.best);
                    piece->source=source.index;
                }
            }
        }
        i+=3;
    }

    // Resolve competing claims before translating any part of a pose.
    MotionPose pose={0};
    int end=0;
    for (int k=base;k<next->count;k++) {
        const MotionPiece *piece=&layers.pieces[k-base];
        const int i=piece->vertex, r=piece->right, b=piece->bottom;
        const float *q=v+i*TEXV;
        const int x=next->quad[k].x, y=next->quad[k].y;
        const MotionQuad *a=piece->source ? &prev->quad[piece->source-1] : NULL;
        const int winner=a && a->claim.index==k+1;
        const int matched=winner && layer_clear_choice(a->claim);
        if (winner && !matched) next->ambiguous++;
        const int dx=matched ? a->x-x : 0, dy=matched ? a->y-y : 0;
        next->matches+=matched;
        const float *first=v+pose.start*TEXV;
        const int connected=end && end==i && q[10]==first[10] && q[11]==first[11] &&
            x<pose.r+(r-x) && r>pose.l-(r-x) && y<pose.b+(b-y) && b>pose.t-(b-y);
        if (!connected) {
            layer_move_pose(next,v,end,&pose);
            pose=(MotionPose){i,x,y,r,b,dx,dy,matched};
        } else {
            if (matched) {
                if (!pose.votes) { pose.dx=dx; pose.dy=dy; }
                pose.votes+=(pose.dx==dx && pose.dy==dy) ? 1 : -1;
            }
            if (x<pose.l) pose.l=x;
            if (r>pose.r) pose.r=r;
            if (y<pose.t) pose.t=y;
            if (b>pose.b) pose.b=b;
        }
        end=i+6;
    }
    layer_move_pose(next,v,end,&pose);
}

// A GP0 fill is a clear, separate from the sprite/triangle batches.
// Retain its colour only for the page it initialized this field.
static void layer_background(int y, int h, float r, float g, float b) {
    if (!s_pt_on || !rth_replaying() || !gl_renderer_scanout_motion()) return;
    MotionLayer *next=&layers.frame[layers.index];
    if (layers.started) { next->failed=1; return; }
    next->clear_y=y;
    next->clear_end=y+h;
    next->clear[0]=r; next->clear[1]=g; next->clear[2]=b;
}

// Called after the final use of this batch, before hr_end(). The draw
// uses a private VBO upload and private target. No depth or mask reads.
static void layer_batch(const float *vertices, int n, int textured, int semi,
                        int mask, int gate, int unsupported) {
    if (!s_pt_on || !rth_replaying() || !gl_renderer_scanout_motion()) return;
    MotionLayer *next=&layers.frame[layers.index];
    if (next->failed) return;
    if (unsupported || s_mask_check || s_bcls_on || s_hiw || n>TEXBATCH_MAXV ||
        layers.epoch!=atomic_load(&s_display_rate_epoch)) { next->failed=1; return; }
    if (textured) {
        memcpy(layers.vertices,vertices,(size_t)n*TEXV*sizeof(float));
        layer_match(next,&layers.frame[1-layers.index],layers.vertices,n);
    }
    if (!layers.armed || next->failed) return;
    int wide=layers.wide, scale=layers.scale;
    if (scale!=s_out_scale || (wide && (!g_wide_cur || wide!=g_wide_w))) {
        next->failed=1; return;
    }
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER,layers.fbo);
    glViewport(0,0,layers.w,layers.h);
    if (!layers.started) {
        // The display may still be scanning the preceding page. Clear
        // only the draw page and keep the pending midpoint until its flip.
        layers.x=wide ? 0 : s_area_x1;
        layers.y=s_area_y1;
        layers.right=wide ? wide : s_area_x2+1;
        layers.bottom=s_area_y2+1;
        glEnable(GL_SCISSOR_TEST);
        glScissor(layers.x*scale,layers.y*scale,
                  (layers.right-layers.x)*scale,(layers.bottom-layers.y)*scale);
        if (next->clear_y<=layers.y && next->clear_end>=layers.bottom)
            glClearColor(next->clear[0],next->clear[1],next->clear[2],0);
        else glClearColor(0,0,0,0);
        glStencilMask(0xff);
        glClearStencil(0);
        glClear(GL_COLOR_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);
        layers.started=1;
    }
    if (s_area_y1<layers.y || s_area_y2>=layers.bottom ||
        (!wide && (s_area_x1<layers.x || s_area_x2>=layers.right))) {
        next->failed=1; return;
    }
    glEnable(GL_SCISSOR_TEST);
    GLint offset=textured?s_tex_uXoff:s_geo_uXoff;
    GLint half=textured?s_tex_uXhalf:s_geo_uXhalf;
    GLint stretch=textured?s_tex_uXscale:s_geo_uXscale;
    GLint center=textured?s_tex_uXcenter:s_geo_uXcenter;
    if (wide) {
        HiCmd c={0};
        hiw_wide_set(&c,gate);
        glScissor(c.wsx*scale,c.wsy*scale,c.wsw*scale,c.wsh*scale);
        p_glUniform1f(offset,(float)c.wdx);
        p_glUniform1f(half,wide*.5f);
        p_glUniform1f(stretch,c.wscale);
        p_glUniform1f(center,c.wcenter);
    } else {
        glScissor(s_area_x1*scale,s_area_y1*scale,
                  (s_area_x2-s_area_x1+1)*scale,(s_area_y2-s_area_y1+1)*scale);
    }
    if (textured) {
        p_glBufferData(PSXGL_ARRAY_BUFFER,(ptrdiff_t)((size_t)n*TEXV*sizeof(float)),
                       layers.vertices,PSXGL_STREAM_DRAW);
        tex_draw_passes_ex(n,semi,mask,0,0,0);
    } else {
        // gpu_flat_rect uses a separate full-width pass for covering
        // backgrounds and fades. Mirror the same extent here.
        if (wide && s_wide_suppress) {
            memcpy(layers.vertices,vertices,(size_t)n*6*sizeof(float));
            for (int i=0;i<n;++i)
                layers.vertices[i*6]=vertices[i*6]<=g_wide_cur_base ? 0.f : (float)wide;
            p_glUniform1f(offset,0);
            p_glUniform1f(stretch,1);
            p_glBufferData(PSXGL_ARRAY_BUFFER,(ptrdiff_t)((size_t)n*6*sizeof(float)),
                           layers.vertices,PSXGL_STREAM_DRAW);
        }
        if (semi>=0) apply_psx_blend(semi); else glDisable(GL_BLEND);
        mask_stencil_ex(mask,0);
        glDrawArrays(GL_TRIANGLES,0,n);
    }
    if (wide) {
        p_glUniform1f(offset,0);
        p_glUniform1f(half,512);
        p_glUniform1f(stretch,1);
        p_glUniform1f(center,0);
    }
}

static int layer_finish(int path, int single, int continuous, uint64_t epoch,
                        int dx, int dy, int dw, int dh) {
    MotionLayer *now=&layers.frame[layers.index];
    int wide=path==GL_PRES_WIDE ? g_wide_w : 0;
    int planar=!now->failed && now->count>=8 && now->count*10>=now->triangles*4;
    if (wide) dx=0;
    int built=planar && layers.armed && layers.started && single && continuous &&
        layers.epoch==epoch && layers.wide==wide && layers.scale==s_out_scale &&
        now->matches*3>=now->count*2 && now->moved>0;
    int ready=built && layers.right-layers.x==dw && layers.bottom-layers.y==dh;
    int direct=ready && layers.x==dx && layers.y==dy;
    int separate=layers.right<=dx || dx+dw<=layers.x ||
                 layers.bottom<=dy || dy+dh<=layers.y;
    int usable=direct || (layers.pending && single && continuous &&
        layers.epoch==epoch && layers.wide==wide && layers.scale==s_out_scale &&
        layers.pending_x==dx && layers.pending_y==dy && layers.pending_w==dw &&
        layers.pending_h==dh && layers.started && !now->failed && separate);
    layers.pending=ready && separate;
    layers.pending_x=layers.x; layers.pending_y=layers.y;
    layers.pending_w=dw; layers.pending_h=dh;
    atomic_store(&s_motion_quads,now->count);
    atomic_store(&s_motion_triangles,now->triangles);
    atomic_store(&s_motion_matches,now->matches);
    atomic_store(&s_motion_moved,now->moved);
    atomic_store(&s_motion_ambiguous,now->ambiguous);
    atomic_store(&s_motion_conflicts,now->conflicts);
    layers.index=1-layers.index;
    MotionLayer *fresh=&layers.frame[layers.index];
    memset(fresh->head,0,sizeof fresh->head);
    fresh->clear_end=0;
    fresh->count=fresh->triangles=fresh->matches=fresh->moved=fresh->failed=0;
    fresh->ambiguous=fresh->conflicts=0;
    layers.epoch=epoch;
    layers.started=layers.armed=0;
    if (planar && single && s_out_scale<=4 && !s_hiw) {
        layers.wide=wide; layers.scale=s_out_scale;
        int w=(wide?wide:VRAM_W)*s_out_scale, h=VRAM_H*s_out_scale;
        layers.armed=pass_make_color_fbo(&layers.color,&layers.stencil,&layers.fbo,
            &layers.w,&layers.h,w,h,GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE);
        p_glBindFramebuffer(PSXGL_FRAMEBUFFER,0);
    }
    // A missing page or a pose change must not switch from intact
    // sprites to deforming the flattened picture for a single frame.
    return usable ? 1 : planar && single ? -1 : 0;
}

static void layer_present(int path,int linear,int x,int y,int w,int h) {
    glDisable(GL_SCISSOR_TEST);
    present_target_quad(layers.color,(float)(layers.w/layers.scale),VRAM_H,
        path==GL_PRES_WIDE ? 0 : x,y,w,h,linear,
        s_native_surface_rect[0],s_native_surface_rect[1],
        s_native_surface_rect[2],s_native_surface_rect[3],1,1,layers.scale);
    atomic_fetch_add(&s_motion_layers,1);
}
