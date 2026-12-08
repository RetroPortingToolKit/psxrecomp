/* Unit test for gpu_vk_batch_order.h: the textured/untextured batch mix rule
 * of the Vulkan renderer (PSX_X_VK_TEXMIX_BATCH).
 *
 * The renderer keeps one textured (T) and one untextured (G) batch. Switch OFF:
 * a prim of one kind always flushes the other kind's open batch first. Switch
 * ON: it flushes the other batch only when the new triangle is not proven
 * disjoint from every triangle pending there. This test runs that rule on
 * synthetic prim streams (same code path as the renderer: bo_list_* calls),
 * counts flushes, and checks painter's order: any two prims that share a
 * covered point must be drawn in submission order. */
#include "../src/gpu_vk_batch_order.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MAXP 4096
typedef struct { int kind; int ntri; BoTri tri[2]; int edge_ok; } Prim;   /* kind 0 = T, 1 = G */

typedef struct {
    int flushes;
    int draw_seq[MAXP];     /* global draw position of each prim */
} Result;

static BoList s_lists[2];

/* mix = 1: switch ON rule; 0: OFF (always flush the other kind). */
static void run(const Prim *p, int n, int mix, Result *r) {
    int open_cnt[2] = {0, 0};
    int pending[2][MAXP]; int seq = 0;
    memset(r, 0, sizeof *r);
    bo_list_clear(&s_lists[0]); bo_list_clear(&s_lists[1]);
#define FLUSH(k) do { if (open_cnt[k]) { r->flushes++; for (int q = 0; q < open_cnt[k]; q++) r->draw_seq[pending[k][q]] = seq++; open_cnt[k] = 0; } } while (0)
    for (int i = 0; i < n; i++) {
        int k = p[i].kind, o = 1 - k;
        if (open_cnt[k] == 0) bo_list_clear(&s_lists[k]);
        for (int t = 0; t < p[i].ntri; t++) {
            if (open_cnt[o] && (!mix || !bo_list_disjoint(&s_lists[o], &p[i].tri[t], p[i].edge_ok))) FLUSH(o);
            bo_list_add(&s_lists[k], &p[i].tri[t], p[i].edge_ok);
        }
        pending[k][open_cnt[k]++] = i;
    }
    FLUSH(0); FLUSH(1);
#undef FLUSH
}

/* Brute-force: does any sample point lie inside both triangles? (fill-rule
 * agnostic: points ON an edge count for both, so a shared edge "overlaps" here
 * only when interiors meet; shared-edge pairs are sampled strictly inside.) */
static int inside(const BoTri *t, float px, float py) {
    float d0 = (t->x[1]-t->x[0])*(py-t->y[0]) - (t->y[1]-t->y[0])*(px-t->x[0]);
    float d1 = (t->x[2]-t->x[1])*(py-t->y[1]) - (t->y[2]-t->y[1])*(px-t->x[1]);
    float d2 = (t->x[0]-t->x[2])*(py-t->y[2]) - (t->y[0]-t->y[2])*(px-t->x[2]);
    const float e = 1e-4f;
    return (d0 > e && d1 > e && d2 > e) || (d0 < -e && d1 < -e && d2 < -e);
}
static int tris_overlap(const BoTri *a, const BoTri *b) {
    float x0 = a->bx0 > b->bx0 ? a->bx0 : b->bx0, x1 = a->bx1 < b->bx1 ? a->bx1 : b->bx1;
    float y0 = a->by0 > b->by0 ? a->by0 : b->by0, y1 = a->by1 < b->by1 ? a->by1 : b->by1;
    if (x0 > x1 || y0 > y1) return 0;
    for (float y = y0; y <= y1; y += 0.125f)
        for (float x = x0; x <= x1; x += 0.125f)
            if (inside(a, x, y) && inside(b, x, y)) return 1;
    return 0;
}
static int prims_overlap(const Prim *a, const Prim *b) {
    for (int i = 0; i < a->ntri; i++) for (int j = 0; j < b->ntri; j++)
        if (tris_overlap(&a->tri[i], &b->tri[j])) return 1;
    return 0;
}
static int order_violations(const Prim *p, int n, const Result *r) {
    int bad = 0;
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++)
        if (r->draw_seq[i] > r->draw_seq[j] && prims_overlap(&p[i], &p[j])) bad++;
    return bad;
}

static void quad_prim(Prim *p, int kind, float x, float y, float w, float h, int edge_ok) {
    float ax[3] = {x, x + w, x}, ay[3] = {y, y, y + h};
    float bx[3] = {x + w, x + w, x}, by[3] = {y, y + h, y + h};
    p->kind = kind; p->ntri = 2; p->edge_ok = edge_ok;
    bo_tri_make(&p->tri[0], ax, ay); bo_tri_make(&p->tri[1], bx, by);
}


/* ---- Unified batch pass model (textured stream with merged untextured) ----
 * Mirrors the renderer's merge rules (gpu_vk_renderer.c geo_prim_begin_ex /
 * tex_append_untextured / gpu_textured_triangle with PSX_X_VK_TEXMIX_BATCH=1):
 *   opaque batch: pass A = colour of opaque textured + opaque untextured, in order.
 *   semi batch:   pass 1 = STP=0 texels of semi textured + opaque untextured,
 *                 pass 2 = STP=1 texels of semi textured (blend),
 *                 pass 3 = semi untextured (blend).
 *   opaque textured joins only an opaque batch; opaque untextured joins an
 *   opaque batch, or a semi batch when disjoint from its blended content;
 *   semi untextured joins a semi batch always; semi textured joins a semi batch
 *   when disjoint from its blended content. Otherwise: flush, new batch.
 * Checked against painting the prims one by one on a pixel grid. */
enum { K_OTEX, K_OUNTEX, K_STEX, K_SUNTEX };
typedef struct { int kind, x0, y0, x1, y1, col; } RectPrim;   /* [x0,x1) x [y0,y1) */
#define GW 48
static int g_ref[GW][GW], g_bat[GW][GW];
static int stp_at(int x, int y) { return ((x + y) & 3) == 0; }   /* STP=1 texel pattern */
static int blend(int dst, int src) { return (dst + src) / 2; }
static void paint(int g[GW][GW], const RectPrim *r, int pass) {
    /* pass: 0 = all content (reference), 1 = opaque part, 2 = semi-tex STP=1 part, 3 = semi untex */
    for (int y = r->y0; y < r->y1; y++) for (int x = r->x0; x < r->x1; x++) {
        int s1 = stp_at(x, y);
        switch (r->kind) {
        case K_OTEX: case K_OUNTEX: if (pass == 0 || pass == 1) g[y][x] = r->col; break;
        case K_STEX:
            if (!s1 && (pass == 0 || pass == 1)) g[y][x] = r->col;
            if (s1 && (pass == 0 || pass == 2)) g[y][x] = blend(g[y][x], r->col);
            break;
        case K_SUNTEX: if (pass == 0 || pass == 3) g[y][x] = blend(g[y][x], r->col); break;
        }
    }
}
static void rect_tris(const RectPrim *r, BoTri t[2]) {
    float x0 = (float)r->x0, y0 = (float)r->y0, x1 = (float)r->x1, y1 = (float)r->y1;
    float ax[3] = {x0, x1, x0}, ay[3] = {y0, y0, y1}, bx[3] = {x1, x1, x0}, by[3] = {y0, y1, y1};
    bo_tri_make(&t[0], ax, ay); bo_tri_make(&t[1], bx, by);
}
static int pass_model(const RectPrim *p, int n, int *flushes) {
    int batch[MAXP], bn = 0, semi = 0; BoList blended; bo_list_clear(&blended);
    *flushes = 0;
    memset(g_ref, 0, sizeof g_ref); memset(g_bat, 0, sizeof g_bat);
    for (int i = 0; i < n; i++) paint(g_ref, &p[i], 0);
#define BFLUSH() do { if (bn) { (*flushes)++; for (int ps = 1; ps <= 3; ps++) for (int q = 0; q < bn; q++) paint(g_bat, &p[batch[q]], ps); bn = 0; bo_list_clear(&blended); } } while (0)
    for (int i = 0; i < n; i++) {
        BoTri t[2]; rect_tris(&p[i], t);
        int k = p[i].kind, want_semi = (k == K_STEX || k == K_SUNTEX);
        int join = 0;
        if (bn == 0) join = 0;
        else if (k == K_OTEX) join = !semi;
        else if (k == K_OUNTEX) join = !semi || (bo_list_disjoint(&blended, &t[0], 1) && bo_list_disjoint(&blended, &t[1], 1));
        else if (k == K_SUNTEX) join = semi;
        else join = semi && bo_list_disjoint(&blended, &t[0], 1) && bo_list_disjoint(&blended, &t[1], 1);
        if (!join) { BFLUSH(); semi = want_semi; }
        batch[bn++] = i;
        if (want_semi) { bo_list_add(&blended, &t[0], 1); bo_list_add(&blended, &t[1], 1); }
    }
    BFLUSH();
#undef BFLUSH
    return memcmp(g_ref, g_bat, sizeof g_ref) == 0;
}

static Prim P[MAXP];
static RectPrim RP[MAXP];
static Result R;

int main(void) {
    /* 1. Interleaved T/G quads, separated by 2 px gaps: ON = no ping-pong
     *    (one flush per kind), OFF = one flush per prim. */
    int n = 0;
    for (int i = 0; i < 64; i++) quad_prim(&P[n++], i & 1, (float)(i % 16) * 20.0f, (float)(i / 16) * 20.0f, 18.0f, 18.0f, 1);
    run(P, n, 1, &R);
    CHECK(R.flushes == 2, "disjoint interleaved ON: flushes=%d (want 2)", R.flushes);
    CHECK(order_violations(P, n, &R) == 0, "disjoint interleaved ON: order");
    run(P, n, 0, &R);
    CHECK(R.flushes == 64, "disjoint interleaved OFF: flushes=%d (want 64)", R.flushes);

    /* 2. Interleaved T/G on the SAME spot: every prim overlaps the previous one,
     *    ON must flush exactly like OFF and keep order. */
    n = 0;
    for (int i = 0; i < 32; i++) quad_prim(&P[n++], i & 1, 10.0f + (float)i, 10.0f, 30.0f, 30.0f, 1);
    run(P, n, 1, &R);
    int on_flushes = R.flushes;
    CHECK(order_violations(P, n, &R) == 0, "overlapping ON: order");
    run(P, n, 0, &R);
    CHECK(on_flushes == R.flushes, "overlapping ON flushes=%d OFF=%d (want equal)", on_flushes, R.flushes);

    /* 3. A mesh: grid of quads sharing edges, kinds in a checkerboard. Shared
     *    edges are disjoint by the fill rule -> 2 flushes; with the shared-edge
     *    rule disallowed (perspective tris) it must fall back to flushing. */
    n = 0;
    for (int gy = 0; gy < 8; gy++) for (int gx = 0; gx < 8; gx++)
        quad_prim(&P[n++], (gx + gy) & 1, (float)gx * 16.0f, (float)gy * 16.0f, 16.0f, 16.0f, 1);
    run(P, n, 1, &R);
    CHECK(R.flushes == 2, "mesh shared edges ON: flushes=%d (want 2)", R.flushes);
    CHECK(order_violations(P, n, &R) == 0, "mesh ON: order");
    for (int i = 0; i < n; i++) P[i].edge_ok = 0;
    run(P, n, 1, &R);
    CHECK(R.flushes > 2, "mesh without shared-edge rule: flushes=%d (want > 2)", R.flushes);
    CHECK(order_violations(P, n, &R) == 0, "mesh no-edge ON: order");

    /* 4. Near-touching (gap below the margin) counts as overlapping. */
    n = 0;
    quad_prim(&P[n++], 0, 0.0f, 0.0f, 10.0f, 10.0f, 1);
    quad_prim(&P[n++], 1, 10.0f + BO_SEP_MARGIN / 2.0f, 0.0f, 10.0f, 10.0f, 1);
    run(P, n, 1, &R);
    CHECK(R.draw_seq[0] < R.draw_seq[1], "near-touching: order kept");
    CHECK(R.flushes == 2, "near-touching: flushes=%d", R.flushes);
    {   /* and the T batch must have been flushed BEFORE G was opened on it: */
        BoList l; bo_list_clear(&l); bo_list_add(&l, &P[0].tri[0], 1); bo_list_add(&l, &P[0].tri[1], 1);
        CHECK(!bo_list_disjoint(&l, &P[1].tri[0], 1) || !bo_list_disjoint(&l, &P[1].tri[1], 1), "near-touching not proven disjoint");
    }

    /* 4b. Shared vertex only (fan) is disjoint; a T-junction (vertex touching
     *     the middle of the other's edge) is not proven disjoint. */
    {
        float ax[3] = {0, 10, 0}, ay[3] = {0, 0, 10};
        float bx[3] = {10, 20, 20}, by[3] = {0, 0, 10};      /* touches A only at (10,0) */
        BoTri a, b; bo_tri_make(&a, ax, ay); bo_tri_make(&b, bx, by);
        CHECK(bo_tris_disjoint(&a, &b, 1) == 1, "shared vertex: disjoint");
        CHECK(bo_tris_disjoint(&a, &b, 0) == 0, "shared vertex without edge rule: not proven");
        float cx[3] = {10, 20, 20}, cy[3] = {0, -5, 5};
        float dx[3] = {10, 10, 0}, dy[3] = {-10, 10, 0};       /* edge x=10 from -10..10 */
        BoTri c, d; bo_tri_make(&c, cx, cy); bo_tri_make(&d, dx, dy);
        CHECK(bo_tris_disjoint(&c, &d, 1) == 0, "T-junction: not proven disjoint");
    }

    /* 5. Overflow: > BO_LIST_MAX tris pending -> only the union bbox is trusted. */
    {
        BoList l; bo_list_clear(&l);
        for (int i = 0; i < BO_LIST_MAX + 10; i++) {
            float x[3] = {(float)(i % 40) * 4.0f, (float)(i % 40) * 4.0f + 3.0f, (float)(i % 40) * 4.0f};
            float y[3] = {(float)(i / 40) * 4.0f, (float)(i / 40) * 4.0f, (float)(i / 40) * 4.0f + 3.0f};
            BoTri t; bo_tri_make(&t, x, y); bo_list_add(&l, &t, 1);
        }
        CHECK(l.unknown == 1, "overflow marks unknown");
        float fx[3] = {500, 510, 500}, fy[3] = {500, 500, 510};
        BoTri far; bo_tri_make(&far, fx, fy);
        CHECK(bo_list_disjoint(&l, &far, 1) == 1, "overflow: outside union bbox is disjoint");
        float nx[3] = {1.5f, 1.6f, 1.5f}, ny[3] = {3.5f, 3.5f, 3.6f};   /* in a gap but inside the bbox */
        BoTri near_; bo_tri_make(&near_, nx, ny);
        CHECK(bo_list_disjoint(&l, &near_, 1) == 0, "overflow: inside union bbox is not trusted");
        /* switch-on with a batch already open: unknown, no bbox -> nothing proven */
        BoList u; bo_list_clear(&u); u.unknown = 1;
        CHECK(bo_list_disjoint(&u, &far, 1) == 0, "unknown list proves nothing");
        bo_list_clear(&u);
        CHECK(bo_list_disjoint(&u, &far, 1) == 1, "cleared empty list is disjoint");
    }

    /* 6. Fuzz: random small triangles/quads of random kind; painter's order
     *    must hold for every overlapping pair, and ON must never flush more
     *    than OFF. Also: every pair the test proves disjoint has no common
     *    interior sample. */
    srand(12345);
    int fuzz_bad = 0, fuzz_more = 0, fuzz_disjoint_wrong = 0;
    for (int round = 0; round < 40; round++) {
        n = 300;
        for (int i = 0; i < n; i++) {
            float cx = (float)(rand() % 320), cy = (float)(rand() % 240);
            if (rand() & 1) {
                quad_prim(&P[i], rand() & 1, cx, cy, (float)(1 + rand() % 24), (float)(1 + rand() % 24), rand() & 1);
            } else {
                float x[3], y[3];
                for (int k = 0; k < 3; k++) { x[k] = cx + (float)(rand() % 33 - 16) + (float)(rand() % 16) / 16.0f;
                                              y[k] = cy + (float)(rand() % 33 - 16) + (float)(rand() % 16) / 16.0f; }
                P[i].kind = rand() & 1; P[i].ntri = 1; P[i].edge_ok = rand() & 1;
                bo_tri_make(&P[i].tri[0], x, y);
            }
        }
        run(P, n, 1, &R);
        int fon = R.flushes;
        fuzz_bad += order_violations(P, n, &R);
        run(P, n, 0, &R);
        if (fon > R.flushes) fuzz_more++;
        for (int i = 0; i + 1 < n; i++)
            for (int a = 0; a < P[i].ntri; a++) for (int b = 0; b < P[i + 1].ntri; b++)
                if (bo_tris_disjoint(&P[i].tri[a], &P[i + 1].tri[b], 1) && tris_overlap(&P[i].tri[a], &P[i + 1].tri[b]))
                    fuzz_disjoint_wrong++;
    }
    CHECK(fuzz_bad == 0, "fuzz: %d order violations", fuzz_bad);
    CHECK(fuzz_more == 0, "fuzz: ON flushed more than OFF in %d rounds", fuzz_more);
    CHECK(fuzz_disjoint_wrong == 0, "fuzz: %d pairs proven disjoint but overlapping", fuzz_disjoint_wrong);


    /* 7. Unified pass model: random rect streams of all four kinds; batched
     *    passes must paint exactly what one-by-one painting does. Plus: an
     *    interleaved opaque textured/untextured stream is ONE batch even when
     *    every prim overlaps the previous one. */
    {
        int fl, bad = 0;
        for (int i = 0; i < 40; i++) {
            RP[i].kind = (i & 1) ? K_OUNTEX : K_OTEX;
            RP[i].x0 = i % 20; RP[i].y0 = 3; RP[i].x1 = RP[i].x0 + 12; RP[i].y1 = 20; RP[i].col = 10 + i * 5;
        }
        CHECK(pass_model(RP, 40, &fl), "unified: overlapping opaque tex/untex paints like sequential");
        CHECK(fl == 1, "unified: overlapping opaque tex/untex flushes=%d (want 1)", fl);
        srand(777);
        for (int round = 0; round < 3000; round++) {
            int m = 2 + rand() % 12;
            for (int i = 0; i < m; i++) {
                RP[i].kind = rand() % 4;
                RP[i].x0 = rand() % (GW - 1); RP[i].y0 = rand() % (GW - 1);
                RP[i].x1 = RP[i].x0 + 1 + rand() % (GW - RP[i].x0 - 1 > 16 ? 16 : GW - RP[i].x0 - 1);
                RP[i].y1 = RP[i].y0 + 1 + rand() % (GW - RP[i].y0 - 1 > 16 ? 16 : GW - RP[i].y0 - 1);
                RP[i].col = 1 + rand() % 250;
            }
            if (!pass_model(RP, m, &fl)) bad++;
        }
        CHECK(bad == 0, "unified pass model: %d of 3000 random streams differ from sequential", bad);
    }

    if (g_fail) { printf("test_vk_batch_order: %d FAILED\n", g_fail); return 1; }
    printf("test_vk_batch_order: all passed\n");
    return 0;
}
