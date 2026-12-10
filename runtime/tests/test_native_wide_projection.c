/* Captured MediEvil GT4 regression: saturating two different X projections
 * reverses the second triangle. Execute the GPU preparation path and verify
 * correction, unchanged packets/Y, and exact-provenance fallback conditions. */
#define main gpu_fixture_main
#include "test_gpu_textured_dot_nw_shift_exec.c"
#undef main

static int64_t area(const int32_t *p) {
    int64_t x0=p[0]/65536, y0=p[1]/65536;
    int64_t x1=p[2]/65536, y1=p[3]/65536;
    int64_t x2=p[4]/65536, y2=p[5]/65536;
    return (x1-x0)*(y2-y0)-(y1-y0)*(x2-x0);
}

int main(void) {
    reset_gpu_state_for_test();
    configure_native_wide_16_9();
    hres1=2; ws_cfg_num=125; ws_cfg_den=30; /* 512 pixels, owner's ultrawide view */
    gp0_cmd_source_addr=0x10004u;
    const int indices[4]={1,4,7,10};
    const int32_t x[4]={882,988,1023,1023}, y[4]={117,130,152,173};
    const int32_t projected[4]={882,988,1040,1203};
    for (unsigned i=0;i<4;i++) {
        uint32_t word=pack_vertex(x[i],y[i]);
        gp0_cmd_buf[indices[i]]=word;
        fixture_projections[i].addr=gp0_cmd_source_addr+indices[i]*4;
        fixture_projections[i].word=word;
        fixture_projections[i].x16=projected[i]*65536;
        fixture_projections[i].y16=y[i]*65536+17000;
        fixture_projections[i].z=900;
        fixture_projections[i].valid=1;
    }
    uint32_t original[12];memcpy(original,gp0_cmd_buf,sizeof original);
    const int32_t ax[3]={882,988,1023}, ay[3]={117,130,152};
    const int32_t bx[3]={1023,988,1023}, by[3]={152,130,173};
    const int32_t folded[6]={1023*65536,152*65536,988*65536,130*65536,
                             1023*65536,173*65536};
    assert(area(folded)==-735);
    prepare_precise_triangle(1,4,7,ax,ay);
    assert(!fixture_precise_triangle.enabled); /* default remains stock */
    psx_mod_set_native_wide_projection_correction(1);
    assert(fixture_pgxp_enabled && fixture_projection_tracking);
    prepare_precise_triangle(1,4,7,ax,ay);
    assert(fixture_precise_triangle.enabled && area(fixture_precise_triangle.xy)>0);
    assert(fixture_precise_triangle.xy[5]==152*65536); /* no Y fraction correction */
    prepare_precise_triangle(7,4,10,bx,by);
    assert(fixture_precise_triangle.enabled && area(fixture_precise_triangle.xy)>0);
    assert(!memcmp(original,gp0_cmd_buf,sizeof original));
    const int32_t shifted_x[3]={1030,995,1030}, shifted_y[3]={149,127,170};
    prepare_precise_triangle(7,4,10,shifted_x,shifted_y);
    assert(fixture_precise_triangle.xy[4]==1210*65536);
    assert(fixture_precise_triangle.xy[5]==170*65536);
    uint64_t recovered=0;
    assert(gpu_ws_native_wide_projection_correction(&recovered) && recovered>0);
    int32_t px=0;
    uint32_t addr=fixture_projections[2].addr, word=fixture_projections[2].word;
    assert(native_wide_projection_x(addr,word,1023,152,&px));
    assert(!native_wide_projection_x(addr+4,word,1023,152,&px));
    assert(!native_wide_projection_x(addr,word^1,1023,152,&px));
    assert(!native_wide_projection_x(UINT32_MAX,word,1023,152,&px));
    assert(!native_wide_projection_x(addr,word,1000,152,&px));
    fixture_projections[2].z=0;
    assert(!native_wide_projection_x(addr,word,1023,152,&px));
    fixture_projections[2].z=900;
    assert(!native_wide_projection_x(addr,word,1023,151,&px));
    fixture_projections[2].x16=4096*65536-1;
    assert(!native_wide_projection_x(addr,word,1023,152,&px));
    fixture_projections[2].x16=1000*65536;
    assert(!native_wide_projection_x(addr,word,1023,152,&px));
    /* Negative saturation is recovered only when the shadow extends left. */
    fixture_projections[2].word=pack_vertex(-1024,152);
    fixture_projections[2].x16=-1200*65536;
    assert(native_wide_projection_x(addr,fixture_projections[2].word,-1024,152,&px));
    fixture_projections[2].x16=-4096*65536;
    assert(!native_wide_projection_x(addr,fixture_projections[2].word,-1024,152,&px));
    fixture_projections[2].x16=1040*65536;
    fixture_projections[2].word=word;
    ws_mode=0;
    prepare_precise_triangle(7,4,10,bx,by);
    assert(!fixture_precise_triangle.enabled); /* 4:3 remains stock */
    ws_mode=2; ws_cfg_num=4; ws_cfg_den=3;
    prepare_precise_triangle(7,4,10,bx,by);
    assert(!fixture_precise_triangle.enabled); /* native-wide selected, zero reveal */
    configure_native_wide_16_9();
    /* Captured corridor wall: height908 exceeds the PS1 limit, but its
     * original projected portion occupies the right widescreen margin. */
    fixture_backend=GR_BACKEND_OPENGL;
    hres1=2;
    psx_mod_set_native_wide_projection_correction(1);
    gp0_cmd_buf[0]=0x3C808080u;
    const int32_t wall_x[3]={818,1023,561}, wall_y[3]={-258,-724,184};
    for(unsigned i=0;i<3;i++) {
        const unsigned k=1+3*i;
        fixture_projections[i].addr=gp0_cmd_source_addr+4*k;
        fixture_projections[i].word=gp0_cmd_buf[k]=pack_vertex(wall_x[i],wall_y[i]);
        fixture_projections[i].x16=wall_x[i]*65536;
        fixture_projections[i].y16=wall_y[i]*65536;
        fixture_projections[i].z=900;
        fixture_projections[i].valid=1;
    }
    assert(psx_gpu_triangle_oversize(wall_x,wall_y,0,1,2));
    assert(!gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    prepare_precise_triangle(1,4,7,wall_x,wall_y);
    assert(fixture_triangle_recovered);
    fixture_backend=GR_BACKEND_SOFTWARE;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    fixture_backend=GR_BACKEND_OPENGL;
    fixture_projections[1].z=0;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    fixture_projections[1].z=900;
    fixture_projections[1].word^=1;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    fixture_projections[1].word^=1;
    fixture_projections[1].y16=-1200*65536;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    fixture_projections[1].y16=wall_y[1]*65536;
    fixture_projections[1].word=gp0_cmd_buf[4]=pack_vertex(wall_x[1],1023);
    fixture_projections[1].y16=1023*65536;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    fixture_projections[1].word=gp0_cmd_buf[4]=pack_vertex(wall_x[1],wall_y[1]);
    fixture_projections[1].y16=wall_y[1]*65536;
    fixture_projections[1].x16=4096*65536-1;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    fixture_projections[1].x16=wall_x[1]*65536;
    ws_cfg_num=4;ws_cfg_den=3;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    configure_native_wide_16_9();
    gp0_cmd_source_addr=UINT32_MAX;
    assert(gpu_triangle_rejected(wall_x,wall_y,0,1,2));
    psx_mod_set_native_wide_projection_correction(0);
    assert(!fixture_pgxp_enabled && !fixture_projection_tracking);
    psx_mod_set_native_wide_near_clip(1); /* legacy API cannot enable the mode */
    assert(!fixture_projection_tracking);
    prepare_precise_triangle(7,4,10,bx,by);
    assert(!fixture_triangle_recovered);
    assert(!fixture_precise_triangle.enabled);
    /* A camera-plane crossing needs intact homogeneous data for ALL corners.
     * Enabling projection correction alone must also correct these faces. */
    psx_mod_set_native_wide_projection_correction(1);
    configure_native_wide_16_9();
    fixture_projective_supported=1;fixture_backend=GR_BACKEND_OPENGL;
    gp0_cmd_source_addr=0x10004u;gp0_cmd_buf[0]=0x3c808080;
    for(unsigned i=0;i<4;++i) {
        unsigned k=1+3*i;
        gp0_cmd_buf[k]=pack_vertex(100+i*30,40+i*20);
        fixture_homogeneous[i].addr=gp0_cmd_source_addr+4*k;
        fixture_homogeneous[i].word=gp0_cmd_buf[k];
        fixture_homogeneous[i].p=(PGXPProjection){40000,8000,i==1?-62:500,150};
        fixture_homogeneous[i].valid=1;
    }
    psx_mod_set_native_wide_near_clip(0); /* legacy toggle cannot disable the fix */
    assert(fixture_projection_tracking);
    assert(native_wide_projective_draw() && fixture_projective_draws==2);
    assert(fixture_projective_vertices[1].z==-62); /* behind-camera depth retained */
    gp0_cmd_buf[4]^=1;
    assert(!native_wide_projective_draw());
    gp0_cmd_buf[4]^=1;fixture_homogeneous[2].valid=0;
    assert(!native_wide_projective_draw());
    fixture_homogeneous[2].valid=1;fixture_backend=GR_BACKEND_SOFTWARE;
    assert(!native_wide_projective_draw());
    fixture_backend=GR_BACKEND_OPENGL;ws_cfg_num=4;ws_cfg_den=3;
    assert(!native_wide_projective_draw());
    configure_native_wide_16_9();fixture_projective_supported=0;
    assert(!native_wide_projective_draw());
    fixture_projective_supported=1;gp0_cmd_source_addr=UINT32_MAX;
    assert(!native_wide_projective_draw());
    assert(fixture_projective_draws==2);
    /* VR replay uses the clipping transport at ordinary 4:3, including
     * unsaturated positive vertices (smooth motion), only inside its pass. */
    gp0_cmd_source_addr=0x10004u; ws_cfg_num=4;ws_cfg_den=3;
    fixture_projective_supported=1;
    fixture_pgxp_enabled=0;fixture_pgxp_cpu_mode=0;
    psx_mod_set_render_projective(1);
    assert(!fixture_pgxp_enabled && fixture_projection_tracking);
    assert(!native_wide_projective_draw());
    assert(gpu_render_projective_begin());
    assert(fixture_pgxp_enabled && fixture_pgxp_cpu_mode);
    g_psx_render_pass_active=1;
    assert(native_wide_projective_draw());
    fixture_homogeneous[1].valid=0;
    assert(!native_wide_projective_draw());
    fixture_homogeneous[1].valid=1;
    fixture_backend=GR_BACKEND_SOFTWARE;
    assert(!native_wide_projective_draw());
    fixture_backend=GR_BACKEND_OPENGL;
    g_psx_render_pass_active=0;
    assert(!native_wide_projective_draw());
    gpu_render_projective_end();
    assert(!fixture_pgxp_enabled && !fixture_pgxp_cpu_mode);
    psx_mod_set_render_projective(0);
    /* The retail CPU clipper uses -1023, with an explicit full projection
     * supplied by its verified producer. It must reach normal host clipping.
     * The VR block above left 4:3; this is the native-wide 16:9 path. */
    configure_native_wide_16_9();
    fixture_projective_draws=0;gp0_cmd_source_addr=0x10004u;
    for(unsigned i=0;i<4;++i) {
        unsigned k=1+3*i;
        gp0_cmd_buf[k]=pack_vertex(i==1?-1023:100+i*30,40+i*20);
        fixture_homogeneous[i].addr=gp0_cmd_source_addr+4*k;
        fixture_homogeneous[i].word=gp0_cmd_buf[k];
        fixture_homogeneous[i].p=(PGXPProjection){(i==1?-6000.f:100.f+i*30.f)*500.f,
            (40.f+i*20.f)*500.f,500,320};fixture_homogeneous[i].valid=1;
    }
    assert(native_wide_projective_draw() && fixture_projective_draws==2);
    assert(fixture_projective_vertices[1].x==-6000.f*500.f);
    fixture_homogeneous[3].valid=0;assert(!native_wide_projective_draw());
    assert(fixture_projective_draws==2);
    /* Captured local V82 draw areas: a two-pixel authored central divider.
     * Each camera gets its own reveal, while full-frame overlays and texture
     * subrects keep the ordinary mapping. */
    NativeWideSplit split;
    assert(native_wide_split(160,424,0,0,158,&split));
    assert(split.shift==26 && split.margin==26 && split.clip_left==0 && split.clip_right==210);
    assert(native_wide_split(160,424,0,161,319,&split));
    assert(split.shift==78 && split.clip_left==213 && split.clip_right==423);
    assert(!native_wide_split(160,424,0,0,319,&split));
    assert(!native_wide_split(160,424,0,64,95,&split));
    assert(!native_wide_split(160,320,0,0,158,&split));
    assert(!native_wide_split(0,424,0,0,158,&split));
    assert(!native_wide_split(160,426,0,0,158,&split));
    reset_gpu_state_for_test();configure_native_wide_16_9();
    const uint32_t menu_states[]={0};
    gpu_ws_set_local_viewport_state_gate(0x8006b4f0,menu_states,1);
    test_ram[0x6a81c/4]=2;
    gpu_ws_set_local_split_native_wide(1,0x8006a81c,2);
    ws_local_viewport_cfg=0;
    assert(gpu_ws_local_split_source_width()==160);
    assert(ws_nw_configured_offset()==52 && ws_nw_present_width()==424);
    draw_area_left=0;draw_area_right=158;ws_nw_hud_corners=1;
    assert(ws_nw_hud_shift(8,20)==0); /* canonical HUD coordinates retained */
    display_area_y=256;draw_area_top=0;draw_area_bottom=239;
    ws_nw_sync_target();assert(fixture_wide_target==0);
    draw_area_left=161;draw_area_right=319;
    ws_nw_sync_target();assert(fixture_wide_target==0); /* right camera, next band */
    int32_t host_left,host_right;
    draw_area_host_x_bounds(&host_left,&host_right);
    assert(host_left==135 && host_right==345);
    assert(!draw_area_out_point(140,40) && !draw_area_out_point(340,40));
    assert(draw_area_out_point(134,40) && draw_area_out_point(346,40));
    assert(draw_area_out_point(140,240)); /* Y still follows native draw area. */
    set_dot_packet(0x10000,140,40);gp0_cmd_buf[0]=0x74808080u;
    last_textured_rect.calls=0;gp0_exec_textured_8x8();
    assert(last_textured_rect.calls==1 && last_textured_rect.x==140);
    draw_area_left=0;draw_area_right=158;
    draw_area_host_x_bounds(&host_left,&host_right);
    assert(host_left==-26 && host_right==184);
    ws_fb_n=1;ws_fb_base[0]=512;draw_area_left=673;draw_area_right=831;
    ws_nw_sync_target();assert(fixture_wide_target==512);
    ws_fb_n=0;display_area_y=0;draw_area_left=0;draw_area_right=158;
    split_recent_left_age=split_recent_right_age=0;
    ws_local_viewport_cfg=1;
    assert(gpu_ws_local_split_source_width()==0);
    assert(gpu_ws_netplay_local_viewport_width()==426 && ws_nw_configured_offset()==133);
    test_ram[0x6b4f0/4]=1; /* Existing NET modal-menu guard is independent. */
    assert(gpu_ws_netplay_local_viewport_width()==0);
    test_ram[0x6b4f0/4]=0;
    assert(gpu_ws_netplay_local_viewport_width()==426);
    ws_local_viewport_cfg=0;test_ram[0x6a81c/4]=0;
    assert(gpu_ws_local_split_source_width()==0 && ws_nw_configured_offset()==53);
    gpu_ws_set_local_split_native_wide(0,0,0);
    puts("native_wide_projection_test: PASS");
    return 0;
}
