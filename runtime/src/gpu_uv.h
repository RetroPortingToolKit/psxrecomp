/* gpu_uv.h — the ONE shared PS1 uv-sampling model for all render backends.
 *
 * The PS1 DDA latches interpolants at each pixel's TOP-LEFT corner and
 * truncates, so along any axis-aligned 2D mapping the prim's exclusive
 * raster edge (+x right / +y bottom) never samples its end texel. Which uv
 * extreme that is depends on the mapping direction: forward (uv increasing
 * toward the exclusive edge) never samples max-uv; mirrored (uv decreasing
 * — X/Y-flipped 2D sprites) never samples min-uv. The helpers here encode
 * that model ONCE:
 *
 *   psx_uv_tri_limits / psx_uv_rect_limits
 *     Exact inclusive sampled texel range for the mapping direction, on the
 *     prim's ORIGINAL uv values: forward [lo, hi-1], mirrored [lo+1, hi].
 *     Crossing a 256 boundary means the prim relies on page wrapping — the
 *     bounds widen to the full page (clamp disabled). Used as sampling
 *     clamps (bilinear neighbours, S>1 interpolation overshoot).
 *
 *   psx_uv_tri_mirror_offset / psx_uv_rect_mirror_offset
 *     The Beetle-PSX / parallel-psx Calc_UVOffsets_Adjust_Verts model for
 *     CENTER-SAMPLED rasterizers (GL/VK). Their sample-grid shift
 *     (u_shift = 0.5/S - 1/64) makes floor(uv) land on the exact PS1 texel
 *     for forward mappings, but mirrored ones interpolate 1/64 SHORT of
 *     each integer and floor one texel LOW — painting the cel's
 *     never-sampled edge column/row as detached 1px slivers (MMX6 sprite
 *     slivers; pink line under rolling wheels). Compensate by bumping the
 *     prim's uv +1 along each decreasing axis. The software rasterizer's
 *     own DDA truncates exactly like the PS1 and must NOT apply this.
 *
 *     This whole-texel form is for RECTS, where the mapping is known to be a
 *     2D sprite. Triangles use psx_uv_tri_center_offset.
 *
 *   psx_uv_tri_center_offset
 *     The same compensation for an affine triangle of any shape, without a
 *     special case for level ones. The PS1 seeds u/v half a texel in and
 *     reads them at a pixel's top-left corner; a center-sampled rasterizer
 *     above 1x reads the pixel's middle. The difference is half a texel minus
 *     half the step across one native pixel: 0 for an unscaled forward
 *     mapping, 1 for an unscaled mirrored one (what the rect form does), and
 *     in between for a scaled one. Held to 0..1, so it never exceeds one
 *     texel or leaves the authored range at its start.
 *
 *     It replaced a rule that bumped a triangle by a whole texel only when an
 *     axis was exactly level. 3D triangles meet that by chance: rounding
 *     their corners to whole pixels makes one half of a flat piece level in
 *     one frame and not in the next, and that half's texture jumped (Nile
 *     turtles in SLUS-01128, MediEvil II's Museum doorway).
 *
 * Perspective-correct world primitives keep their authored UVs. Their
 * sampling bounds include both authored UV endpoints.
 *
 * The limits still use the direction test (psx_uv_tri_dirs, area2-normalized,
 * so winding-independent): a diagonal mapping gets no tightening on its axis.
 *
 * History: GL, VK and SW each carried a private copy of this math; the
 * copies drifted (the mirrored back-off bug lived only in the GPU backends)
 * and the fix then had to be hand-mirrored into five sites. One model, one
 * file, all backends. */

#ifndef PSXRECOMP_GPU_UV_H
#define PSXRECOMP_GPU_UV_H

/* Signed uv step along each screen axis, area2-scaled (only signs matter;
 * area2's sign normalizes winding). du/dv are the axis-aligned direction:
 * the nonzero-vs-zero derivative pair, or 0 when the mapping is diagonal. */
static inline void psx_uv_tri_dirs(const int *xs, const int *ys,
                                   const int *us, const int *vs,
                                   long *du, long *dv) {
    long dudx = -(long)(ys[1]-ys[0])*us[2] - (long)(ys[2]-ys[1])*us[0] - (long)(ys[0]-ys[2])*us[1];
    long dvdx = -(long)(ys[1]-ys[0])*vs[2] - (long)(ys[2]-ys[1])*vs[0] - (long)(ys[0]-ys[2])*vs[1];
    long dudy =  (long)(xs[1]-xs[0])*us[2] + (long)(xs[2]-xs[1])*us[0] + (long)(xs[0]-xs[2])*us[1];
    long dvdy =  (long)(xs[1]-xs[0])*vs[2] + (long)(xs[2]-xs[1])*vs[0] + (long)(xs[0]-xs[2])*vs[1];
    long area2 = (long)(xs[1]-xs[0])*(ys[2]-ys[0]) - (long)(xs[2]-xs[0])*(ys[1]-ys[0]);
    if (area2 == 0) { *du = 0; *dv = 0; return; }
    *du = dudx == 0 ? dudy : (dudy == 0 ? dudx : 0);
    *dv = dvdx == 0 ? dvdy : (dvdy == 0 ? dvdx : 0);
    if (area2 < 0) { *du = -*du; *dv = -*dv; }
}

/* Pre-wrap one axis' exact sampled range into lim_lo/lim_hi. dir > 0 =
 * forward (hi exclusive), dir < 0 = mirrored (lo exclusive), 0 = diagonal
 * (keep full min..max). */
static inline void psx_uv_axis_limits(int lo, int hi, long dir,
                                      int *lim_lo, int *lim_hi) {
    if (dir > 0 && hi > lo) hi--;
    if (dir < 0 && hi > lo) lo++;
    if ((lo >> 8) == (hi >> 8)) { lo &= 255; hi &= 255; }
    else                        { lo = 0; hi = 255; }
    *lim_lo = lo; *lim_hi = hi;
}

/* Inclusive sampled uv bounds for a textured triangle, from its ORIGINAL
 * (uncompensated) vertex uvs. lim = {lo_u, lo_v, hi_u, hi_v}. */
static inline void psx_uv_tri_limits(const int *xs, const int *ys,
                                     const int *us, const int *vs, int lim[4]) {
    int lo_u = us[0], hi_u = us[0], lo_v = vs[0], hi_v = vs[0];
    for (int i = 1; i < 3; i++) {
        if (us[i] < lo_u) lo_u = us[i]; if (us[i] > hi_u) hi_u = us[i];
        if (vs[i] < lo_v) lo_v = vs[i]; if (vs[i] > hi_v) hi_v = vs[i];
    }
    long du, dv;
    psx_uv_tri_dirs(xs, ys, us, vs, &du, &dv);
    psx_uv_axis_limits(lo_u, hi_u, du, &lim[0], &lim[2]);
    psx_uv_axis_limits(lo_v, hi_v, dv, &lim[1], &lim[3]);
}

/* Inclusive sampled uv bounds for a rect prim, from its ORIGINAL uv corners
 * (u0/v0 at the top-left raster corner; u1/v1 at the exclusive corner —
 * u1 < u0 / v1 < v0 means mirrored). */
static inline void psx_uv_rect_limits(int u0, int v0, int u1, int v1, int lim[4]) {
    int lo_u = u0 < u1 ? u0 : u1, hi_u = u0 < u1 ? u1 : u0;
    int lo_v = v0 < v1 ? v0 : v1, hi_v = v0 < v1 ? v1 : v0;
    psx_uv_axis_limits(lo_u, hi_u, (long)(u1 - u0), &lim[0], &lim[2]);
    psx_uv_axis_limits(lo_v, hi_v, (long)(v1 - v0), &lim[1], &lim[3]);
}

/* Center-sampling compensation for an affine triangle (GL/VK ONLY, never the
 * software DDA): the fraction of a texel to add to all three corners. */
static inline float psx_uv_center_offset(double step) {
    double c = 0.5 - 0.5 * step;   /* step = d/dx + d/dy, texels per native px */
    return (float)(c < 0.0 ? 0.0 : c > 1.0 ? 1.0 : c);
}
static inline void psx_uv_tri_center_offset(const int *xs, const int *ys,
                                            const int *us, const int *vs,
                                            float off[2]) {
    const double x1 = xs[1] - xs[0], y1 = ys[1] - ys[0];
    const double x2 = xs[2] - xs[0], y2 = ys[2] - ys[0];
    const double area2 = x1 * y2 - x2 * y1;
    const int *a[2] = { us, vs };
    off[0] = off[1] = 0.0f;
    if (area2 == 0.0) return;
    for (int i = 0; i < 2; i++) {
        const double d1 = a[i][1] - a[i][0], d2 = a[i][2] - a[i][0];
        if (d1 == 0.0 && d2 == 0.0) continue;   /* constant: nothing to step */
        off[i] = psx_uv_center_offset(((d1 * y2 - d2 * y1) + (d2 * x1 - d1 * x2)) / area2);
    }
}

/* Rect form: bump each mirrored axis' corner pair. */
static inline void psx_uv_rect_mirror_offset(int *u0, int *v0, int *u1, int *v1) {
    if (*u1 < *u0) { (*u0)++; (*u1)++; }
    if (*v1 < *v0) { (*v0)++; (*v1)++; }
}

/* Perspective mapping has no affine, integer-DDA exclusive texel endpoint.
 * Keep a stable atlas footprint independent of rounded screen derivatives. */
static inline void psx_uv_tri_world_limits(const int *us, const int *vs, int lim[4]) {
    int lo_u=us[0], hi_u=us[0], lo_v=vs[0], hi_v=vs[0];
    for (int i=1;i<3;++i) {
        if (us[i]<lo_u) lo_u=us[i]; if (us[i]>hi_u) hi_u=us[i];
        if (vs[i]<lo_v) lo_v=vs[i]; if (vs[i]>hi_v) hi_v=vs[i];
    }
    psx_uv_axis_limits(lo_u,hi_u,0,&lim[0],&lim[2]);
    psx_uv_axis_limits(lo_v,hi_v,0,&lim[1],&lim[3]);
}

/* GL/VK polygon sampling: world UVs stay as authored; affine triangles get
 * the center-sampling compensation in off, to add to every corner's u and v. */
static inline void psx_uv_tri_center_sample(const int *xs, const int *ys,
    const int *us, const int *vs, int perspective, float off[2], int lim[4]) {
    if (perspective) {
        off[0] = off[1] = 0.0f;
        psx_uv_tri_world_limits(us,vs,lim);
    } else {
        psx_uv_tri_limits(xs,ys,us,vs,lim);
        psx_uv_tri_center_offset(xs,ys,us,vs,off);
    }
}

#endif /* PSXRECOMP_GPU_UV_H */
