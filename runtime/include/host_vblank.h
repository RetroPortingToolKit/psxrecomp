/* host_vblank.h - the display's vblank grid from the window compositor.
 *
 * Windows: DwmGetCompositionTimingInfo (dwmapi.dll, loaded on first use):
 * the last vblank and the exact refresh period of the display the desktop
 * compositor drives, on the QueryPerformanceCounter clock converted to ns
 * exactly as rt_now_ns()/the present thread do. Other platforms: 0.
 * Thread-safe; cheap enough to call once per present. */
#ifndef PSX_HOST_VBLANK_H
#define PSX_HOST_VBLANK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* 1 and the last vblank time / refresh period (ns), or 0 when unknown. */
int psx_host_vblank(uint64_t *last_vblank_ns, uint64_t *period_ns);
#ifdef __cplusplus
}
#endif
#endif
