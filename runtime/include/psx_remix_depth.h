/* psx_remix_depth.h -- the depth of the picture, for an enabled remix package.
 *
 * Built only when PSX_ENABLE_VISUAL_REMIX is set; see docs/VISUAL_REMIX.md.
 *
 * The PS1 has no Z buffer, but the vertices of a 3D polygon come out of the
 * GTE with their screen Z (SZ). The PGXP dataflow shadow already ties each
 * GP0 vertex word to that value. While a package is active the renderer
 * repeats every draw into a picture of depths kept in VRAM coordinates here,
 * in the order the picture itself is drawn, so double buffers, copies and
 * fills need no special case. Nothing here writes guest state, and with no
 * package active every hook is one null check.
 *
 * The work is done by one thread (psx_remix_worker.h) that lives from start()
 * to stop() or pause(). A call copies what it is given and returns; waiting
 * happens only in picture_end(). */
#ifndef PSX_REMIX_DEPTH_H
#define PSX_REMIX_DEPTH_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One GP0 drawing command as gpu.c saw it. */
enum {
    PSX_REMIX_PRIM_TAGGED = 1,   /* drawn by a sprite function the title config names */
    PSX_REMIX_PRIM_LIST_BEGIN = 2,
    PSX_REMIX_PRIM_LIST_END = 4
};
#define PSX_REMIX_NO_RANK 0xFFFF
typedef struct PsxRemixPrim {
    int32_t flags;
    int32_t rank;       /* empty ordering table entries passed so far, or NO_RANK */
    int32_t h;          /* GTE projection plane distance (H) */
    int32_t vertices;   /* 3 or 4 for a polygon, 2 for a line, 0 without vertices */
    int32_t z[4];       /* GTE SZ by vertex, 0 where the vertex has no GTE origin */
    int32_t corner[4];  /* the vertex at the top left, top right, bottom left and
                         * bottom right of an axis-aligned quad */
} PsxRemixPrim;

/* Renderer state a draw is made with. */
typedef struct PsxRemixTarget {
    int area[4];              /* drawing area, inclusive */
    int window[4];            /* texture window: mask x, y, offset x, y (8 texel units) */
    int semi;                 /* semi-transparency enabled */
    int wide_base;            /* framebuffer mirrored into a wide surface, or -1 */
    int wide_w;               /* its width */
    int wide_dx;              /* VRAM x to wide surface x */
} PsxRemixTarget;

typedef struct PsxRemixTexture {
    int u[4], v[4];           /* triangle vertices, or left, right / top, bottom */
    uint16_t clut_x, clut_y, page;
} PsxRemixTexture;

/* Where a presented picture came from. The full picture covers out_* of the
 * submitted one, top row first; a caller may have clipped it. */
typedef struct PsxRemixSource {
    int wide;                 /* the wide surface of framebuffer x, else VRAM */
    int x, y, w, h;
    int native_w;             /* its width in VRAM; smaller than w when wide */
    int out_x, out_y, out_w, out_h;
} PsxRemixSource;

/* Main thread, presentation stopped. start() returns 0 when out of memory. */
int  psx_remix_depth_start(void);
void psx_remix_depth_stop(void);
/* Stop following draws and end the thread; the buffers stay until stop().
 * On the thread that draws. */
void psx_remix_depth_pause(void);
/* End the thread only: from here on every call is done at once. */
void psx_remix_depth_unthread(void);
int  psx_remix_depth_on(void);

/* A sprite function the title config names built the packet at this RAM key;
 * whether one did so for this frame or the two before it. gpu.c only. */
void psx_remix_depth_tag(uint32_t key, uint32_t frame);
int  psx_remix_depth_tagged(uint32_t key, uint32_t frame);

/* The rest runs on the thread that draws, in drawing order. */
void psx_remix_depth_prim(const PsxRemixPrim *prim);
/* Which vertices of the current command the next triangle uses. */
void psx_remix_depth_vertices(int a, int b, int c);
/* A triangle; tex is NULL when untextured. z overrides the command's. */
void psx_remix_depth_triangle(const PsxRemixTarget *t, const int x[3], const int y[3],
                              const PsxRemixTexture *tex, const float *z);
void psx_remix_depth_rect(const PsxRemixTarget *t, int x, int y, int w, int h,
                          const PsxRemixTexture *tex);
void psx_remix_depth_line(const PsxRemixTarget *t, int x0, int y0, int x1, int y1);
/* The picture there was replaced: by the w * h words of an upload, or by a
 * fill with one colour when words is NULL. */
void psx_remix_depth_clear(int x, int y, int w, int h, const uint16_t *words, uint16_t color);
void psx_remix_depth_copy(int sx, int sy, int dx, int dy, int w, int h);
/* Columns [x0, x1) of a wide surface, all of them when x1 <= x0. */
void psx_remix_depth_wide_clear(int base, int y, int h, int x0, int x1);

/* Describe a presented picture: depth is 0 near to 1 far, a mask pixel is
 * nonzero under the HUD. Returns 0 when the picture shows no 3D scene, with
 * both left untouched. *has_mask says whether any HUD pixel was marked. */
int psx_remix_depth_picture(const PsxRemixSource *src, int width, int height,
                            float *depth, uint32_t *mask, int *has_mask);
/* The same in two steps, for other work in between: the buffers and the result
 * belong to the worker until picture_end(), which returns 0 when no picture was
 * begun. picture_end() may run on another thread, up to stop() or pause(). */
typedef struct PsxRemixPicture {
    int asked, scene, has_mask;
    uint64_t mark;                 /* the worker has reached this when it is done */
} PsxRemixPicture;
void psx_remix_depth_picture_begin(const PsxRemixSource *src, int width, int height,
                                   float *depth, uint32_t *mask, PsxRemixPicture *result);
int psx_remix_depth_picture_end(PsxRemixPicture *result, int *has_mask);
/* A picture was presented: whatever is drawn there next is a new frame. */
void psx_remix_depth_presented(const PsxRemixSource *src);

#ifdef __cplusplus
}
#endif

#ifdef PSX_ENABLE_VISUAL_REMIX
#define PSX_REMIX_DEPTH(...) do { if (psx_remix_depth_on()) { __VA_ARGS__; } } while (0)
#else
#define PSX_REMIX_DEPTH(...) ((void)0)
#endif
#endif
