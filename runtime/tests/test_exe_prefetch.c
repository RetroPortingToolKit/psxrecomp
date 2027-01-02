/* test_exe_prefetch.c - the program's own pages are asked for once, and the
 * outcome is always known (exe_prefetch.h). */
#include "exe_prefetch.h"
#include "host_span_ring.h"

#include <stdio.h>

int main(void) {
    ExePrefetchStats st;
    exe_prefetch_stats(&st);
    if (st.state != EXE_PREFETCH_IDLE) { puts("FAIL: not idle at start"); return 1; }

    exe_prefetch_start();
    exe_prefetch_start();   /* once per process */
    const uint64_t t0 = host_clock_us();
    do exe_prefetch_stats(&st);
    while (st.state == EXE_PREFETCH_RUNNING && host_clock_us() - t0 < 30000000u);

    printf("exe_prefetch: %s, %u ranges, %llu bytes, %llu us, error %u\n",
           exe_prefetch_state_name(st.state), st.ranges,
           (unsigned long long)st.bytes, (unsigned long long)st.dur_us, st.error);
    if (st.state == EXE_PREFETCH_UNSUPPORTED) return 0;
    if (st.state != EXE_PREFETCH_DONE) { puts("FAIL: not done"); return 1; }
    if (!st.ranges || st.bytes < 4096u) { puts("FAIL: nothing asked for"); return 1; }

    unsigned spans = 0;
    for (uint64_t i = 0; i < host_span_total(); i++) {
        HostSpan span;
        if (host_span_get(i, &span) && span.kind == HSPAN_EXE_PREFETCH) spans++;
    }
    if (spans > 1u) { puts("FAIL: asked more than once"); return 1; }
    puts("ok");
    return 0;
}
