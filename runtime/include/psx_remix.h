/* SPDX-License-Identifier: MIT
 * Optional 3D visual remix plugin adapter for psxrecomp (recomp_remix_abi.h).
 * Zero runtime overhead when inactive (RECOMP_REMIX_LIB unset).
 */
#ifndef PSX_REMIX_H
#define PSX_REMIX_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void psx_remix_init(const char *game_id, const char *display_name);
void psx_remix_shutdown(void);
bool psx_remix_is_active(void);
void psx_remix_set_netplay_active(bool active);

void psx_remix_note_gp0(uint8_t opcode, const uint32_t *words, int word_count,
                        int32_t draw_off_x, int32_t draw_off_y,
                        uint32_t draw_left, uint32_t draw_top,
                        uint32_t draw_right, uint32_t draw_bottom,
                        uint32_t tpage_x, uint32_t tpage_y,
                        uint32_t tpage_colors, uint32_t semi_mode,
                        uint32_t src_addr);

/* Submits collected 3D scene metadata + depth for the active display band
 * (disp_x, disp_y) and invokes the remix plugin on base_argb (w x h ARGB8888).
 * Returns pointer to remixed pixels (out_w x out_h ARGB8888), or NULL on
 * passthrough/error. */
const uint32_t *psx_remix_present(const uint32_t *base_argb, int w, int h,
                                  int disp_x, int disp_y,
                                  int *out_w, int *out_h);

#ifdef __cplusplus
}
#endif

#endif /* PSX_REMIX_H */
