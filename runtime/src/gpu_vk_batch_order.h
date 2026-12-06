/* Pure helpers for the Vulkan renderer's draw batching order (no Vulkan, no
 * globals): triangle disjointness and a capped list of the triangles pending in
 * one open batch. Included by gpu_vk_renderer.c and by the unit test
 * runtime/tests/test_vk_batch_order.c.
 *
 * Two prims may be drawn in either order when no pixel can be covered by both.
 * bo_tris_disjoint proves that by a separating line with a margin (separating-
 * axis test over the edge normals of both triangles), or by an exactly shared
 * edge (identical endpoint coordinates, third vertices strictly on opposite
 * sides): the rasterizer's fill rule gives every sample on a shared edge to
 * exactly one side. The shared-edge rule needs both triangles to reach the
 * rasterizer through the same position math, so callers pass shared_edge_ok=0
 * when that is not certain (e.g. perspective-weighted vertices). Anything else
 * (overlap, touching, near-touching, degenerate) = not proven disjoint. */
#ifndef PSX_GPU_VK_BATCH_ORDER_H
#define PSX_GPU_VK_BATCH_ORDER_H

#include <math.h>

#define BO_SEP_MARGIN (1.0f / 64.0f)   /* PS1 pixels */

typedef struct { float x[3], y[3], bx0, by0, bx1, by1; } BoTri;

static inline void bo_tri_make(BoTri *t, const float *x, const float *y) {
    t->bx0 = t->bx1 = x[0]; t->by0 = t->by1 = y[0];
    for (int i = 0; i < 3; i++) {
        t->x[i] = x[i]; t->y[i] = y[i];
        if (x[i] < t->bx0) t->bx0 = x[i];
        if (x[i] > t->bx1) t->bx1 = x[i];
        if (y[i] < t->by0) t->by0 = y[i];
        if (y[i] > t->by1) t->by1 = y[i];
    }
}

static inline float bo_tri_area2(const BoTri *t) {
    return (t->x[1] - t->x[0]) * (t->y[2] - t->y[0]) - (t->y[1] - t->y[0]) * (t->x[2] - t->x[0]);
}

/* 1 = proven that no pixel can be covered by both triangles. */
static inline int bo_tris_disjoint(const BoTri *a, const BoTri *b, int shared_edge_ok) {
    const float m = BO_SEP_MARGIN;
    if (a->bx1 + m < b->bx0 || b->bx1 + m < a->bx0 ||
        a->by1 + m < b->by0 || b->by1 + m < a->by0) return 1;
    if (fabsf(bo_tri_area2(a)) < 1e-6f || fabsf(bo_tri_area2(b)) < 1e-6f) return 0;
    for (int t = 0; t < 2; t++) {               /* separating-axis test */
        const BoTri *p = t ? b : a, *q = t ? a : b;
        for (int e = 0; e < 3; e++) {
            int i = e, j = (e + 1) % 3;
            float ex = p->x[j] - p->x[i], ey = p->y[j] - p->y[i];
            float len = sqrtf(ex * ex + ey * ey);
            if (len <= 0.0f) continue;
            float nx = -ey / len, ny = ex / len;
            float pmn = 1e30f, pmx = -1e30f, qmn = 1e30f, qmx = -1e30f;
            for (int k = 0; k < 3; k++) {
                float dp = p->x[k] * nx + p->y[k] * ny, dq = q->x[k] * nx + q->y[k] * ny;
                if (dp < pmn) pmn = dp;
                if (dp > pmx) pmx = dp;
                if (dq < qmn) qmn = dq;
                if (dq > qmx) qmx = dq;
            }
            if (pmx + m < qmn || qmx + m < pmn) return 1;
            /* Touching across this line at exactly one SHARED vertex (a mesh
             * fan): one side has a single vertex within the margin of the line
             * and it is bit-identical to a vertex of the other triangle; all
             * other vertices are clearly off the line. Interiors are disjoint
             * and identical coordinates snap identically, so with a
             * fixed tie-break rule (top-left on all D3D-class GPUs) no sample
             * is covered by both. Same position-math requirement as the shared
             * edge rule below. */
            if (shared_edge_ok && (pmx <= qmn || qmx <= pmn)) {
                const BoTri *lo = (pmx <= qmn) ? p : q, *hi = (pmx <= qmn) ? q : p;
                float lomx = (pmx <= qmn) ? pmx : qmx, himn = (pmx <= qmn) ? qmn : pmn;
                for (int side = 0; side < 2; side++) {
                    const BoTri *s = side ? lo : hi, *o = side ? hi : lo;
                    int near_n = 0, near_k = -1;
                    for (int k = 0; k < 3; k++) {
                        float d = s->x[k] * nx + s->y[k] * ny;
                        int near_ = side ? (d > himn - m) : (d < lomx + m);
                        if (near_) { near_n++; near_k = k; }
                    }
                    if (near_n != 1) continue;
                    for (int k = 0; k < 3; k++)
                        if (o->x[k] == s->x[near_k] && o->y[k] == s->y[near_k]) return 1;
                }
            }
        }
    }
    if (!shared_edge_ok) return 0;
    for (int e = 0; e < 3; e++) {               /* exactly shared edge */
        int i = e, j = (e + 1) % 3, k = (e + 2) % 3;
        for (int f = 0; f < 3; f++) {
            int u = f, v = (f + 1) % 3, w = (f + 2) % 3;
            int same = (a->x[i] == b->x[u] && a->y[i] == b->y[u] && a->x[j] == b->x[v] && a->y[j] == b->y[v]) ||
                       (a->x[i] == b->x[v] && a->y[i] == b->y[v] && a->x[j] == b->x[u] && a->y[j] == b->y[u]);
            if (!same) continue;
            float ex = a->x[j] - a->x[i], ey = a->y[j] - a->y[i];
            float sa = ex * (a->y[k] - a->y[i]) - ey * (a->x[k] - a->x[i]);
            float sb = ex * (b->y[w] - a->y[i]) - ey * (b->x[w] - a->x[i]);
            if ((sa > 0.0f && sb < 0.0f) || (sa < 0.0f && sb > 0.0f)) return 1;
        }
    }
    return 0;
}

/* Triangles pending in one open batch, for the textured/untextured mix test.
 * Capped: past BO_LIST_MAX the list only keeps its union bbox and reports
 * "unknown" (overflow) for anything inside it. A list marked unknown (overflow
 * or freshly switched on while its batch was already open) proves nothing until
 * it is cleared, which happens when its batch starts afresh. */
#define BO_LIST_MAX 256
typedef struct {
    BoTri t[BO_LIST_MAX];
    unsigned char edge_ok[BO_LIST_MAX];   /* shared-edge rule allowed for this tri */
    int n;
    int unknown;                          /* 1 = contents not fully recorded */
    int set;                              /* union bbox valid */
    float ux0, uy0, ux1, uy1;             /* union bbox */
} BoList;

static inline void bo_list_clear(BoList *l) { l->n = 0; l->unknown = 0; l->set = 0; }

static inline void bo_list_add(BoList *l, const BoTri *t, int edge_ok) {
    if (!l->set) { l->ux0 = t->bx0; l->uy0 = t->by0; l->ux1 = t->bx1; l->uy1 = t->by1; l->set = 1; }
    else {
        if (t->bx0 < l->ux0) l->ux0 = t->bx0;
        if (t->by0 < l->uy0) l->uy0 = t->by0;
        if (t->bx1 > l->ux1) l->ux1 = t->bx1;
        if (t->by1 > l->uy1) l->uy1 = t->by1;
    }
    if (l->n < BO_LIST_MAX) { l->t[l->n] = *t; l->edge_ok[l->n] = (unsigned char)(edge_ok ? 1 : 0); l->n++; }
    else l->unknown = 1;
}

/* 1 = cand is proven disjoint from every triangle recorded in l. An unknown
 * list is only trusted for a candidate outside its union bbox when the bbox is
 * valid (overflow keeps the bbox; switch-on marks unknown with no bbox). */
static inline int bo_list_disjoint(const BoList *l, const BoTri *cand, int cand_edge_ok) {
    const float m = BO_SEP_MARGIN;
    if (l->set && (l->ux1 + m < cand->bx0 || cand->bx1 + m < l->ux0 ||
                   l->uy1 + m < cand->by0 || cand->by1 + m < l->uy0)) return 1;
    if (l->unknown) return 0;
    for (int i = 0; i < l->n; i++)
        if (!bo_tris_disjoint(&l->t[i], cand, cand_edge_ok && l->edge_ok[i])) return 0;
    return 1;
}

#endif
