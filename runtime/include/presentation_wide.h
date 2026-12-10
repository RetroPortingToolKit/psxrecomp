#ifndef PSX_PRESENTATION_WIDE_H
#define PSX_PRESENTATION_WIDE_H

/* Immutable native-wide layout captured alongside a title's source geometry.
 * It contains presentation data only; no guest or renderer pointers. */
typedef struct PsxPresentationWideLayout {
    int active, native_x, native_width, width, offset;
    int view_shift, pad_left, pad_right;
    int phase_backdrop, textured_edges;
} PsxPresentationWideLayout;

typedef struct PsxPresentationWidePrimitive {
    int hud_delta;
    unsigned char cancel_view_shift, tagged, world, background;
} PsxPresentationWidePrimitive;

/* Flat screen filters cover the complete wide target, independently of the
 * world-view shift/padding. Native and source-geometry presenters share this
 * canonical-span test; ordinary smaller menu rectangles remain unchanged. */
static inline int psx_presentation_wide_flat_cover(
    double x, double width, int native_x, int native_width) {
    return native_width > 0 && width > 0.0 && x <= native_x &&
        x + width >= (double)native_x + native_width;
}

static inline int psx_presentation_wide_translation(int offset, int shift, int base) {
    return offset + shift - base;
}

static inline int psx_presentation_wide_hud_shift(int offset, int shift, int edge) {
    return edge * offset - shift;
}

/* This is the same draw-order phase used by the native GPU. Call before
 * classifying each GP0 command, including commands not emitted as triangles. */
static inline void psx_presentation_wide_phase_note(int *phase, unsigned op) {
    if (phase && op >= 0x30u && op <= 0x3Fu) *phase = 1;
}

static inline int psx_presentation_wide_backdrop(
    const PsxPresentationWideLayout *view,
    const PsxPresentationWidePrimitive *primitive, int phase, unsigned op) {
    if (!view || !view->active || !primitive) return 0;
    /* Native-wide leaves scene line segments attached to their polygons. */
    if (op >= 0x40u && op <= 0x5Fu) return 0;
    if (primitive->background) return 1;
    if (primitive->world) return 0;
    if (view->textured_edges && op >= 0x20u && op <= 0x3Fu && (op & 4u)) return 2;
    if (view->phase_backdrop && !phase) return 1;
    return !phase && primitive->tagged ? 1 : 0;
}

/* Packet coordinates remain unsquashed in native-wide mode. Only a backdrop
 * receives the native renderer's authored-plane scaling. World geometry is
 * translated into the reveal, and producer-owned HUD cancels its view shift. */
static inline double psx_presentation_wide_x(
    const PsxPresentationWideLayout *view,
    const PsxPresentationWidePrimitive *primitive, int backdrop, double x) {
    if (!view || !view->active || view->native_width <= 0) return x;
    if (backdrop) {
        const double scale = (double)view->width / view->native_width;
        const double center = view->native_x + view->native_width * 0.5;
        if (backdrop == 2) {
            const double left = view->native_x;
            const double right = left + view->native_width;
            if (x < left) x = left + (x - left) * scale;
            else if (x > right) x = right + (x - right) * scale;
        } else x = center + (x - center) * scale;
    }
    x += psx_presentation_wide_translation(view->offset, view->view_shift, view->native_x);
    if (primitive) {
        x += primitive->hud_delta;
        if (primitive->cancel_view_shift) x -= view->view_shift;
    }
    return x;
}

/* X reveal is the whole wide surface; Y stays inside the original draw band.
 * Level-edge padding is identical to wide_target_begin's native scissor. */
static inline void psx_presentation_wide_clip(
    const PsxPresentationWideLayout *view, int clip[4]) {
    if (!view || !view->active || !clip) return;
    clip[0] = view->pad_left;
    clip[2] = view->width - view->pad_right - 1;
}

/* A camera's origin may move between completed frames, but a resize, scene
 * mode change or different clipping extent must start a fresh pair. */
static inline int psx_presentation_wide_compatible(
    const PsxPresentationWideLayout *a, const PsxPresentationWideLayout *b) {
    if (!a || !b || a->active != b->active) return 0;
    if (!a->active) return 1;
    return a->native_width == b->native_width && a->width == b->width &&
        a->offset == b->offset && a->pad_left == b->pad_left &&
        a->pad_right == b->pad_right &&
        a->phase_backdrop == b->phase_backdrop &&
        a->textured_edges == b->textured_edges;
}

#endif
