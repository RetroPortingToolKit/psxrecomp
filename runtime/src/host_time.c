/* Feature macros before any system headers (strict C11 / -std=c11). */
#if !defined(_WIN32)
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#if !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif
#endif

#include "host_time.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

static LARGE_INTEGER s_qpc_freq;
static INIT_ONCE s_time_once = INIT_ONCE_STATIC_INIT;
static DWORD s_sleep_timer_slot = FLS_OUT_OF_INDEXES;

static void CALLBACK sleep_timer_close(void *timer)
{
    if (timer) CloseHandle((HANDLE)timer);
}

static BOOL CALLBACK time_initialize(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    (void)once; (void)parameter; (void)context;
    if (!QueryPerformanceFrequency(&s_qpc_freq)) s_qpc_freq.QuadPart = 0;
    /* An auto-reset timer has one pending deadline and wakes one waiter.
     * Sharing it lets a render/present worker cancel the guest pacer's wait.
     * FLS also releases the handle when its thread/guest fiber is destroyed. */
    s_sleep_timer_slot = FlsAlloc(sleep_timer_close);
    return TRUE;
}

static HANDLE sleep_timer_get(void)
{
    HANDLE timer;
    if (!InitOnceExecuteOnce(&s_time_once, time_initialize, NULL, NULL) ||
        s_sleep_timer_slot == FLS_OUT_OF_INDEXES)
        return NULL;
    timer = (HANDLE)FlsGetValue(s_sleep_timer_slot);
    if (timer) return timer;
    timer =
        CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                               TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    if (timer && !FlsSetValue(s_sleep_timer_slot, timer)) {
        CloseHandle(timer);
        return NULL;
    }
    return timer;
}

uint64_t psx_host_mono_ms(void)
{
    LARGE_INTEGER counter;

    InitOnceExecuteOnce(&s_time_once, time_initialize, NULL, NULL);
    if (s_qpc_freq.QuadPart == 0)
        return (uint64_t)GetTickCount64();
    if (!QueryPerformanceCounter(&counter))
        return (uint64_t)GetTickCount64();
    return (uint64_t)((counter.QuadPart * 1000ULL) / (uint64_t)s_qpc_freq.QuadPart);
}

void psx_host_sleep_micros(unsigned usec)
{
    LARGE_INTEGER due;
    LONGLONG hundred_ns;
    HANDLE timer;

    if (usec == 0u)
        return;

    timer = sleep_timer_get();
    if (timer) {
        hundred_ns = -((LONGLONG)usec * 10LL);
        if (hundred_ns >= 0)
            hundred_ns = -1LL;
        due.QuadPart = hundred_ns;
        /* Bounded: a missed signal costs at most the sleep plus 2 ms, never
         * an indefinitely parked thread. */
        if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
            (void)WaitForSingleObject(timer, (DWORD)(usec / 1000u) + 2u);
            return;
        }
    }
    if (usec < 1000u) {
        Sleep(1u);
        return;
    }
    Sleep((DWORD)(usec / 1000u));
}

/* PSX_X_VK_UNLOCKED_THREAD: the desktop compositor's vblank phase and refresh
 * period in QPC ticks (DwmGetCompositionTimingInfo, loaded at run time so no
 * import is added). Returns 1 when both are valid. */
#include <dwmapi.h>
typedef HRESULT (WINAPI *PsxDwmTimingFn)(HWND, DWM_TIMING_INFO *);
int psx_host_vblank_info(uint64_t *qpc_vblank, uint64_t *qpc_period)
{
    static PsxDwmTimingFn fn;
    static int loaded;
    DWM_TIMING_INFO info;
    if (!loaded) {
        HMODULE dwm = LoadLibraryA("dwmapi.dll");
        loaded = 1;
        if (dwm) fn = (PsxDwmTimingFn)(void (*)(void))GetProcAddress(dwm, "DwmGetCompositionTimingInfo");
    }
    if (!fn) return 0;
    ZeroMemory(&info, sizeof info);
    info.cbSize = sizeof info;
    if (FAILED(fn(NULL, &info)) || !info.qpcRefreshPeriod || !info.qpcVBlank) return 0;
    if (qpc_vblank) *qpc_vblank = (uint64_t)info.qpcVBlank;
    if (qpc_period) *qpc_period = (uint64_t)info.qpcRefreshPeriod;
    return 1;
}

#else /* !_WIN32 */

#include <errno.h>
#include <time.h>
#include <unistd.h>

uint64_t psx_host_mono_ms(void)
{
#if defined(CLOCK_MONOTONIC)
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000ull +
               (uint64_t)ts.tv_nsec / 1000000ull;
#endif
    return (uint64_t)time(NULL) * 1000ull;
}

void psx_host_sleep_micros(unsigned usec)
{
    struct timespec req;
    struct timespec rem;

    if (usec == 0u)
        return;
    req.tv_sec = (time_t)(usec / 1000000u);
    req.tv_nsec = (long)(usec % 1000000u) * 1000L;
    while (nanosleep(&req, &rem) != 0) {
        if (errno != EINTR)
            break;
        req = rem;
    }
}

#endif /* _WIN32 */

void psx_host_sleep_ms(unsigned ms)
{
    if (ms == 0u)
        return;
    if (ms > 1000000u)
        ms = 1000000u;
    psx_host_sleep_micros(ms * 1000u);
}

#if !defined(_WIN32)
int psx_host_vblank_info(uint64_t *qpc_vblank, uint64_t *qpc_period)
{
    (void)qpc_vblank; (void)qpc_period;
    return 0;
}
#endif
