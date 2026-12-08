#version 450
#extension GL_ARB_shader_stencil_export : require
/* PSX_X_VK_ONEPASS_BLEND (OFF by default): the textured batch in ONE ordered
 * pass. Same texel fetch / CLUT / window / filter / modulation as geo_tex.frag
 * (copied verbatim), but the PS1 semi-transparency is decided PER FRAGMENT:
 * the per-prim blend code rides in a_depth (depth + 16 * code; code 0 opaque,
 * 1 = B/2+F/2, 2 = B+F, 3 = B-F (own sub-pass, below), 4 = B+F/4) and dual-source
 * blending applies  out = F * fac.a + B * fac.rgb  with
 *   opaque texel/prim: fac = (0,0,0,1)      -> F
 *   mode 0:            fac = (.5,.5,.5,.5)  -> B/2 + F/2
 *   mode 1:            fac = (1,1,1,1)      -> B + F
 *   mode 3:            fac = (1,1,1,.25)    -> B + F/4
 * (the same factor products as the classic constant-alpha pipelines).
 * Mode 2 (B-F) prims are drawn by separate draws of the same render pass with
 * the REVERSE_SUBTRACT pipeline (out = B * fac.rgb - F * fac.a, fac = 1):
 * u_semipass 1 = their B-F fragments (textured: STP=1 texels only), 2 = the
 * STP=0 (opaque) texels of a textured mode-2 prim (ADD pipeline, opaque fac). The mask
 * bit (stencil) is exported per fragment: stp | set-mask, or 0 under check-mask
 * (the INVERT pipeline then compares against 0 and writes 1; check-mask batches
 * only come here with set-mask=1, where every fragment writes 1). Prims thus
 * keep exact PS1 order within the draw (Vulkan primitive order), so overlapping
 * semi-transparent prims no longer need one batch each. */
layout(location = 0) noperspective in vec2  v_uv;
layout(location = 1) noperspective in vec4  v_col;
layout(location = 2) flat in ivec2 v_tpage;   /* texture page base, VRAM px */
layout(location = 3) flat in ivec2 v_clut;    /* CLUT base, VRAM px */
layout(location = 4) flat in int   v_depth;   /* 0=4bit 1=8bit 2=15bit */
layout(location = 5) flat in int   v_raw;     /* 1 = no colour modulation */
layout(location = 6) flat in ivec4 v_limits;  /* prim uv bounds (inclusive) */
layout(location = 7) smooth in vec2 v_uv_p;   /* perspective-correct UV */
layout(location = 8) flat   in int  v_persp;  /* 1 = use v_uv_p, else affine */

layout(set = 0, binding = 0) uniform usampler2D u_vram;

layout(push_constant) uniform PC {
    float u_shift;
    float u_xoff;
    float u_xhalf;
    int   u_semipass;   /* sub-pass: 0 normal, 1 B-F part (SUB pipeline), 2 opaque part of a mode-2 tex prim */
    int   u_maskset;    /* GP0(E6h) set-mask: OR bit15 into output */
    int   u_filter;     /* 1 = bilinear */
    int   u_check;      /* GP0(E6h) check-mask: stencil test stored==0 + INVERT (export 0) */
    ivec4 u_twin;       /* texture window: mask_x, mask_y, off_x, off_y */
} pc;

/* Dual-source blend: colour = o_col * src1.a + dst * src1.rgb (one pipeline). */
layout(location = 0, index = 0) out vec4 o_col;
layout(location = 0, index = 1) out vec4 o_fac;

int vram_at(int x, int y) {
    return int(texelFetch(u_vram, ivec2(x & 1023, y & 511), 0).r);
}
int fetch_texel_d(int u, int v, int depth) {
    u &= 255; v &= 255;
    if ((pc.u_twin.x | pc.u_twin.y) != 0) {
        u = (u & ~(pc.u_twin.x * 8)) | ((pc.u_twin.z & pc.u_twin.x) * 8);
        v = (v & ~(pc.u_twin.y * 8)) | ((pc.u_twin.w & pc.u_twin.y) * 8);
    } else {
        u = clamp(u, v_limits.x, v_limits.z);
        v = clamp(v, v_limits.y, v_limits.w);
    }
    if (depth == 0) {
        int px = vram_at(v_tpage.x + (u >> 2), v_tpage.y + v);
        return vram_at(v_clut.x + ((px >> ((u & 3) * 4)) & 0xF), v_clut.y);
    } else if (depth == 1) {
        int px = vram_at(v_tpage.x + (u >> 1), v_tpage.y + v);
        return vram_at(v_clut.x + ((px >> ((u & 1) * 8)) & 0xFF), v_clut.y);
    }
    return vram_at(v_tpage.x + u, v_tpage.y + v);
}
/* Clamp in the base texel's page before fetch_texel wraps: a neighbour past
 * u/v=255 must not wrap to 0 and blend the far side of the prim. */
int neighbour_texel_d(ivec2 base, ivec2 p, int depth) {
    if ((pc.u_twin.x | pc.u_twin.y) == 0) {
        ivec2 pg = base & ivec2(~255);
        p = clamp(p, pg + v_limits.xy, pg + v_limits.zw);
    }
    return fetch_texel_d(p.x, p.y, depth);
}
vec3 col5(int raw) {
    return vec3(float(raw & 31), float((raw >> 5) & 31), float((raw >> 10) & 31)) / 31.0;
}
void main() {
    int code = v_depth >> 4;
    int depth = v_depth & 15;
    int stp; vec3 rgb;
    if (depth >= 3) {               /* merged untextured prim (texmix): vertex colour, always blended if semi */
        rgb = v_col.rgb;
        stp = 1;                    /* untextured semi prims blend every pixel */
        int m = pc.u_maskset;
        o_col = vec4(rgb, m == 1 ? 1.0 : 0.0);
        gl_FragStencilRefARB = pc.u_check != 0 ? 0 : m;
    } else {
        vec2 uv = (v_persp != 0) ? v_uv_p : v_uv;
        if (pc.u_filter == 0) {
            int raw = fetch_texel_d(int(floor(uv.x)), int(floor(uv.y)), depth);
            if (raw == 0) discard;
            rgb = col5(raw);
            stp = (raw >> 15) & 1;
        } else {
            uv += vec2(pc.u_shift);
            int iu = int(floor(uv.x)), iv = int(floor(uv.y));
            float fx = uv.x - float(iu) - 0.5, fy = uv.y - float(iv) - 0.5;
            int sx = fx < 0.0 ? -1 : 1, sy = fy < 0.0 ? -1 : 1;
            fx = abs(fx); fy = abs(fy);
            int c00 = fetch_texel_d(iu, iv, depth);
            if (c00 == 0) discard;
            ivec2 b = ivec2(iu, iv);
            int c10 = neighbour_texel_d(b, ivec2(iu + sx, iv), depth);
            int c01 = neighbour_texel_d(b, ivec2(iu, iv + sy), depth);
            int c11 = neighbour_texel_d(b, ivec2(iu + sx, iv + sy), depth);
            float w00 = (c00 == 0 ? 0.0 : 1.0) * (1.0 - fx) * (1.0 - fy);
            float w10 = (c10 == 0 ? 0.0 : 1.0) * fx * (1.0 - fy);
            float w01 = (c01 == 0 ? 0.0 : 1.0) * (1.0 - fx) * fy;
            float w11 = (c11 == 0 ? 0.0 : 1.0) * fx * fy;
            float opac = w00 + w10 + w01 + w11;
            rgb = (col5(c00) * w00 + col5(c10) * w10 + col5(c01) * w01 + col5(c11) * w11) / opac;
            float stpf = (float((c00 >> 15) & 1) * w00 + float((c10 >> 15) & 1) * w10
                        + float((c01 >> 15) & 1) * w01 + float((c11 >> 15) & 1) * w11) / opac;
            stp = stpf >= 0.5 ? 1 : 0;
        }
        if (v_raw == 0) rgb = clamp(rgb * v_col.rgb * 2.0, 0.0, 1.0);
        int m = (stp == 1 || pc.u_maskset == 1) ? 1 : 0;
        o_col = vec4(rgb, float(m));
        gl_FragStencilRefARB = pc.u_check != 0 ? 0 : m;
    }
    if (pc.u_semipass == 1) {            /* B-F part (SUB pipeline) */
        if (stp == 0) discard;           /* textured STP=0 texels: drawn by sub-pass 2 */
        o_fac = vec4(1.0);
        return;
    }
    if (pc.u_semipass == 2) {            /* opaque part of a mode-2 textured prim */
        if (stp == 1) discard;
        o_fac = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    if (code == 0 || stp == 0)  o_fac = vec4(0.0, 0.0, 0.0, 1.0);
    else if (code == 1)         o_fac = vec4(0.5);
    else if (code == 2)         o_fac = vec4(1.0);
    else                        o_fac = vec4(1.0, 1.0, 1.0, 0.25);
}
