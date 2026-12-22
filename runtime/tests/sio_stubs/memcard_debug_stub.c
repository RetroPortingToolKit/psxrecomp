/* Link stub for tests over the real sio.c; see latency_ring_stub.c. */
#include "memcard.h"

int memcard_debug_info(int card, const char **path_out, uint8_t magic_out[2],
                       int *present_out, int *dirty_out) {
    (void)card; (void)path_out; (void)magic_out; (void)present_out; (void)dirty_out;
    return -1;
}
