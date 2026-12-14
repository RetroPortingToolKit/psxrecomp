#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "ws_shutter.h"

/* Native-wide 16:9 at 320 wide: 53 reveal columns per side, 426 total. */
static void check_bars(uint32_t open, int dst_w, int reveal, int total, int want_band,
                       int want_bar) {
    WsShutterBars b = ws_shutter_bars(open, dst_w, reveal, total);
    assert(b.band == want_band);
    assert(b.bar_l == want_bar && b.bar_r == want_bar);
}

int main(void) {
    /* 1704 px wide window slice: band = 1704 * 53 / 426 = 212.0 -> 212. */
    check_bars(65536, 1704, 53, 426, 212, 0);
    check_bars(0, 1704, 53, 426, 212, 212);
    check_bars(32768, 1704, 53, 426, 212, 106);
    check_bars(16384, 1704, 53, 426, 212, 159);   /* 3/4 closed */
    /* Open = 0 leaves exactly the centred native columns, scale unchanged. */
    {
        WsShutterBars b = ws_shutter_bars(0, 1704, 53, 426);
        assert(1704 - b.bar_l - b.bar_r == 1704 * 320 / 426);
    }
    /* Odd band width: 1000 * 53 / 426 = 124.4 -> 124; rounding stays symmetric. */
    check_bars(0, 1000, 53, 426, 124, 124);
    check_bars(65536, 1000, 53, 426, 124, 0);
    check_bars(32768, 1000, 53, 426, 124, 62);
    /* Odd band (125 px): half = 62.5 rounds up to 63; both sides equal. */
    check_bars(32768, 1006, 53, 426, 125, 63);
    check_bars(32768 + 1, 1006, 53, 426, 125, 62);   /* 62.4981 */
    check_bars(32768 - 1, 1006, 53, 426, 125, 63);   /* 62.50096 */
    check_bars(1, 1006, 53, 426, 125, 125);
    check_bars(65535, 1006, 53, 426, 125, 0);
    /* Over-range input is the fully open shutter. */
    check_bars(65537, 1704, 53, 426, 212, 0);
    check_bars(0xFFFFFFFFu, 1704, 53, 426, 212, 0);
    /* Monotonic: closing never shrinks a bar. */
    {
        int prev = -1;
        for (uint32_t o = 65536;; o -= 257) {
            WsShutterBars b = ws_shutter_bars(o, 1704, 53, 426);
            assert(b.bar_l >= prev && b.bar_l <= b.band);
            prev = b.bar_l;
            if (o < 257) break;
        }
        assert(ws_shutter_bars(0, 1704, 53, 426).bar_l >= prev);
    }
    /* 4:3 identity: no reveal -> no bars at any open value. */
    check_bars(0, 1280, 0, 320, 0, 0);
    check_bars(32768, 1280, 0, 320, 0, 0);
    check_bars(65536, 1280, 0, 320, 0, 0);
    /* Degenerate geometry never produces bars wider than the destination. */
    check_bars(0, 0, 53, 426, 0, 0);
    check_bars(0, 100, 53, 0, 0, 0);
    check_bars(0, 100, -5, 426, 0, 0);
    {
        WsShutterBars b = ws_shutter_bars(0, 3, 400, 426);   /* reveal > native */
        assert(b.bar_l * 2 < 3 && b.bar_l == b.bar_r);
        b = ws_shutter_bars(0, 10, 300, 320);
        assert(b.bar_l * 2 < 10);
    }
    /* Clamp helper. */
    assert(ws_shutter_clamp(0) == 0 && ws_shutter_clamp(65536) == 65536 &&
           ws_shutter_clamp(70000) == 65536);
    /* Fixed frame: for every window the 4:3 rect IS the closed-shutter rect of the
     * wide present, built from the same band function. */
    {
        static const int win[][2] = { {1920, 1080}, {3360, 2100}, {1600, 1200},
                                      {2560, 1080}, {1000, 1001}, {853, 480} };
        static const int asp[][2] = { {16, 9}, {21, 9} };
        for (unsigned a = 0; a < 2; a++) {
            /* 320 native columns widened to the aspect, as gpu.c derives it. */
            const int num = asp[a][0], den = asp[a][1];
            const int reveal = (int)((320 * (3 * (int64_t)num - 4 * den) + 4 * den) / (8 * den));
            const int total = 320 + 2 * reveal;
            for (unsigned i = 0; i < sizeof win / sizeof win[0]; i++) {
                const int ww = win[i][0], wh = win[i][1];
                const WsRect wide = ws_fit_rect(ww, wh, num, den);
                const WsRect fixed = ws_fixed_frame_rect(ww, wh, num, den, reveal, total);
                const WsShutterBars b = ws_shutter_bars(0, wide.w, reveal, total);
                assert(fixed.x == wide.x + b.bar_l);             /* same left edge */
                assert(fixed.x + fixed.w == wide.x + wide.w - b.bar_r);
                assert(fixed.y == wide.y && fixed.h == wide.h);  /* same scale: same height */
                assert(fixed.x >= 0 && fixed.x + fixed.w <= ww && fixed.w > 0);
                /* Within a pixel of a true 4:3 at the wide height. */
                assert(abs(fixed.w * 3 - fixed.h * 4) <= 4 * 3);
            }
        }
        /* 16:10 window (the reported 3360x2100): wide fits by width. */
        WsRect w = ws_fit_rect(3360, 2100, 16, 9);
        assert(w.x == 0 && w.w == 3360 && w.h == 1890 && w.y == 105);
        WsRect f = ws_fixed_frame_rect(3360, 2100, 16, 9, 53, 426);
        assert(f.h == 1890 && f.y == 105);       /* not the full 2100 of a plain pin */
        assert(ws_fit_rect(3360, 2100, 4, 3).h == 2100);
        /* 16:9 window: fixed frame equals the plain 4:3 pin up to rounding. */
        WsRect p = ws_fit_rect(1920, 1080, 4, 3);
        f = ws_fixed_frame_rect(1920, 1080, 16, 9, 53, 426);
        assert(f.h == p.h && abs(f.w - p.w) <= 5 && abs(f.x - p.x) <= 3);
        /* 4:3 window: the wide fit is the whole window; fixed frame is its middle. */
        w = ws_fit_rect(1600, 1200, 16, 9);
        assert(w.w == 1600 && w.h == 900 && w.y == 150);
        /* 21:9 window, 16:9 wide present: pillarboxed wide, fixed inside it. */
        w = ws_fit_rect(2520, 1080, 16, 9);
        assert(w.w == 1920 && w.x == 300);
        f = ws_fixed_frame_rect(2520, 1080, 16, 9, 53, 426);
        assert(f.h == 1080 && f.x > w.x && f.x + f.w < w.x + w.w);
        /* No reveal (4:3 aspect configured): the fixed rect is the fit itself. */
        f = ws_fixed_frame_rect(1920, 1080, 4, 3, 0, 320);
        assert(f.w == ws_fit_rect(1920, 1080, 4, 3).w);
    }
    puts("ws_shutter_test: ok");
    return 0;
}
