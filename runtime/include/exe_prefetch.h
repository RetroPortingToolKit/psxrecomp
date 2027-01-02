#ifndef PSX_EXE_PREFETCH_H
#define PSX_EXE_PREFETCH_H
/* Ask the OS to read the program's own code and data in from disk, once, ahead
 * of use. A recompiled game is tens of MB of host code that the OS otherwise
 * loads one page at a time, when the game first runs each part: from a busy
 * hard disk every one of those waits is a stall in the middle of play.
 *
 * A hint only. Nothing is locked in memory, nothing waits for it, and a page
 * the OS drops again later is loaded again on use, as before. Covers the
 * program itself; overlay libraries loaded during play are not covered. */
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ExePrefetchState {
    EXE_PREFETCH_IDLE = 0,     /* not asked yet                              */
    EXE_PREFETCH_RUNNING,
    EXE_PREFETCH_DONE,         /* the OS accepted every range                */
    EXE_PREFETCH_REFUSED,      /* the OS refused one or more (error)         */
    EXE_PREFETCH_UNSUPPORTED   /* no such call here: pages load on first use */
} ExePrefetchState;

typedef struct ExePrefetchStats {
    ExePrefetchState state;
    uint32_t ranges;
    uint64_t bytes;            /* asked for                                  */
    uint64_t dur_us;           /* time in the OS call (reads may outlast it) */
    uint32_t error;            /* GetLastError / errno of the last refusal   */
} ExePrefetchStats;

/* Start the request on a background thread, once per process; returns at once.
 * The frontend calls it after the first game frame is presented, so the disk is
 * not taken from the start-up it follows. Also recorded as HSPAN_EXE_PREFETCH. */
void exe_prefetch_start(void);
void exe_prefetch_stats(ExePrefetchStats *out);
const char *exe_prefetch_state_name(ExePrefetchState state);

#ifdef __cplusplus
}
#endif
#endif
