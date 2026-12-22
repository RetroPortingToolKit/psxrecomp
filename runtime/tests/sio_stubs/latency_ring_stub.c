/* Link stub for tests over the real sio.c. The stubs are one symbol group per
 * file in a static library, so a test that brings its own version keeps it. */
#include "latency_ring.h"

uint64_t latency_ring_now_us(void) { return 0; }
void latency_ring_first(LatencyStage stage, uint32_t value) { (void)stage; (void)value; }
