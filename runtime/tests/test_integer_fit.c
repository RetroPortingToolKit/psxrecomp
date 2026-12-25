/* integer_fit.h: the picture in whole steps of the guest frame. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "integer_fit.h"
#include <assert.h>
#include <stdio.h>

static int x, y, w, h;
static int fit(int ww, int wh, int num, int den, int sw, int sh) {
    return psx_integer_fit(ww, wh, num, den, sw, sh, &x, &y, &w, &h);
}
static int is(int ex, int ey, int ew, int eh) {
    if (x == ex && y == ey && w == ew && h == eh) return 1;
    fprintf(stderr, "got %d,%d %dx%d\n", x, y, w, h);
    return 0;
}

int main(void) {
    assert(fit(1920, 1080, 4, 3, 320, 240) && is(320, 60, 1280, 960));
    assert(fit(2560, 1440, 4, 3, 320, 240) && is(320, 0, 1920, 1440));
    assert(fit(1000, 1000, 4, 3, 320, 240) && is(20, 140, 960, 720));
    /* The shown lines are the step: 224-line games and PAL's 256 lines. */
    assert(fit(1920, 1080, 4, 3, 320, 224) && is(320, 92, 1280, 896));
    assert(fit(1920, 1080, 4, 3, 320, 256) && is(320, 28, 1280, 1024));
    /* High-resolution modes keep the size; a movie band sits in 240 lines. */
    assert(fit(1920, 1080, 4, 3, 640, 480) && is(320, 60, 1280, 960));
    assert(fit(1920, 1080, 4, 3, 640, 448) && is(320, 92, 1280, 896));
    assert(fit(1920, 1080, 4, 3, 320, 128) && is(320, 60, 1280, 960));
    /* Other widths fill the 320 columns' width, as on a TV. */
    assert(fit(1920, 1080, 4, 3, 256, 240) && is(320, 60, 1280, 960));
    assert(fit(1920, 1080, 4, 3, 368, 240) && is(320, 60, 1280, 960));
    /* A wide frame uses its own columns. */
    assert(fit(1920, 1080, 16, 9, 428, 240) && is(104, 60, 1712, 960));
    assert(fit(1920, 1080, 16, 9, 0, 0) && is(106, 60, 1708, 960));
    assert(fit(3440, 1440, 21, 9, 560, 240) && is(40, 0, 3360, 1440));
    /* Smaller than one step, or no window: the caller's normal fit. */
    assert(!fit(319, 480, 4, 3, 320, 240) && !fit(640, 239, 4, 3, 320, 240));
    assert(!fit(0, 0, 4, 3, 320, 240));
    /* Always inside the window and always whole steps. */
    for (int ww = 320; ww < 4000; ww += 37)
        for (int wh = 240; wh < 2200; wh += 29) {
            assert(fit(ww, wh, 4, 3, 320, 240));
            assert(x >= 0 && y >= 0 && x + w <= ww && y + h <= wh);
            assert(w % 320 == 0 && h % 240 == 0 && w / 320 == h / 240);
            assert(w + 320 > ww || h + 240 > wh);
        }
    puts("integer_fit: ok");
    return 0;
}
