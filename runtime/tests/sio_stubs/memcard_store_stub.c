/* Link stub for tests over the real sio.c; see latency_ring_stub.c. */
#include "memcard.h"

void memcard_flush_deferred(int card) { memcard_flush(card); }
void memcard_store_stats(MemcardStoreStats *out) {
    const MemcardStoreStats none = {0};
    if (out) *out = none;
}
