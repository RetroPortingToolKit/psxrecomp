#ifndef PSX_INTEGER_FIT_H
#define PSX_INTEGER_FIT_H

/* [video] integer_scaling: the picture rectangle in whole steps of the guest
 * frame, so every guest pixel covers the same number of screen pixels. Shared
 * by the OpenGL, Vulkan and software presents and the GunCon pointer. Pure
 * integer maths, no renderer state.
 *
 * One step is 240 lines high and 240 * num / den columns wide (320 at 4:3,
 * where guest pixels are square). A display that shows 224, 256... lines has
 * its own line count as the step, because the present fills the rectangle
 * with the displayed lines; a movie band shorter than 192 lines sits inside a
 * 240-line picture. High-resolution modes (640 wide, 448/480 lines) count
 * half: their pixels are even when the step count is. The width takes the
 * source's own columns when they are the aspect's to within 1/32 (a wide
 * frame of 428 for 426.7); a 256, 368 or 512 wide mode fills the same width as
 * a 320 one, as on a TV, so its columns are only even when the maths allows. */
static inline int psx_integer_fit(int ww, int wh, int num, int den,
                                  int src_w, int src_h,
                                  int *x, int *y, int *w, int *h) {
    if (ww <= 0 || wh <= 0 || num <= 0 || den <= 0) return 0;
    int lines = src_h > 288 ? src_h / 2 : src_h;
    if (lines < 192 || lines > 288) lines = 240;
    int cols = (240 * num + den / 2) / den;
    const int own = src_w > cols + cols / 2 ? src_w / 2 : src_w;
    const int off = own > cols ? own - cols : cols - own;
    if (own > 0 && off * 32 <= cols) cols = own;
    if (cols < 1) return 0;
    int k = wh / lines;
    if (ww / cols < k) k = ww / cols;
    if (k < 1) return 0;   /* smaller than one step: the caller's normal fit */
    *w = k * cols;
    *h = k * lines;
    *x = (ww - *w) / 2;
    *y = (wh - *h) / 2;
    return 1;
}

#endif /* PSX_INTEGER_FIT_H */
