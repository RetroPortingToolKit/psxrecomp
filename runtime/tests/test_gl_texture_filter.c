/* Real GL fixture, sharing the source-owned renderer stubs and setup helpers. */
#define main scale_fixture_main
#include "test_gl_scale_invariance.c"
#undef main
void gpu_hd_textures_track_upload(int x, int y, int w, int h, const uint16_t* words) {
    (void)x; (void)y; (void)w; (void)h; (void)words;
}
void gpu_hd_textures_begin_upload(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
}
void gpu_hd_textures_begin_copy(int sx, int sy, int dx, int dy, int w, int h) {
    (void)sx; (void)sy; (void)dx; (void)dy; (void)w; (void)h;
}
void gpu_hd_textures_end_copy(void) {}
void gpu_hd_textures_invalidate(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
}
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

static void upload_checker(int depth,int stp) {
    uint16_t page[128*128], palette[256];
    for(int i=0;i<256;++i) palette[i]=0x03e0;
    palette[1]=0x001f; palette[2]=0x7c00 | (stp?0x8000:0);
    const int pitch=depth==0?32:depth==1?64:128;
    for(int y=0;y<128;++y) for(int x=0;x<pitch;++x) {
        uint16_t p=0;
        if(depth==2) p=((x+y)&1)?palette[1]:palette[2];
        else {
            int bits=depth==0?4:8, count=16/bits;
            for(int n=0;n<count;++n) p|=(uint16_t)((((x*count+n+y)&1)?1:2)<<(n*bits));
        }
        page[y*pitch+x]=p;
    }
    glb_vram_transfer_in(512,0,pitch,128,page);
    glb_vram_transfer_in(512,256,256,1,palette);
}
static void triangle(int mode,int depth,int shift,int tracked) {
    glb_set_texture_filter(mode);
    glb_set_draw_area(0,0,319,239); glb_set_draw_offset(0,0);
    glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
    glb_set_color_modulation(128,128,128,1);
    glb_fill_rect(0,0,64,64,0x03e0);
    glb_set_precise_triangle(tracked,20<<16,20<<16,44<<16,20<<16,20<<16,44<<16);
    glb_draw_textured_triangle(20,20,shift,0,44,20,127+shift,0,20,44,shift,127,512,256,(uint16_t)(8|(depth<<7)));
    gl_renderer_sync_cpu();
    check(gl_renderer_fbo_peek(0,0,64,64,peek),"filter readback");
}
static int chroma(void) {
    int total=0;
    for(int y=23;y<29;++y) for(int x=23;x<29;++x) {
        uint16_t c=peek[y*64+x]; total+=abs((c&31)-((c>>10)&31));
        check(((c>>5)&31)==0,"palette decode does not pick unrelated green entries");
    }
    return total;
}
static void atlas_edge(int depth) {
    uint16_t page[256*256], palette[256];
    const int word_pixels=depth==0?4:depth==1?2:1, pitch=256/word_pixels;
    for(int i=0;i<256;++i) palette[i]=0x03e0;
    palette[2]=0x7c00;
    for(int y=0;y<256;++y) for(int x=0;x<pitch;++x) {
        const int inside=y<127 && x<128/word_pixels;
        page[y*pitch+x]=depth==0?(inside?0x2222:0x1111):depth==1?(inside?0x0202:0x0101):(inside?0x7c00:0x03e0);
    }
    glb_vram_transfer_in(512,0,pitch,256,page);
    glb_vram_transfer_in(512,256,256,1,palette);
    glb_set_texture_filter(2); glb_fill_rect(0,0,64,64,0x001f);
    // The first covered pixel lies barely inside the triangle. Its footprint
    // extends below UV zero; wrapping before clamping would sample green at 255.
    const int fraction=64881; // 0.99 pixels; renderer adds half a pixel
    glb_set_precise_triangle(1,(20<<16)+fraction,(20<<16)+fraction,
        (44<<16)+fraction,(20<<16)+fraction,(20<<16)+fraction,(44<<16)+fraction);
    glb_draw_textured_triangle(20,20,0,0,44,20,127,0,20,44,0,127,512,256,(uint16_t)(8|(depth<<7)));
    gl_renderer_sync_cpu();
    check(gl_renderer_fbo_peek(0,0,64,64,peek),"atlas-edge readback");
    check((peek[21*64+21]&0x7fff)==0x7c00,"footprint clamps before wrapping into far atlas row");
}
/* Bilinear neighbours at a 256-texel page edge. A sprite whose last texel is
 * u/v=255 is red there and blue only on its own first column/row: wrapping a
 * neighbour to 0 before the prim clamp lands on that blue edge (#719). A
 * sprite that genuinely wraps past 255 must keep reading the wrapped texels. */
static void page_edge(int depth) {
    uint16_t page[256*256], palette[256];
    const int word_pixels=depth==0?4:depth==1?2:1, pitch=256/word_pixels;
    for(int i=0;i<256;++i) palette[i]=0x001f;
    palette[1]=0x7c00; palette[2]=0x03e0;
    for(int y=0;y<256;++y) for(int x=0;x<256;++x) {
        const int index=(x==224 || y==224) ? 1 : x<16 ? 2 : 3;
        const uint16_t texel=depth==2 ? palette[index] : (uint16_t)index;
        uint16_t* word=&page[y*pitch+x/word_pixels];
        if(depth==2) *word=texel;
        else {
            const int bits=16/word_pixels, shift=(x%word_pixels)*bits;
            if(x%word_pixels==0) *word=0;
            *word|=(uint16_t)(texel<<shift);
        }
    }
    glb_vram_transfer_in(512,0,pitch,256,page);
    glb_vram_transfer_in(512,256,256,1,palette);
    glb_set_draw_area(0,0,319,239); glb_set_draw_offset(0,0);
    glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
    glb_set_color_modulation(128,128,128,1);
    const uint16_t tp=(uint16_t)(8|(depth<<7));
    for(int mode=0;mode<2;++mode) {
        glb_set_texture_filter(mode);
        glb_fill_rect(0,0,128,64,0);
        /* 2x magnified, so the edge pixels' footprints reach past 255. */
        glb_draw_textured_rect_scaled(20,0,64,64,224,224,256,256,512,256,tp);
        glb_draw_textured_rect_scaled(90,40,32,8,248,0,264,4,512,256,tp);
        gl_renderer_sync_cpu();
        check(gl_renderer_fbo_peek(0,0,128,64,peek),"page-edge readback");
        int seam=0, wrapped=0;
        for(int i=4;i<64;++i) {
            seam+=(peek[i*128+83]&0x7fff)!=0x001f;
            seam+=(peek[63*128+20+i]&0x7fff)!=0x001f;
        }
        for(int y=40;y<48;++y) for(int x=108;x<120;++x)
            wrapped+=(peek[y*128+x]&0x7fff)!=0x03e0;
        printf("page-edge depth=%d filter=%d seam=%d wrapped=%d\n",depth,mode,seam,wrapped);
        check(seam==0,"page-edge neighbours do not wrap to the prim's far side");
        check(wrapped==0,"a sprite past u=255 still samples the wrapped texels");
    }
    glb_set_texture_filter(0);
}
/* Closed gaps (PGXP seam width) move a triangle's edges outward. The added
 * pixels show the triangle's own edge texel: never the next tile's in the same
 * page, nor, below u/v = 0, the far side of its own. */
static void seam_edges(int depth) {
    static const int corner[2]={0,64};      /* a tile at the page edge, and one inside it */
    uint16_t page[256*256], palette[256];
    const int word_pixels=depth==0?4:depth==1?2:1, pitch=256/word_pixels, bits=16/word_pixels;
    for(int i=0;i<256;++i) palette[i]=0x001f;
    palette[1]=0x7c00;
    for(int c=0;c<2;++c) for(int far_side=0;far_side<2;++far_side) {
        const int at=corner[c];
        /* Red around the tile. Its last column and row too in the second pass:
         * that is what a wrapped coordinate would show at the first ones. */
        for(int y=0;y<256;++y) for(int x=0;x<256;++x) {
            const int last=far_side && (x==at+15 || y==at+15);
            const int in=x>=at && x<at+16 && y>=at && y<at+16 && !last;
            uint16_t* word=&page[y*pitch+x/word_pixels];
            if(depth==2) { *word=palette[in]; continue; }
            if(x%word_pixels==0) *word=0;
            *word|=(uint16_t)(in<<((x%word_pixels)*bits));
        }
        glb_vram_transfer_in(512,0,pitch,256,page);
        glb_vram_transfer_in(512,256,256,1,palette);
        for(int perspective=0;perspective<2;++perspective) for(int width=1;width<=2;++width) {
            static uint32_t image[2][64*64*16];
            int grown[2]={0,0}, stray=0;
            for(int on=0;on<2;++on) {
                int w=0,h=0;
                gl_renderer_set_pgxp_seam(on?width:0);
                glb_set_texture_filter(0);
                glb_set_draw_area(0,0,319,239); glb_set_draw_offset(0,0);
                glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
                glb_set_color_modulation(128,128,128,1);
                glb_fill_rect(0,0,64,64,0x03e0);
                static const float X[4]={10.3f,42.6f,8.4f,45.7f}, Y[4]={9.6f,12.2f,43.1f,47.4f};
                for(int half=0;half<2;++half) {
                    int px[3],py[3],fx[3],fy[3],u[3],v[3];
                    for(int i=0;i<3;++i) {
                        const int k=i+half;
                        fx[i]=(int)(X[k]*65536); fy[i]=(int)(Y[k]*65536);
                        px[i]=fx[i]>>16; py[i]=fy[i]>>16;
                        u[i]=at+(k&1)*16; v[i]=at+(k>>1)*16;
                    }
                    glb_set_precise_triangle(1,fx[0],fy[0],fx[1],fy[1],fx[2],fy[2]);
                    glb_set_depth_triangle(1,2000.0f+half,2000.0f+half,2000.0f+half);
                    if(perspective) glb_set_perspective_triangle(1,0.5f,0.5f,0.5f);
                    glb_draw_textured_triangle(px[0],py[0],u[0],v[0],px[1],py[1],u[1],v[1],
                        px[2],py[2],u[2],v[2],512,256,(uint16_t)(8|(depth<<7)));
                }
                const int got=gl_renderer_read_display_hires(0,0,64,64,image[on],64*64*16,&w,&h);
                check(got==256*256,"seam readback");
                for(int i=0;i<got;++i) grown[on]+=((image[on][i]>>8)&255)<128;
            }
            /* The first column and row grow in blue, the last ones in red. */
            for(int i=0;i<256*256;++i) {
                const int covered=((image[0][i]>>8)&255)<128, red=((image[1][i]>>16)&255)>128;
                if(!covered && red && (!far_side || (i%256<140 && i/256<140))) ++stray;
            }
            printf("seam depth=%d corner=%d far=%d perspective=%d width=%d pixels=%d->%d stray=%d\n",
                depth,at,far_side,perspective,width,grown[0],grown[1],stray);
            check(grown[1]>grown[0],"the gap is closed: the tile covers more pixels");
            check(stray==0,"the added pixels show the tile's own edge");
        }
    }
    gl_renderer_set_pgxp_seam(0);
}
/* A red tile whose coordinates end on the first texel of the blue tile beside
 * it. A filter moves the sample point and a widened edge adds pixels; neither
 * may show the blue tile instead, or cut the red one where the neighbour is
 * clear. (A filtered last texel still blends with what is beside it.) */
static void next_tile(void) {
    enum { N=64, PX=N*4 };
    static uint32_t image[2][PX*PX];
    static uint8_t plain[PX*PX];
    static uint16_t page[256*256];
    for(int filter=0;filter<4;++filter) for(int perspective=0;perspective<2;++perspective)
    for(int width=0;width<3;++width) {
        int blue=0,added_blue=0,added=0,cut=0;
        for(int clear=0;clear<2;++clear) {
            for(int y=0;y<256;++y) for(int x=0;x<256;++x)
                page[y*256+x]=x>=64 && x<80 && y>=64 && y<80 ? 0x001f : clear ? 0 : 0x7c00;
            glb_vram_transfer_in(512,0,256,256,page);
            gl_renderer_set_pgxp_seam(width);
            glb_set_texture_filter(filter);
            glb_set_draw_area(0,0,319,239); glb_set_draw_offset(0,0);
            glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
            glb_set_color_modulation(128,128,128,1);
            glb_fill_rect(0,0,N,N,0x03e0);
            static const float X[4]={10.3f,42.6f,8.4f,45.7f}, Y[4]={9.6f,12.2f,43.1f,47.4f};
            for(int half=0;half<2;++half) {
                int px[3],py[3],fx[3],fy[3],u[3],v[3];
                for(int i=0;i<3;++i) {
                    const int k=i+half;
                    fx[i]=(int)(X[k]*65536); fy[i]=(int)(Y[k]*65536);
                    px[i]=fx[i]>>16; py[i]=fy[i]>>16;
                    u[i]=64+(k&1)*16; v[i]=64+(k>>1)*16;
                }
                glb_set_precise_triangle(1,fx[0],fy[0],fx[1],fy[1],fx[2],fy[2]);
                glb_set_depth_triangle(1,2000.0f+half,2000.0f+half,2000.0f+half);
                if(perspective) glb_set_perspective_triangle(1,0.5f,0.5f,0.5f);
                glb_draw_textured_triangle(px[0],py[0],u[0],v[0],px[1],py[1],u[1],v[1],
                    px[2],py[2],u[2],v[2],512,256,8|(2<<7));
            }
            int w=0,h=0;
            check(gl_renderer_read_display_hires(0,0,N,N,image[clear],PX*PX,&w,&h)==PX*PX,"next tile readback");
        }
        for(int i=0;i<PX*PX;++i) {
            const uint32_t c=image[0][i];
            const int covered=((c>>8)&255)<128, mostly_blue=covered && (c&255)>((c>>16)&255);
            if(!width) plain[i]=(uint8_t)covered;
            blue+=mostly_blue;
            if(covered && !plain[i]) { ++added; added_blue+=mostly_blue; }
            cut+=covered && ((image[1][i]>>8)&255)>=128;
        }
        printf("next tile filter=%d perspective=%d width=%d added=%d blue=%d (%d added) cut=%d\n",
            filter,perspective,width,added,blue,added_blue,cut);
        check(!width || added>0,"the edge is widened");
        check(cut==0,"a clear neighbour does not cut the tile");
        check(added_blue==0,"no added pixel shows the next tile");
        check(blue<=(filter ? 40 : 0),"only corners of the last texel are mostly the next tile");
    }
    gl_renderer_set_pgxp_seam(0);
}
/* A picture turned to face the other way is the mirror image of itself in every
 * filter, enlarged or not, and a filter keeps the outline of the nearest one. */
static uint32_t tile_pixel[4][192*192];
static void tile(uint32_t *out,int filter,int zoom,int flip,int rect,int scale) {
    const int size=16*zoom, n=192/scale;
    const int u0=flip&1?79:64, u1=flip&1?63:80, v0=flip&2?79:64, v1=flip&2?63:80;
    glb_set_texture_filter(filter);
    glb_set_draw_area(0,0,319,239); glb_set_draw_offset(0,0);
    glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
    glb_set_color_modulation(128,128,128,1);
    glb_fill_rect(0,0,n,n,0);
    if(rect) glb_draw_textured_rect_scaled(0,0,size,size,u0,v0,u1,v1,512,256,8|(2<<7));
    else for(int half=0;half<2;++half) {
        int x[3],y[3],u[3],v[3];
        for(int i=0;i<3;++i) {
            const int k=i+half;
            x[i]=(k&1)*size; y[i]=(k>>1)*size; u[i]=k&1?u1:u0; v[i]=k>>1?v1:v0;
        }
        glb_set_precise_triangle(1,x[0]<<16,y[0]<<16,x[1]<<16,y[1]<<16,x[2]<<16,y[2]<<16);
        glb_draw_textured_triangle(x[0],y[0],u[0],v[0],x[1],y[1],u[1],v[1],x[2],y[2],u[2],v[2],512,256,8|(2<<7));
    }
    int w=0,h=0;
    check(gl_renderer_read_display_hires(0,0,n,n,out,192*192,&w,&h)==192*192,"mirrored tile readback");
}
static int far_apart(uint32_t a,uint32_t b) {
    for(int c=0;c<24;c+=8) if(abs((int)((a>>c)&255)-(int)((b>>c)&255))>1) return 1;
    return 0;
}
static void mirrored(void) {
    uint16_t page[256*256]={0};
    uint32_t seed=1;
    for(int y=64;y<80;++y) for(int x=64;x<80;++x) {
        seed=seed*1664525u+1013904223u;
        /* No colour is darker than 8, so a black pixel is a hole. */
        page[y*256+x]=(seed>>29)==0 ? 0 : (uint16_t)(((seed>>16)&0x5ad6)|0x2108);
    }
    glb_vram_transfer_in(512,0,256,256,page);
    for(int scale=1;scale<=4;scale+=3) {
        check(gl_renderer_set_internal_scale_live(scale)==scale,"scale is active");
        for(int rect=0;rect<2;++rect) for(int zoom=1;zoom<=3;zoom+=2) for(int filter=0;filter<3;++filter) {
            const int size=16*zoom*scale;
            tile(tile_pixel[0],filter,zoom,0,rect,scale);
            tile(tile_pixel[2],0,zoom,0,rect,scale);
            int outline=0,moved=0;
            for(int y=0;y<size;++y) for(int x=0;x<size;++x) {
                const uint32_t a=tile_pixel[0][y*192+x]&0xffffff, b=tile_pixel[2][y*192+x]&0xffffff;
                outline+=!a!=!b; moved+=scale==1 && zoom==1 && a!=b;
            }
            check(outline==0,"a filter keeps the picture's outline");
            check(moved==0,"a filter leaves a picture at its own size alone");
            for(int flip=1;flip<4;++flip) {
                tile(tile_pixel[1],filter,zoom,flip,rect,scale);
                int off=0;
                for(int y=0;y<size;++y) for(int x=0;x<size;++x)
                    off+=far_apart(tile_pixel[1][y*192+x],
                        tile_pixel[0][(flip&2?size-1-y:y)*192+(flip&1?size-1-x:x)]);
                printf("mirrored scale=%d zoom=%d rect=%d filter=%d flip=%d: %d of %d pixels differ, outline %d\n",
                    scale,zoom,rect,filter,flip,off,size*size,outline);
                check(off==0,"a mirrored picture is the picture mirrored");
            }
        }
    }
}
/* Compare mixed sampling modes with the original filter-boundary
 * submission. Include overlap, STP masking, perspective, native-wide margins
 * and scaled pixels: a lower batch count is useful only if all stay identical. */
static void mixed_filter_scene(int depth,int mask_check,int semi,int separate,
                               uint64_t hashes[3],uint64_t* batches) {
    upload_checker(depth,mask_check || semi);
    glb_set_draw_area(0,0,319,239); glb_set_draw_offset(0,0);
    glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
    glb_set_color_modulation(128,128,128,1);
    glb_fill_rect(0,0,320,240,0x03e0);
    /* Clear the reveal too, including untouched rows, before hashing it. */
    p_glBindFramebuffer(PSXGL_FRAMEBUFFER,g_wide_cur);
    glDisable(GL_SCISSOR_TEST); glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glStencilMask(0xff); glClearColor(0,0,0,0); glClearStencil(0);
    glClear(GL_COLOR_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);
    glb_set_mask_bits(0,mask_check); glb_set_semi_transparency(semi,0);
    uint64_t before=s_batch_total;
    int previous_filter=-1;
    for(int i=0;i<9;++i) {
        int x=-24+i*6, y=16+i*2, mode=i%3;
        int tracked=i!=5; /* stable mode must keep this untracked primitive sharp */
        int filter=mode==2 && !tracked ? 0 : mode;
        /* Recreate the old uniform batch key. Keeping equal-filter primitives
         * together matters under destination-mask checking: their stencil
         * update is deferred to the end of that original batch too. */
        if(separate && filter!=previous_filter) flush_tex_batch();
        previous_filter=filter;
        glb_set_texture_filter(mode);
        glb_set_precise_triangle(tracked,x*65536,y*65536,
            (x+60)*65536,y*65536,x*65536,(y+48)*65536);
        glb_set_perspective_triangle(tracked,1.0f,0.8f,0.6f);
        glb_draw_textured_triangle(x,y,0,0,x+60,y,127,0,x,y+48,0,127,
                                  512,256,(uint16_t)(8|(depth<<7)));
    }
    gl_renderer_sync_cpu();
    *batches=s_batch_total-before;
    check(gl_renderer_fbo_peek(0,0,320,240,peek),"mixed filters native readback");
    hashes[0]=fnv(peek,320*240*2,0xcbf29ce484222325ull);
    int scale=s_out_scale, w=320*scale,h=240*scale,ow=0,oh=0;
    uint32_t* pixels=(uint32_t*)malloc((size_t)426*512*scale*scale*4);
    check(pixels!=NULL,"mixed filters image allocation");
    if(!pixels) return;
    int got=gl_renderer_read_display_hires(0,0,320,240,pixels,w*h,&ow,&oh);
    check(got==w*h && ow==w && oh==h,"mixed filters scaled readback");
    hashes[1]=fnv(pixels,(size_t)got*4,0xcbf29ce484222325ull);
    w=426*scale; h=512*scale;
    got=glb_wide_dump_full(pixels,w*h,&ow,&oh,0);
    check(got==w*h && ow==w && oh==h,"mixed filters wide readback");
    hashes[2]=fnv(pixels,(size_t)got*4,0xcbf29ce484222325ull);
    free(pixels);
}
static void mixed_filter_batches(void) {
    for(int scale=1;scale<=5;scale+=4) {
        check(gl_renderer_set_internal_scale_live(scale)==scale,"scale is active");
        glb_wide_configure(426,53); glb_wide_set_target(0);
        for(int depth=0;depth<3;++depth) for(int kind=0;kind<3;++kind) {
            uint64_t ref[3]={0},batch[3]={0},nr=0,nb=0;
            mixed_filter_scene(depth,kind==1,kind==2,1,ref,&nr);
            mixed_filter_scene(depth,kind==1,kind==2,0,batch,&nb);
            check(memcmp(ref,batch,sizeof ref)==0,
                  "mixed filters preserve native, scaled and wide pixels");
            if(kind==0) check(nb<nr,"mixed opaque filters coalesce into fewer batches");
            else check(nb==nr,"mask checking and semi transparency keep original boundaries");
            printf("mixed scale=%d depth=%d kind=%d batches=%llu->%llu\n",
                scale,depth,kind,(unsigned long long)nr,(unsigned long long)nb);
        }
    }
    glb_set_mask_bits(0,0); glb_set_semi_transparency(0,0);
    glb_wide_configure(0,0); (void)gl_renderer_set_internal_scale_live(1);
}
int main(void) {
    if(SDL_Init(SDL_INIT_VIDEO)!=0) return 2;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION,3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION,3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window* win=SDL_CreateWindow("Filtering hidden test",0,0,128,128,SDL_WINDOW_OPENGL|SDL_WINDOW_HIDDEN);
    if(!win) return 2;
    glb_init(vram); glb_set_scale(1); gl_renderer_set_swap_interval(0);
    if(!gl_renderer_init_context(win)) return 2;
    for(int depth=0;depth<3;++depth) {
        upload_checker(depth,0);
        triangle(0,depth,0,1); int nearest=chroma();
        triangle(2,depth,0,1); int stable=chroma();
        printf("depth=%d nearest_chroma=%d stable_chroma=%d\n",depth,nearest,stable);
        check(stable<nearest/2,"minified checkerboard aliases less");
        triangle(0,depth,0,0); uint64_t hud=fnv(peek,64*64*2,0xcbf29ce484222325ull);
        triangle(2,depth,0,0);
        check(hud==fnv(peek,64*64*2,0xcbf29ce484222325ull),"untracked UI remains nearest");
        // A texture window redirects every tap into an 8x8 region. Poison
        // surrounding palette entries so filtering across its edge is visible.
        upload_checker(depth,0);
        const int word_pixels=depth==0?4:depth==1?2:1;
        const int width=8/word_pixels;
        uint16_t patch[64];
        for(int i=0;i<width*8;++i) patch[i]=depth==0?0x2222:depth==1?0x0202:0x7c00;
        glb_vram_transfer_in(512+32/word_pixels,32,width,8,patch);
        glb_set_texture_window(31u | (31u<<5) | (4u<<10) | (4u<<15));
        for(int mode=1;mode<3;++mode) {
            triangle(mode,depth,0,1);
            for(int y=21;y<26;++y) for(int x=21;x<26;++x)
                check((peek[y*64+x]&0x7fff)==0x7c00,"all filter taps respect texture window");
        }
        glb_set_texture_window(0);
        atlas_edge(depth);
        page_edge(depth);
    }
    // A different CLUT after a prior draw must immediately change the filtered
    // result. No stale mip chain or palette-index averaging may survive it.
    upload_checker(0,0);
    uint16_t blue[]={0,0x7c00,0x7c00};
    glb_vram_transfer_in(512,256,3,1,blue);
    triangle(2,0,0,1);
    check((peek[24*64+24]&0x7fff)==0x7c00,"live palette update changes filtered color");
    // Cutouts and STP remain the center texel's classification.
    uint16_t transparent[32*128]={0};
    glb_vram_transfer_in(512,0,32,128,transparent);
    triangle(2,0,0,1);
    check(peek[24*64+24]==0x03e0,"zero texel remains a cutout");
    upload_checker(2,1); triangle(2,2,0,1);
    check((peek[24*64+24]&0x7fff)==0x001f || (peek[24*64+24]&0xffff)==0xfc00,
          "filter never averages colors across opaque and STP classes");
    mixed_filter_batches();
    check(gl_renderer_set_internal_scale_live(4)==4,"4x for the seam widths"); gl_renderer_set_pgxp_depth(1);
    for(int depth=0;depth<3;++depth) seam_edges(depth);
    next_tile();
    mirrored();
    gl_renderer_set_pgxp_depth(0); (void)gl_renderer_set_internal_scale_live(1);
    check(glGetError()==GL_NO_ERROR,"GL errors");
    printf("checks=%d failures=%d\n",checks,failures);
    gl_renderer_shutdown(); SDL_DestroyWindow(win); SDL_Quit();
    return failures?1:0;
}
