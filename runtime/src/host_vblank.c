/* host_vblank.c - see host_vblank.h. */
#include "host_vblank.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>

typedef HRESULT (WINAPI *DwmTimingFn)(HWND, DWM_TIMING_INFO *);
static INIT_ONCE s_dwm_once = INIT_ONCE_STATIC_INIT;
static DwmTimingFn s_dwm_timing;

static BOOL CALLBACK load_dwm_timing(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once; (void)parameter; (void)context;
    HMODULE module = LoadLibraryW(L"dwmapi.dll");
    if (module)
        s_dwm_timing = (DwmTimingFn)(void *)GetProcAddress(module, "DwmGetCompositionTimingInfo");
    return TRUE;
}

int psx_host_vblank(uint64_t *last_vblank_ns, uint64_t *period_ns) {
    if (!InitOnceExecuteOnce(&s_dwm_once, load_dwm_timing, NULL, NULL) || !s_dwm_timing)
        return 0;
    DWM_TIMING_INFO info = {0};
    info.cbSize = sizeof info;
    if (s_dwm_timing(NULL, &info) != S_OK) return 0;
    const uint64_t qpc_period = info.qpcRefreshPeriod;
    const uint64_t qpc_vblank = info.qpcVBlank;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    if (!qpc_period || !qpc_vblank || !f.QuadPart) return 0;
    if (last_vblank_ns) *last_vblank_ns = (uint64_t)((double)qpc_vblank * 1e9 / (double)f.QuadPart);
    if (period_ns) *period_ns = (uint64_t)((double)qpc_period * 1e9 / (double)f.QuadPart);
    return 1;
}
#else
int psx_host_vblank(uint64_t *last_vblank_ns, uint64_t *period_ns) {
    (void)last_vblank_ns; (void)period_ns;
    return 0;
}
#endif
