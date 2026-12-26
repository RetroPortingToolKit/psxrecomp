/* crc32_update against the bit-by-bit definition: every length up to 300 from
 * eight starting offsets, chained folds, and the published check value. Holds
 * for whichever implementation this host compiles (tables or instructions). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "crc32.h"

static uint32_t reference(uint32_t crc, const uint8_t *data, size_t len) {
    while (len--) {
        crc ^= *data++;
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

int main(void) {
    static uint8_t bytes[1 << 16];
    uint32_t seed = 1;
    for (size_t i = 0; i < sizeof bytes; i++)
        bytes[i] = (uint8_t)((seed = seed * 1103515245u + 12345u) >> 16);
    assert(crc32_compute((const uint8_t *)"123456789", 9) == 0xCBF43926u);
    for (size_t offset = 0; offset < 8; offset++)
        for (size_t len = 0; len <= 300; len++)
            assert(crc32_update(0xFFFFFFFFu, bytes + offset, len) ==
                   reference(0xFFFFFFFFu, bytes + offset, len));
    uint32_t whole = reference(0xFFFFFFFFu, bytes, sizeof bytes), chained = 0xFFFFFFFFu;
    for (size_t at = 0, step = 1; at < sizeof bytes; at += step, step = step * 3 % 509 + 1)
        chained = crc32_update(chained, bytes + at,
                               step < sizeof bytes - at ? step : sizeof bytes - at);
    assert(chained == whole);
    puts("crc32: ok");
    return 0;
}
