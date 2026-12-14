#ifndef PSX_WS_SHUTTER_H
#define PSX_WS_SHUTTER_H

#include <stdint.h>

/* Host presentation geometry for the native-wide side shutters
 * (psx_mod_set_widescreen_shutter). Pure integer maths, no renderer state.
 *
 * A native-wide present maps total_src source columns onto dst_w host pixels
 * with reveal_src extra columns on each side of the guest's own picture. The
 * shutter blackens the outer part of each reveal band and never rescales the
 * image, so the scale stays that of the full-wide present and open = 0 leaves
 * exactly the centred native (4:3) columns visible. */

#define WS_SHUTTER_OPEN_FULL 65536u

typedef struct WsShutterBars {
    int band;    /* host px of one whole reveal band (open = 0 covers all of it) */
    int bar_l;   /* black host px from the left edge of the destination */
    int bar_r;   /* black host px from the right edge of the destination */
} WsShutterBars;

static inline uint32_t ws_shutter_clamp(uint32_t open_q16) {
    return open_q16 > WS_SHUTTER_OPEN_FULL ? WS_SHUTTER_OPEN_FULL : open_q16;
}

/* One reveal band in host pixels: floor(dst_w * reveal_src / total_src),
 * limited so the two bands never consume the whole destination. */
static inline int ws_shutter_band_px(int dst_w, int reveal_src, int total_src) {
    if (dst_w <= 0 || reveal_src <= 0 || total_src <= 0) return 0;
    int64_t band = ((int64_t)dst_w * reveal_src) / total_src;
    if (band * 2 >= dst_w) band = (dst_w - 1) / 2;
    return band < 0 ? 0 : (int)band;
}

/* Bars for one present. open = 65536 -> 0 px each side; open = 0 -> the whole
 * band each side; between, (65536 - open) / 65536 of the band, rounded to the
 * nearest host pixel (ties up). Both sides are always equal. */
static inline WsShutterBars ws_shutter_bars(uint32_t open_q16, int dst_w,
                                            int reveal_src, int total_src) {
    WsShutterBars b;
    const uint32_t closed = WS_SHUTTER_OPEN_FULL - ws_shutter_clamp(open_q16);
    b.band = ws_shutter_band_px(dst_w, reveal_src, total_src);
    b.bar_l = b.bar_r = (int)((((int64_t)closed * b.band) + 32768) >> 16);
    return b;
}


/* ---- Fixed frame: 4:3 presents at the wide present's scale ---------------
 * The 4:3 destination rect of a pinned present (menu, FMV, pillarbox) is
 * exactly the rect a wide present leaves visible at open = 0: the wide
 * destination rect minus one shutter band on each side. Both come from
 * ws_shutter_band_px(), so a closed shutter and a real 4:3 present match pixel
 * for pixel on any window aspect. */
typedef struct WsRect { int x, y, w, h; } WsRect;

/* Largest num:den rect centred in a ww x wh window (the renderers' letterbox). */
static inline WsRect ws_fit_rect(int ww, int wh, int num, int den) {
    WsRect r = { 0, 0, ww, wh };
    if (ww <= 0 || wh <= 0 || num <= 0 || den <= 0) return r;
    int dw = ww, dh = (int)(((int64_t)ww * den) / num);
    if (dh > wh) { dh = wh; dw = (int)(((int64_t)wh * num) / den); }
    r.x = (ww - dw) / 2; r.y = (wh - dh) / 2; r.w = dw; r.h = dh;
    return r;
}

/* What a wide present leaves visible when the shutter is fully closed. */
static inline WsRect ws_shutter_closed_rect(WsRect wide, int reveal_src, int total_src) {
    const int band = ws_shutter_band_px(wide.w, reveal_src, total_src);
    WsRect r = wide;
    r.x += band; r.w -= 2 * band;
    return r;
}

/* Destination rect of a 4:3 present under the fixed-frame option, for a window
 * ww x wh whose wide present has aspect num:den and reveal/total source columns. */
static inline WsRect ws_fixed_frame_rect(int ww, int wh, int num, int den,
                                         int reveal_src, int total_src) {
    return ws_shutter_closed_rect(ws_fit_rect(ww, wh, num, den), reveal_src, total_src);
}

#endif
