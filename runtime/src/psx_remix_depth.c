/* psx_remix_depth.c -- the depth of the picture, for an enabled remix package.
 *
 * See psx_remix_depth.h and docs/VISUAL_REMIX.md. Host memory only: nothing
 * here reads guest RAM or changes what is drawn.
 *
 * The work itself (the run_ functions) happens on one worker thread, in the
 * order of the calls, from copies of everything the caller passed. s_d belongs
 * to that thread from start() to stop(). Without a thread each call does its
 * work at once, with the same result. */
#include "psx_remix_depth.h"

#include "psx_board_config.h"
#include "psx_remix_worker.h"

#include <math.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define VRAM_W PSX_GPU_VRAM_WIDTH
#define VRAM_H PSX_GPU_VRAM_HEIGHT
#define SCALE 1                    /* depth samples per native pixel and axis */
#define TILE 16                    /* native pixels per bookkeeping tile */
#define TILES_X (VRAM_W / TILE)
#define TILES_Y (VRAM_H / TILE)
#define RECORDS 65536u             /* draws without a GTE origin, a ring */
#define LISTS 1024u                /* ordering tables, a ring */
#define WIDE_PLANES 4
/* The largest upload fits twice. */
#define RING_BYTES ((size_t)VRAM_W * VRAM_H * 2 * 4)
#define ROW_MAX (2048 * SCALE)      /* samples across the widest picture described */

/* One sample is the nearest GTE surface (H / SZ, 0 = none) and the draws
 * without a GTE origin that lie over it. */
typedef struct Plane {
    float *near_z;
    uint32_t *solid, *blend;       /* record ids, 0 = none */
    int w, h;                      /* samples */
    int base, dx;                  /* wide planes: the framebuffer's x, and VRAM x to plane x */
    uint32_t seq;                  /* the last draw into it */
} Plane;

typedef struct Record {
    uint32_t id, seq, list;
    int32_t rank, h;
    float prev_z;                  /* SZ of the GTE draw before it this frame, 0 = none */
    uint32_t resolved;             /* the picture kind/depth below were worked out for */
    float depth;
    uint8_t tagged, polygon, kind;
} Record;
enum { KIND_NONE, KIND_WORLD, KIND_HUD };

typedef struct List {
    uint32_t id;
    int32_t end_rank;              /* empty entries in the whole table, once it is drawn */
    int32_t last_rank;             /* the entry of its last draw: the nearest one in use */
    int tagged;                    /* the title config names sprite functions, and they run */
    uint32_t n;                    /* GTE draws that carried a rank */
    double r, z, rr, rz, zz;
} List;

typedef struct Depth {
    Plane vram, wide[WIDE_PLANES];
    int wide_w;
    uint32_t gte_seq[TILES_Y][TILES_X];     /* the last GTE draw to touch a tile */
    /* What was uploaded, filled and copied: the words textures are read from.
     * A drawn pixel's colour is not known here. */
    uint16_t words[VRAM_H][VRAM_W];
    uint8_t drawn[VRAM_H][VRAM_W];
    uint8_t drawn_tile[TILES_Y][TILES_X];   /* may hold drawn pixels */
    /* Which 4-bit values the words of a tile hold; worked out when asked for. */
    uint16_t nibbles[TILES_Y][TILES_X];
    uint8_t nibbles_known[TILES_Y][TILES_X];
    float row_depth[ROW_MAX];
    uint32_t row_mask[ROW_MAX];
    Record records[RECORDS];
    List lists[LISTS];
    uint32_t seq, record_id, list_id, picture_id;
    int in_list;
    int last_area[4];
    float prev_z;
    PsxRemixPrim prim;
    int prim_gte;
    uint32_t prim_record;
    int tri[3];
} Depth;

static Depth *s_d;
/* Kept apart from the tags of gpu.c, which belong to widescreen and are part of
 * a saved state. */
#define TAGS 4096u
#define TAG_PROBES 8u
static struct { uint32_t key, frame; } s_tags[TAGS];
static atomic_int s_on;
static PsxRemixWorker *s_worker;   /* NULL: every call is done at once */

static void run(const void *op);

int psx_remix_depth_on(void) { return atomic_load_explicit(&s_on, memory_order_acquire); }
void psx_remix_depth_pause(void) {
    atomic_store(&s_on, 0);
    psx_remix_depth_unthread();
}
void psx_remix_depth_unthread(void) {
    psx_remix_worker_stop(s_worker);
    s_worker = NULL;
}

static void plane_free(Plane *p) {
    free(p->near_z);
    free(p->solid);
    free(p->blend);
    memset(p, 0, sizeof(*p));
}

static int plane_alloc(Plane *p, int w, int h, int base) {
    const size_t n = (size_t)w * SCALE * (size_t)h * SCALE;
    p->near_z = (float *)calloc(n, sizeof(float));
    p->solid = (uint32_t *)calloc(n, sizeof(uint32_t));
    p->blend = (uint32_t *)calloc(n, sizeof(uint32_t));
    p->w = w * SCALE;
    p->h = h * SCALE;
    p->base = base;
    if (p->near_z && p->solid && p->blend) return 1;
    plane_free(p);
    return 0;
}

void psx_remix_depth_stop(void) {
    psx_remix_depth_pause();
    if (!s_d) return;
    memset(s_tags, 0, sizeof(s_tags));
    plane_free(&s_d->vram);
    for (int i = 0; i < WIDE_PLANES; i++) plane_free(&s_d->wide[i]);
    free(s_d);
    s_d = NULL;
}

int psx_remix_depth_start(void) {
    psx_remix_depth_stop();
    s_d = (Depth *)calloc(1, sizeof(*s_d));
    if (!s_d) return 0;
    if (!plane_alloc(&s_d->vram, VRAM_W, VRAM_H, 0)) {
        psx_remix_depth_stop();
        return 0;
    }
    s_worker = psx_remix_worker_start(run, RING_BYTES);
    atomic_store(&s_on, 1);
    return 1;
}

void psx_remix_depth_tag(uint32_t key, uint32_t frame) {
    if (!key) return;
    uint32_t slot = (key >> 2) % TAGS;
    for (uint32_t i = 0; i < TAG_PROBES; i++) {
        const uint32_t at = ((key >> 2) + i) % TAGS;
        if (s_tags[at].key == key || !s_tags[at].key) { slot = at; break; }
        if (frame - s_tags[at].frame > 2) slot = at;     /* stale */
    }
    s_tags[slot].key = key;
    s_tags[slot].frame = frame;
}

int psx_remix_depth_tagged(uint32_t key, uint32_t frame) {
    for (uint32_t i = 0; key && i < TAG_PROBES; i++) {
        const uint32_t at = ((key >> 2) + i) % TAGS;
        if (s_tags[at].key == key && frame - s_tags[at].frame <= 2) return 1;
    }
    return 0;
}

/* ---- commands ------------------------------------------------------------ */

static List *list_get(uint32_t id) {
    List *l = &s_d->lists[id % LISTS];
    return id && l->id == id ? l : NULL;
}

static void run_prim(const PsxRemixPrim *p) {
    Depth *d = s_d;
    if (p->flags & PSX_REMIX_PRIM_LIST_BEGIN) {
        if (++d->list_id == 0) d->list_id = 1;
        List *l = &d->lists[d->list_id % LISTS];
        memset(l, 0, sizeof(*l));
        l->id = d->list_id;
        l->end_rank = -1;
        l->last_rank = PSX_REMIX_NO_RANK;
        d->in_list = 1;
        return;
    }
    if (p->flags & PSX_REMIX_PRIM_LIST_END) {
        List *l = d->in_list ? list_get(d->list_id) : NULL;
        if (l) l->end_rank = p->rank;
        d->in_list = 0;
        return;
    }
    d->prim = *p;
    d->tri[0] = 0; d->tri[1] = 1; d->tri[2] = 2;
    d->seq++;
    List *l = d->in_list ? list_get(d->list_id) : NULL;
    if (l) {
        l->last_rank = p->rank;
        if (p->flags & PSX_REMIX_PRIM_TAGGED) l->tagged = 1;
    }
    float sum = 0;
    int known = 0;
    for (int i = 0; i < p->vertices; i++)
        if (p->z[i] > 0) { sum += (float)p->z[i]; known++; }
    d->prim_gte = known > 0;
    d->prim_record = 0;
    if (known) {
        const float mean = sum / (float)known;
        /* A vertex whose shadow was lost sits with the others. */
        for (int i = 0; i < p->vertices; i++)
            if (p->z[i] <= 0) d->prim.z[i] = (int32_t)mean;
        d->prev_z = mean;
        if (l && p->rank != PSX_REMIX_NO_RANK) {
            const double r = p->rank, z = mean;
            l->n++;
            l->r += r; l->z += z; l->rr += r * r; l->rz += r * z; l->zz += z * z;
        }
        return;
    }
    if (++d->record_id == 0) d->record_id = 1;
    Record *r = &d->records[d->record_id % RECORDS];
    memset(r, 0, sizeof(*r));
    r->id = d->prim_record = d->record_id;
    r->seq = d->seq;
    r->list = d->in_list ? d->list_id : 0;
    r->rank = p->rank;
    r->h = p->h;
    r->prev_z = d->prev_z;
    r->tagged = (p->flags & PSX_REMIX_PRIM_TAGGED) != 0;
    r->polygon = p->vertices > 2;
}

static void run_vertices(int a, int b, int c) {
    s_d->tri[0] = a & 3; s_d->tri[1] = b & 3; s_d->tri[2] = c & 3;
}

/* ---- texels -------------------------------------------------------------- */

static uint32_t tile_nibbles(int ty, int tx) {
    Depth *d = s_d;
    if (!d->nibbles_known[ty][tx]) {
        uint32_t seen = 0;
        for (int y = ty * TILE; y < (ty + 1) * TILE; y++)
            for (int x = tx * TILE; x < (tx + 1) * TILE; x++) {
                const uint32_t w = d->words[y][x];
                seen |= 1u << (w & 15) | 1u << (w >> 4 & 15) | 1u << (w >> 8 & 15) | 1u << (w >> 12);
            }
        d->nibbles[ty][tx] = (uint16_t)seen;
        d->nibbles_known[ty][tx] = 1;
    }
    return d->nibbles[ty][tx];
}
static void words_changed(int x, int y, int w, int h) {
    for (int ty = y / TILE; ty <= (y + h - 1) / TILE; ty++)
        memset(&s_d->nibbles_known[ty][x / TILE], 0, (size_t)((x + w - 1) / TILE - x / TILE + 1));
}

typedef struct Texels {
    const uint16_t *clut;          /* the palette's row */
    int clut_x;
    int page_x, page_y, mode, shift;
    int and_u, and_v, or_u, or_v;
    int drawn;                     /* some texels may be the GPU's own drawing */
    uint32_t opaque, blended;      /* 4-bit textures: by palette index */
    int plain;                     /* every texel is opaque and none may blend */
} Texels;

static void texels_begin(Texels *t, const PsxRemixTarget *target, const PsxRemixTexture *tex,
                         int corners) {
    t->mode = (tex->page >> 7) & 3;
    t->shift = t->mode == 0 ? 2 : t->mode == 1 ? 1 : 0;
    t->page_x = (tex->page & 15) * 64;
    t->page_y = (int)(PSX_GPU_TPAGE_Y_BITS(tex->page)) * 256;
    t->clut = s_d->words[tex->clut_y & PSX_GPU_VRAM_Y_MASK];
    t->clut_x = tex->clut_x;
    t->and_u = 255 & ~(target->window[0] * 8);
    t->and_v = 255 & ~(target->window[1] * 8);
    t->or_u = (target->window[2] & target->window[0]) * 8;
    t->or_v = (target->window[3] & target->window[1]) * 8;
    t->opaque = t->blended = 0;
    if (t->mode == 0)
        for (int i = 0; i < 16; i++) {
            const uint16_t c = t->clut[(t->clut_x + i) & (VRAM_W - 1)];
            t->opaque |= (uint32_t)(c != 0) << i;
            t->blended |= (uint32_t)(c >> 15) << i;
        }
    int u0 = 255, u1 = 0, v0 = 255, v1 = 0;
    for (int i = 0; i < corners; i++) {
        const int u = tex->u[i], v = tex->v[i];
        if (u < u0) u0 = u;
        if (u > u1) u1 = u;
        if (v < v0) v0 = v;
        if (v > v1) v1 = v;
    }
    /* A window or a wrap can reach the whole page. */
    if (target->window[0] | target->window[1] || u0 < 0 || v0 < 0 || u1 > 255 || v1 > 255) {
        u0 = v0 = 0;
        u1 = v1 = 255;
    }
    t->drawn = 0;
    uint32_t seen = 0;             /* the palette indices in reach, and more */
    for (int y = (t->page_y + v0) / TILE; y <= (t->page_y + v1) / TILE; y++)
        for (int x = (t->page_x + (u0 >> t->shift)) / TILE;
             x <= (t->page_x + (u1 >> t->shift)) / TILE; x++) {
            t->drawn |= s_d->drawn_tile[y % TILES_Y][x % TILES_X];
            if (t->mode == 0 && !t->drawn && !(seen & ~t->opaque))
                seen |= tile_nibbles(y % TILES_Y, x % TILES_X);
        }
    t->plain = t->mode == 0 && !t->drawn && !(seen & ~t->opaque) && !(seen & t->blended);
}

/* What a texel draws: nothing, an opaque pixel or one that may blend. A texel
 * the GPU drew itself counts as opaque. */
enum { TEXEL_NONE, TEXEL_OPAQUE, TEXEL_BLENDS };
static inline int texel(const Texels *t, int u, int v) {
    u = (u & t->and_u) | t->or_u;
    v = (v & t->and_v) | t->or_v;
    const int x = (t->page_x + (u >> t->shift)) & (VRAM_W - 1);
    const int y = (t->page_y + v) & PSX_GPU_VRAM_Y_MASK;
    if (t->drawn && s_d->drawn[y][x]) return TEXEL_OPAQUE;
    uint16_t word = s_d->words[y][x];
    if (t->mode == 0) {
        const int i = (word >> ((u & 3) * 4)) & 15;
        return (int)((t->opaque >> i) & 1) << ((t->blended >> i) & 1);
    }
    if (t->mode == 1)
        word = t->clut[(t->clut_x + ((word >> ((u & 1) * 8)) & 255)) & (VRAM_W - 1)];
    return word ? 1 + (word >> 15) : TEXEL_NONE;
}

/* ---- raster -------------------------------------------------------------- */

/* Values along a row, at its first sample and per sample. */
typedef struct Row { float z, dz, u, du, v, dv; } Row;

static void row_draw(Plane *p, int sy, int x0, int x1, Row a, const Texels *tex, int semi) {
    float *near_z = p->near_z + (size_t)sy * p->w;
    uint32_t *solid = p->solid + (size_t)sy * p->w;
    uint32_t *blend = p->blend + (size_t)sy * p->w;
    const uint32_t record = s_d->prim_record;
    const int gte = s_d->prim_gte, n = x1 - x0;
    /* Drawn before any 3D this frame: what an older frame left is behind it. */
    const int first = !gte && s_d->prev_z == 0;
    near_z += x0; solid += x0; blend += x0;
    if (!tex || tex->plain) {
        if (semi && !tex) {                    /* glass: what is behind it stays */
            if (!gte) for (int i = 0; i < n; i++) blend[i] = record;
            return;
        }
        for (int i = 0; i < n; i++) solid[i] = record;   /* 0 for a GTE draw */
        memset(blend, 0, (size_t)n * sizeof(*blend));
        if (gte) for (int i = 0; i < n; i++) near_z[i] = a.z + a.dz * (float)i;
        else if (first) memset(near_z, 0, (size_t)n * sizeof(*near_z));
        return;
    }
    const Texels t = *tex;
    int32_t u = (int32_t)(a.u * 65536.0f), v = (int32_t)(a.v * 65536.0f);
    const int32_t du = (int32_t)(a.du * 65536.0f), dv = (int32_t)(a.dv * 65536.0f);
    if (gte && !semi && !t.drawn && t.mode < 2) {
        /* Most of a scene. No branch on the texel: cutouts are unpredictable. */
        for (int i = 0; i < n; i++, u += du, v += dv) {
            const int tu = ((u >> 16) & t.and_u) | t.or_u, tv = ((v >> 16) & t.and_v) | t.or_v;
            const uint32_t word = s_d->words[(t.page_y + tv) & PSX_GPU_VRAM_Y_MASK]
                                            [(t.page_x + (tu >> t.shift)) & (VRAM_W - 1)];
            const uint32_t hit = t.mode == 0
                ? (t.opaque >> ((word >> ((tu & 3) * 4)) & 15)) & 1
                : t.clut[(t.clut_x + ((word >> ((tu & 1) * 8)) & 255)) & (VRAM_W - 1)] != 0;
            const float z = a.z + a.dz * (float)i, z0 = near_z[i];
            const uint32_t s0 = solid[i], b0 = blend[i];
            near_z[i] = hit ? z : z0;
            solid[i] = hit ? 0 : s0;
            blend[i] = hit ? 0 : b0;
        }
        return;
    }
    for (int i = 0; i < n; i++, u += du, v += dv) {
        const int kind = texel(&t, u >> 16, v >> 16);
        if (kind == TEXEL_NONE) continue;
        if (semi && kind == TEXEL_BLENDS) {
            if (!gte) blend[i] = record;
            continue;
        }
        solid[i] = record;
        blend[i] = 0;
        if (gte) near_z[i] = a.z + a.dz * (float)i;
        else if (first) near_z[i] = 0;
    }
}

typedef struct View { Plane *plane; int dx; int x0, y0, x1, y1; } View;   /* samples, exclusive end */

static Plane *wide_plane(int base, int w, int create) {
    Depth *d = s_d;
    if (w != d->wide_w) {
        if (!create) return NULL;
        for (int i = 0; i < WIDE_PLANES; i++) plane_free(&d->wide[i]);
        d->wide_w = w;
    }
    for (int i = 0; i < WIDE_PLANES; i++)
        if (d->wide[i].near_z && d->wide[i].base == base) return &d->wide[i];
    for (int i = 0; create && i < WIDE_PLANES; i++)
        if (!d->wide[i].near_z) return plane_alloc(&d->wide[i], w, VRAM_H, base) ? &d->wide[i] : NULL;
    return NULL;
}

/* The plane a draw goes into: the wide surface while one mirrors the
 * framebuffer (it holds the native picture too), else VRAM. */
static int view_of(const PsxRemixTarget *t, View *out) {
    const int y0 = t->area[1] < 0 ? 0 : t->area[1];
    const int y1 = t->area[3] >= VRAM_H ? VRAM_H : t->area[3] + 1;
    const int x0 = t->area[0] < 0 ? 0 : t->area[0];
    const int x1 = t->area[2] >= VRAM_W ? VRAM_W : t->area[2] + 1;
    if (x1 <= x0 || y1 <= y0) return 0;
    Plane *p = t->wide_base >= 0 && t->wide_w > 0 ? wide_plane(t->wide_base, t->wide_w, 1) : NULL;
    if (p) {
        p->dx = t->wide_dx;
        *out = (View){ p, t->wide_dx, 0, y0 * SCALE, p->w, y1 * SCALE };
    } else {
        *out = (View){ &s_d->vram, 0, x0 * SCALE, y0 * SCALE, x1 * SCALE, y1 * SCALE };
    }
    out->plane->seq = s_d->seq;
    return 1;
}

/* Note where a draw landed. Returns 0 when it cannot be seen. */
static int touch(const PsxRemixTarget *t, int x0, int y0, int x1, int y1, int solid) {
    Depth *d = s_d;
    memcpy(d->last_area, t->area, sizeof(d->last_area));
    if (x0 < t->area[0]) x0 = t->area[0];
    if (y0 < t->area[1]) y0 = t->area[1];
    if (x1 > t->area[2]) x1 = t->area[2];
    if (y1 > t->area[3]) y1 = t->area[3];
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= VRAM_W) x1 = VRAM_W - 1;
    if (y1 >= VRAM_H) y1 = VRAM_H - 1;
    if (y1 < y0) return 0;
    if (x1 < x0) return t->wide_base >= 0;   /* in a margin of the wide surface */
    for (int y = y0 / TILE; y <= y1 / TILE; y++)
        for (int x = x0 / TILE; x <= x1 / TILE; x++) {
            if (d->prim_gte && solid) d->gte_seq[y][x] = d->seq;
            d->drawn_tile[y][x] = 1;
        }
    for (int y = y0; y <= y1; y++) memset(&d->drawn[y][x0], 1, (size_t)(x1 - x0 + 1));
    return 1;
}

/* A blended draw over the whole drawing area is a fade or a tint of the
 * picture, not something shown on it. */
static int covers_area(const PsxRemixTarget *t, int x0, int y0, int x1, int y1) {
    return x0 <= t->area[0] && y0 <= t->area[1] && x1 >= t->area[2] && y1 >= t->area[3];
}

static float near_of(float z) {
    const float h = s_d->prim.h > 0 ? (float)s_d->prim.h : 1.0f;
    return h / (z > 1.0f ? z : 1.0f);
}

static int min3(int a, int b, int c) { return a < b ? (a < c ? a : c) : (b < c ? b : c); }
static int max3(int a, int b, int c) { return a > b ? (a > c ? a : c) : (b > c ? b : c); }

static void triangle(const PsxRemixTarget *t, const int x[3], const int y[3],
                     const PsxRemixTexture *tex, const float near_z[3]) {
    const float ax = (float)(x[1] - x[0]), ay = (float)(y[1] - y[0]);
    const float bx = (float)(x[2] - x[0]), by = (float)(y[2] - y[0]);
    const float area = ax * by - bx * ay;
    if (area == 0) return;
    float value[3][3] = { { near_z[0], near_z[1], near_z[2] } };
    if (tex)
        for (int i = 0; i < 3; i++) {
            value[1][i] = (float)tex->u[i];
            value[2][i] = (float)tex->v[i];
        }
    float gx[3], gy[3];
    for (int i = 0; i < 3; i++) {
        const float p = value[i][1] - value[i][0], q = value[i][2] - value[i][0];
        gx[i] = (p * by - q * ay) / area;
        gy[i] = (q * ax - p * bx) / area;
    }
    Texels texels;
    if (tex) texels_begin(&texels, t, tex, 3);
    const float step = 1.0f / SCALE, center = SCALE > 1 ? step * 0.5f : 0.0f;
    View view;
    if (view_of(t, &view)) {
        const View *w = &view;
        int s0 = min3(y[0], y[1], y[2]) * SCALE, s1 = max3(y[0], y[1], y[2]) * SCALE;
        if (s0 < w->y0) s0 = w->y0;
        if (s1 > w->y1) s1 = w->y1;
        for (int sy = s0; sy < s1; sy++) {
            const float fy = (float)sy * step + center;
            float left = 1e9f, right = -1e9f;
            for (int i = 0; i < 3; i++) {
                const int j = i == 2 ? 0 : i + 1;
                const float ya = (float)y[i], yb = (float)y[j];
                if ((fy < ya) == (fy < yb)) continue;
                const float at = (float)x[i] + (fy - ya) * (float)(x[j] - x[i]) / (yb - ya);
                if (at < left) left = at;
                if (at > right) right = at;
            }
            if (right <= left) continue;
            int x0 = (int)ceilf((left + (float)w->dx - center) * SCALE);
            int x1 = (int)ceilf((right + (float)w->dx - center) * SCALE);
            if (x0 < w->x0) x0 = w->x0;
            if (x1 > w->x1) x1 = w->x1;
            if (x1 <= x0) continue;
            const float fx = (float)x0 * step + center - (float)w->dx - (float)x[0];
            const float dy = fy - (float)y[0];
            Row row = { value[0][0] + gx[0] * fx + gy[0] * dy, gx[0] * step, 0, 0, 0, 0 };
            if (tex) {
                row.u = value[1][0] + gx[1] * fx + gy[1] * dy; row.du = gx[1] * step;
                row.v = value[2][0] + gx[2] * fx + gy[2] * dy; row.dv = gx[2] * step;
            }
            row_draw(w->plane, sy, x0, x1, row, tex ? &texels : NULL, t->semi);
        }
    }
}

static void run_triangle(const PsxRemixTarget *t, const int x[3], const int y[3],
                              const PsxRemixTexture *tex, const float *z) {
    Depth *d = s_d;
    if (d->prim.vertices < 3) return;
    const int x0 = min3(x[0], x[1], x[2]), x1 = max3(x[0], x[1], x[2]);
    const int y0 = min3(y[0], y[1], y[2]), y1 = max3(y[0], y[1], y[2]);
    if (!touch(t, x0, y0, x1 - 1, y1 - 1, tex || !t->semi)) return;
    float near_z[3];
    for (int i = 0; i < 3; i++)
        near_z[i] = z ? near_of(z[i]) : near_of((float)d->prim.z[d->tri[i]]);
    triangle(t, x, y, tex, near_z);
}

static void run_rect(const PsxRemixTarget *t, int x, int y, int w, int h,
                          const PsxRemixTexture *tex) {
    Depth *d = s_d;
    if (w <= 0 || h <= 0 || !touch(t, x, y, x + w - 1, y + h - 1, tex || !t->semi)) return;
    if (t->semi && covers_area(t, x, y, x + w - 1, y + h - 1)) return;
    float c[4] = { 0, 0, 0, 0 };   /* top left, top right, bottom left, bottom right */
    if (d->prim_gte)
        for (int i = 0; i < 4; i++)
            c[i] = near_of((float)d->prim.z[d->prim.vertices == 4 ? d->prim.corner[i] & 3 : 0]);
    Texels texels;
    if (tex) texels_begin(&texels, t, tex, 2);
    const float step = 1.0f / SCALE, center = SCALE > 1 ? step * 0.5f : 0.0f;
    View view;
    if (view_of(t, &view)) {
        const View *o = &view;
        int x0 = (x + o->dx) * SCALE, x1 = (x + o->dx + w) * SCALE;
        int y0 = y * SCALE, y1 = (y + h) * SCALE;
        if (x0 < o->x0) x0 = o->x0;
        if (x1 > o->x1) x1 = o->x1;
        if (y0 < o->y0) y0 = o->y0;
        if (y1 > o->y1) y1 = o->y1;
        if (x1 <= x0) return;
        const float fx = ((float)x0 * step + center - (float)(x + o->dx)) / (float)w;
        const float dx = step / (float)w;
        for (int sy = y0; sy < y1; sy++) {
            const float fy = ((float)sy * step + center - (float)y) / (float)h;
            const float l = c[0] + (c[2] - c[0]) * fy, r = c[1] + (c[3] - c[1]) * fy;
            Row row = { l + (r - l) * fx, (r - l) * dx, 0, 0, 0, 0 };
            if (tex) {
                row.u = (float)tex->u[0] + (float)(tex->u[1] - tex->u[0]) * fx;
                row.du = (float)(tex->u[1] - tex->u[0]) * dx;
                row.v = (float)tex->v[0] + (float)(tex->v[1] - tex->v[0]) * fy;
            }
            row_draw(o->plane, sy, x0, x1, row, tex ? &texels : NULL, t->semi);
        }
    }
}

static void run_line(const PsxRemixTarget *t, int x0, int y0, int x1, int y1) {
    Depth *d = s_d;
    if (d->prim.vertices != 2) return;   /* a polyline is not described */
    if (!touch(t, x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, x0 > x1 ? x0 : x1, y0 > y1 ? y0 : y1,
               !t->semi)) return;
    const int dx = abs(x1 - x0), dy = abs(y1 - y0), steps = dx > dy ? dx : dy;
    const float a = near_of((float)d->prim.z[0]), b = near_of((float)d->prim.z[1]);
    View view;
    if (!view_of(t, &view)) return;
    for (int i = 0; i <= steps; i++) {
        const float f = steps ? (float)i / (float)steps : 0;
        const int px = (x0 + view.dx + (int)lroundf((float)(x1 - x0) * f)) * SCALE;
        const int py = (y0 + (int)lroundf((float)(y1 - y0) * f)) * SCALE;
        if (px < view.x0 || px >= view.x1 || py < view.y0 || py >= view.y1) continue;
        const Row row = { a + (b - a) * f, 0, 0, 0, 0, 0 };
        for (int s = 0; s < SCALE; s++)
            row_draw(view.plane, py + s, px, px + SCALE, row, NULL, t->semi);
    }
}

/* ---- replaced pictures --------------------------------------------------- */

static void plane_clear(Plane *p, int x, int y, int w, int h) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    x *= SCALE; y *= SCALE; w *= SCALE; h *= SCALE;
    if (x + w > p->w) w = p->w - x;
    if (y + h > p->h) h = p->h - y;
    if (w <= 0) return;
    for (int row = y; row < y + h; row++) {
        const size_t at = (size_t)row * p->w + x;
        memset(p->near_z + at, 0, (size_t)w * sizeof(float));
        memset(p->solid + at, 0, (size_t)w * sizeof(uint32_t));
        memset(p->blend + at, 0, (size_t)w * sizeof(uint32_t));
    }
}

static void run_clear(int x, int y, int w, int h, const uint16_t *words, uint16_t color) {
    Depth *d = s_d;
    x &= VRAM_W - 1;
    y &= VRAM_H - 1;
    if (w <= 0 || h <= 0 || w > VRAM_W || h > VRAM_H) return;
    /* The parts that wrapped around an edge, as up to four plain rects. */
    const int w0 = x + w > VRAM_W ? VRAM_W - x : w, h0 = y + h > VRAM_H ? VRAM_H - y : h;
    for (int row = 0; row < h; row++) {
        const int at = (y + row) & (VRAM_H - 1);
        uint16_t *to = d->words[at];
        if (words) {
            memcpy(to + x, words + (size_t)row * w, (size_t)w0 * 2);
            memcpy(to, words + (size_t)row * w + w0, (size_t)(w - w0) * 2);
        } else {
            for (int i = 0; i < w0; i++) to[x + i] = color;
            for (int i = 0; i < w - w0; i++) to[i] = color;
        }
        memset(d->drawn[at] + x, 0, (size_t)w0);
        memset(d->drawn[at], 0, (size_t)(w - w0));
    }
    words_changed(w > w0 ? 0 : x, h > h0 ? 0 : y, w > w0 ? VRAM_W : w, h > h0 ? VRAM_H : h);
    plane_clear(&d->vram, x, y, w0, h0);
    if (w > w0) plane_clear(&d->vram, 0, y, w - w0, h0);
    if (h > h0) plane_clear(&d->vram, x, 0, w0, h - h0);
    if (w > w0 && h > h0) plane_clear(&d->vram, 0, 0, w - w0, h - h0);
    for (int ty = (y + TILE - 1) / TILE; (ty + 1) * TILE <= y + h0; ty++)
        for (int tx = (x + TILE - 1) / TILE; (tx + 1) * TILE <= x + w0; tx++)
            d->gte_seq[ty][tx] = d->drawn_tile[ty][tx] = 0;
    /* The buffer being drawn starts again. */
    const int *a = d->last_area;
    if (x <= a[0] && y <= a[1] && x + w > a[2] && y + h > a[3]) d->prev_z = 0;
}

static void run_wide_clear(int base, int y, int h, int x0, int x1) {
    Plane *p = wide_plane(base, s_d->wide_w, 0);
    if (p) plane_clear(p, x1 > x0 ? x0 : 0, y, x1 > x0 ? x1 - x0 : p->w / SCALE, h);
}

static void run_copy(int sx, int sy, int dx, int dy, int w, int h) {
    Plane *p = &s_d->vram;
    sx &= VRAM_W - 1; dx &= VRAM_W - 1;
    sy &= VRAM_H - 1; dy &= VRAM_H - 1;
    if (sx + w > VRAM_W || dx + w > VRAM_W || sy + h > VRAM_H || dy + h > VRAM_H) {
        run_clear(dx, dy, w, h, NULL, 0);
        return;
    }
    const size_t n = (size_t)w * SCALE;
    for (int i = 0; i < h * SCALE; i++) {
        const int row = dy > sy ? h * SCALE - 1 - i : i;
        const size_t from = (size_t)(sy * SCALE + row) * p->w + sx * SCALE;
        const size_t to = (size_t)(dy * SCALE + row) * p->w + dx * SCALE;
        memmove(p->near_z + to, p->near_z + from, n * sizeof(float));
        memmove(p->solid + to, p->solid + from, n * sizeof(uint32_t));
        memmove(p->blend + to, p->blend + from, n * sizeof(uint32_t));
    }
    uint32_t seq = 0;
    for (int ty = sy / TILE; ty <= (sy + h - 1) / TILE; ty++)
        for (int tx = sx / TILE; tx <= (sx + w - 1) / TILE; tx++)
            if (s_d->gte_seq[ty][tx] > seq) seq = s_d->gte_seq[ty][tx];
    for (int ty = dy / TILE; ty <= (dy + h - 1) / TILE; ty++)
        for (int tx = dx / TILE; tx <= (dx + w - 1) / TILE; tx++) {
            if (seq > s_d->gte_seq[ty][tx]) s_d->gte_seq[ty][tx] = seq;
            s_d->drawn_tile[ty][tx] = 1;
        }
    for (int i = 0; i < h; i++) {
        const int row = dy > sy ? h - 1 - i : i;
        memmove(&s_d->words[dy + row][dx], &s_d->words[sy + row][sx], (size_t)w * 2);
        memmove(&s_d->drawn[dy + row][dx], &s_d->drawn[sy + row][sx], (size_t)w);
    }
    if (w > 0 && h > 0) words_changed(dx, dy, w, h);
}

/* ---- the picture --------------------------------------------------------- */

static float depth_of(float near_z) {
    /* 0 at the GTE projection plane, where one unit is one pixel, 1 at
     * infinity: the depth a perspective Z buffer holds. */
    return near_z >= 1.0f ? 0.0f : 1.0f - near_z;
}

/* What a draw without a GTE origin was, now that its list is complete. */
static void resolve(Record *r, uint32_t scene) {
    const List *l = list_get(r->list);
    r->resolved = s_d->picture_id;
    r->kind = KIND_WORLD;
    r->depth = 1.0f;
    /* The HUD comes after all of the scene, outside the ordering table that
     * holds it or in the nearest entry. That is the last one before the empty
     * end marker, or the last one in use, but then a polygon may still be a
     * sprite close to the camera unless the title config names those. */
    if (r->seq > scene && !(r->tagged && r->polygon) &&
        (!l || !l->n || (l->end_rank >= 0 && r->rank + 1 >= l->end_rank) ||
         (l->end_rank >= 0 && r->rank == l->last_rank && (!r->polygon || l->tagged)))) {
        r->kind = KIND_HUD;
        return;
    }
    if (r->prev_z == 0) return;    /* before all of the scene: the backdrop */
    float z = r->prev_z;
    if (l && l->n >= 8 && r->rank != PSX_REMIX_NO_RANK) {
        /* Its place in the ordering table, on the scale the GTE draws of the
         * same table give (SZ is linear in the entry). */
        const double n = l->n;
        const double vr = n * l->rr - l->r * l->r, vz = n * l->zz - l->z * l->z;
        const double c = n * l->rz - l->r * l->z;
        if (vr > 0 && vz > 0 && c < 0 && c * c >= 0.9 * vr * vz) {
            const double slope = c / vr;
            const double at = (l->z - slope * l->r) / n + slope * r->rank;
            z = at > 1 ? (float)at : 1.0f;
        }
    }
    r->depth = depth_of((r->h > 0 ? (float)r->h : 1.0f) / (z > 1 ? z : 1));
}

static const Record *record_get(uint32_t id, uint32_t scene) {
    Record *r = &s_d->records[id % RECORDS];
    if (!id || r->id != id) return NULL;
    if (r->resolved != s_d->picture_id) resolve(r, scene);
    return r;
}

static int run_picture(const PsxRemixSource *src, int width, int height,
                            float *depth, uint32_t *mask, int *has_mask) {
    Depth *d = s_d;
    *has_mask = 0;
    if (!d || !src || src->w <= 0 || src->h <= 0 || src->out_w <= 0 || src->out_h <= 0) return 0;
    const Plane *p = src->wide ? wide_plane(src->x, src->w, 0) : &d->vram;
    if (!p) return 0;
    int left = src->wide ? 0 : src->x * SCALE;
    if (!src->wide)   /* the native part of a wide surface drawn since */
        for (int i = 0; i < WIDE_PLANES; i++)
            if (d->wide[i].near_z && d->wide[i].base == src->x && d->wide[i].seq > p->seq) {
                p = &d->wide[i];
                left = (src->x + p->dx) * SCALE;
            }
    const int top = src->y * SCALE;
    const int w = src->w * SCALE, h = src->h * SCALE;
    if (w > ROW_MAX || left < 0 || top < 0 || left + w > p->w || top + h > p->h) return 0;

    /* The scene this picture shows, and whether it shows one at all. */
    uint32_t scene = 0;
    for (int ty = src->y / TILE; ty <= (src->y + src->h - 1) / TILE; ty++)
        for (int tx = src->x / TILE; tx <= (src->x + src->native_w - 1) / TILE && tx < TILES_X; tx++)
            if (d->gte_seq[ty][tx] > scene) scene = d->gte_seq[ty][tx];
    if (!scene) return 0;
    size_t shown = 0, looked = 0;
    for (int y = 0; y < h; y += 4) {
        const size_t at = (size_t)(top + y) * p->w + left;
        for (int x = 0; x < w; x += 4, looked++)
            shown += p->near_z[at + x] > 0 && !p->solid[at + x];
    }
    if (shown * 16 < looked) return 0;

    d->picture_id++;
    int last = -1;
    for (int y = 0; y < height; y++) {
        float *out = depth + (size_t)y * width;
        uint32_t *hud = mask + (size_t)y * width;
        int sy = (int)(((int64_t)(y - src->out_y) * 2 + 1) * h / (2 * (int64_t)src->out_h));
        if (sy < 0) sy = 0;
        if (sy >= h) sy = h - 1;
        if (sy == last) {
            memcpy(out, out - width, (size_t)width * sizeof(float));
            if (*has_mask) memcpy(hud, hud - width, (size_t)width * sizeof(uint32_t));
            continue;
        }
        last = sy;
        const size_t at = (size_t)(top + sy) * p->w + left;
        const float *near_z = p->near_z + at;
        const uint32_t *solid = p->solid + at, *blend = p->blend + at;
        uint32_t any = 0;
        for (int x = 0; x < w; x++) d->row_depth[x] = depth_of(near_z[x]);
        for (int x = 0; x < w; x++) {
            uint32_t protect = 0;
            if (solid[x] | blend[x]) {
                const Record *r = record_get(solid[x], scene);
                if (r && r->kind == KIND_HUD) protect = 0xFFFFFFFFu;
                else if (r) d->row_depth[x] = r->depth;
                r = record_get(blend[x], scene);
                if (r && r->kind == KIND_HUD) protect = 0xFFFFFFFFu;
            }
            d->row_mask[x] = protect;
            any |= protect;
        }
        if (any && !*has_mask) {       /* the first row with HUD: none above it */
            *has_mask = 1;
            memset(mask, 0, (size_t)y * width * sizeof(uint32_t));
        }
        /* Every output pixel whose centre lies in a sample takes that sample. */
        for (int x = 0, sx = 0; sx < w && x < width; sx++) {
            int64_t end = sx == w - 1 ? width
                : (2 * (int64_t)(sx + 1) * src->out_w + w - 1) / (2 * (int64_t)w) + src->out_x;
            if (end > width) end = width;
            const float value = d->row_depth[sx];
            const uint32_t protect = d->row_mask[sx];
            if (!*has_mask) { for (; x < end; x++) out[x] = value; continue; }
            for (; x < end; x++) { out[x] = value; hud[x] = protect; }
        }
    }
    return 1;
}

static void run_presented(const PsxRemixSource *src) {
    Depth *d = s_d;
    const int *a = d->last_area;
    /* A game may show one buffer several times while it draws the other. */
    if (src->x <= a[2] && src->x + src->native_w > a[0] && src->y <= a[3] && src->y + src->h > a[1])
        d->prev_z = 0;
}

/* ---- the calls, as the worker gets them ---------------------------------- */

enum { OP_PRIM, OP_VERTICES, OP_TRIANGLE, OP_RECT, OP_LINE, OP_CLEAR, OP_COPY, OP_WIDE_CLEAR,
       OP_PICTURE, OP_PRESENTED };
typedef struct Op {
    int code;
    int v[6];
    int flags;                     /* OP_TEX, OP_Z, OP_WORDS */
    union {
        PsxRemixPrim prim;
        struct {
            PsxRemixTarget target;
            PsxRemixTexture tex;
            float z[3];
        } draw;
        struct {
            PsxRemixSource source;
            float *depth;
            uint32_t *mask;
            PsxRemixPicture *result;
        } picture;
        uint16_t words[2];         /* an upload: as many as its rect holds */
    } u;
} Op;
enum { OP_TEX = 1, OP_Z = 2, OP_WORDS = 4 };
#define OP_BYTES(member) (offsetof(Op, u) + sizeof(((Op *)0)->u.member))

static void run(const void *data) {
    const Op *op = (const Op *)data;
    const int *v = op->v;
    const PsxRemixTexture *tex = op->flags & OP_TEX ? &op->u.draw.tex : NULL;
    switch (op->code) {
    case OP_PRIM: run_prim(&op->u.prim); break;
    case OP_VERTICES: run_vertices(v[0], v[1], v[2]); break;
    case OP_TRIANGLE:
        run_triangle(&op->u.draw.target, v, v + 3, tex, op->flags & OP_Z ? op->u.draw.z : NULL);
        break;
    case OP_RECT: run_rect(&op->u.draw.target, v[0], v[1], v[2], v[3], tex); break;
    case OP_LINE: run_line(&op->u.draw.target, v[0], v[1], v[2], v[3]); break;
    case OP_CLEAR:
        run_clear(v[0], v[1], v[2], v[3], op->flags & OP_WORDS ? op->u.words : NULL,
                  (uint16_t)v[4]);
        break;
    case OP_COPY: run_copy(v[0], v[1], v[2], v[3], v[4], v[5]); break;
    case OP_WIDE_CLEAR: run_wide_clear(v[0], v[1], v[2], v[3], v[4]); break;
    case OP_PICTURE:
        op->u.picture.result->scene =
            run_picture(&op->u.picture.source, v[0], v[1], op->u.picture.depth,
                        op->u.picture.mask, &op->u.picture.result->has_mask);
        break;
    case OP_PRESENTED: run_presented(&op->u.picture.source); break;
    default: break;
    }
}

/* Room for one call: in the ring, or here when there is no thread. */
static Op *op_begin(Op *local, int code, size_t bytes) {
    Op *op = (Op *)psx_remix_worker_begin(s_worker, bytes);
    if (!op) {
        psx_remix_worker_join(s_worker);   /* keep the order */
        op = local;
    }
    op->code = code;
    op->flags = 0;
    return op;
}
static void op_end(const Op *op, const Op *local) {
    if (op == local) run(op);
    else psx_remix_worker_commit(s_worker);
}
static void op_draw(Op *op, const PsxRemixTarget *t, const PsxRemixTexture *tex) {
    op->u.draw.target = *t;
    if (!tex) return;
    op->u.draw.tex = *tex;
    op->flags |= OP_TEX;
}

void psx_remix_depth_prim(const PsxRemixPrim *prim) {
    Op local, *op = op_begin(&local, OP_PRIM, OP_BYTES(prim));
    op->u.prim = *prim;
    op_end(op, &local);
    if (prim->flags & PSX_REMIX_PRIM_LIST_END) psx_remix_worker_wake(s_worker);
}

void psx_remix_depth_vertices(int a, int b, int c) {
    Op local, *op = op_begin(&local, OP_VERTICES, offsetof(Op, u));
    op->v[0] = a; op->v[1] = b; op->v[2] = c;
    op_end(op, &local);
}

void psx_remix_depth_triangle(const PsxRemixTarget *t, const int x[3], const int y[3],
                              const PsxRemixTexture *tex, const float *z) {
    Op local, *op = op_begin(&local, OP_TRIANGLE, OP_BYTES(draw));
    for (int i = 0; i < 3; i++) { op->v[i] = x[i]; op->v[3 + i] = y[i]; }
    op_draw(op, t, tex);
    if (z) { memcpy(op->u.draw.z, z, sizeof(op->u.draw.z)); op->flags |= OP_Z; }
    op_end(op, &local);
}

void psx_remix_depth_rect(const PsxRemixTarget *t, int x, int y, int w, int h,
                          const PsxRemixTexture *tex) {
    Op local, *op = op_begin(&local, OP_RECT, OP_BYTES(draw));
    op->v[0] = x; op->v[1] = y; op->v[2] = w; op->v[3] = h;
    op_draw(op, t, tex);
    op_end(op, &local);
}

void psx_remix_depth_line(const PsxRemixTarget *t, int x0, int y0, int x1, int y1) {
    Op local, *op = op_begin(&local, OP_LINE, OP_BYTES(draw));
    op->v[0] = x0; op->v[1] = y0; op->v[2] = x1; op->v[3] = y1;
    op_draw(op, t, NULL);
    op_end(op, &local);
}

void psx_remix_depth_clear(int x, int y, int w, int h, const uint16_t *words, uint16_t color) {
    if (w <= 0 || h <= 0 || w > VRAM_W || h > VRAM_H) return;
    const size_t bytes = words ? (size_t)w * (size_t)h * 2 : 0;
    Op local, *op = op_begin(&local, OP_CLEAR, offsetof(Op, u) + bytes);
    op->v[0] = x; op->v[1] = y; op->v[2] = w; op->v[3] = h; op->v[4] = color;
    if (op == &local) {            /* at once, from the caller's own words */
        run_clear(x, y, w, h, words, color);
        return;
    }
    if (words) { memcpy(op->u.words, words, bytes); op->flags = OP_WORDS; }
    op_end(op, &local);
}

void psx_remix_depth_copy(int sx, int sy, int dx, int dy, int w, int h) {
    Op local, *op = op_begin(&local, OP_COPY, offsetof(Op, u));
    op->v[0] = sx; op->v[1] = sy; op->v[2] = dx; op->v[3] = dy; op->v[4] = w; op->v[5] = h;
    op_end(op, &local);
}

void psx_remix_depth_wide_clear(int base, int y, int h, int x0, int x1) {
    Op local, *op = op_begin(&local, OP_WIDE_CLEAR, offsetof(Op, u));
    op->v[0] = base; op->v[1] = y; op->v[2] = h; op->v[3] = x0; op->v[4] = x1;
    op_end(op, &local);
}

void psx_remix_depth_picture_begin(const PsxRemixSource *src, int width, int height,
                                   float *depth, uint32_t *mask, PsxRemixPicture *result) {
    Op local, *op = op_begin(&local, OP_PICTURE, OP_BYTES(picture));
    op->v[0] = width; op->v[1] = height;
    op->u.picture.source = *src;
    op->u.picture.depth = depth;
    op->u.picture.mask = mask;
    op->u.picture.result = result;
    op_end(op, &local);
    result->asked = 1;
    result->mark = psx_remix_worker_mark(s_worker);
    psx_remix_worker_wake(s_worker);
}

int psx_remix_depth_picture_end(PsxRemixPicture *result, int *has_mask) {
    *has_mask = 0;
    if (!result->asked) return 0;
    result->asked = 0;
    psx_remix_worker_wait(s_worker, result->mark);
    *has_mask = result->has_mask;
    return result->scene;
}

int psx_remix_depth_picture(const PsxRemixSource *src, int width, int height,
                            float *depth, uint32_t *mask, int *has_mask) {
    *has_mask = 0;
    if (!s_d || !src) return 0;
    PsxRemixPicture result;
    psx_remix_depth_picture_begin(src, width, height, depth, mask, &result);
    return psx_remix_depth_picture_end(&result, has_mask);
}

void psx_remix_depth_presented(const PsxRemixSource *src) {
    Op local, *op = op_begin(&local, OP_PRESENTED, OP_BYTES(picture));
    op->u.picture.source = *src;
    op_end(op, &local);
}
