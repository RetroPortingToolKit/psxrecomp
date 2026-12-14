/*
 * Validate the XA output resampler (cdrom_xa_resample.h): a stream cut into
 * sectors must resample exactly like the same stream resampled in one piece.
 *
 * Build/run: ctest -R cdrom_xa_resample_test
 */
#include "cdrom_xa_resample.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int failures;

#define CHECK(cond, ...) do {                                                  \
    if (!(cond)) {                                                             \
        fprintf(stderr, "FAIL: " __VA_ARGS__);                                 \
        fprintf(stderr, "\n");                                                 \
        failures++;                                                            \
    }                                                                          \
} while (0)

/* Reference: output frame k of the whole stream sits at native position
 * k*rate/44100, interpolated between the two native frames around it. Same
 * integer arithmetic as the resampler (C division truncates toward zero). */
static int16_t ideal(const int16_t *in, int frames, int rate, long k, int ch) {
    long long num = (long long)k * rate;
    long pos = (long)(num / 44100);
    int phase = (int)(num % 44100);
    int32_t cur = in[pos * 2 + ch];
    int32_t next = in[(pos + 1 < frames ? pos + 1 : pos) * 2 + ch];
    return (int16_t)(cur + ((int64_t)(next - cur) * phase) / 44100);
}

/* Deterministic test signal: full-scale square wave on the left channel (the
 * largest possible step between frames) and a pseudo-random walk on the right. */
static void fill(int16_t *in, int frames) {
    uint32_t seed = 12345u;
    int32_t walk = 0;
    for (int i = 0; i < frames; i++) {
        in[i * 2 + 0] = (i & 1) ? 32767 : -32768;
        seed = seed * 1103515245u + 12345u;
        walk += (int32_t)((seed >> 16) & 0x7FFF) - 0x3FFF;
        if (walk > 32767) walk = 32767;
        if (walk < -32768) walk = -32768;
        in[i * 2 + 1] = (int16_t)walk;
    }
}

/* Output frames available once `seen` native frames have arrived. */
static long total_out(long seen, int rate) {
    return (long)(((long long)(seen - 1) * 44100 + rate - 1) / rate);
}

static void run_stream(int rate, int frames_per_sector, int sectors) {
    const int total = frames_per_sector * sectors;
    const int per_sector_out = (int)((long long)frames_per_sector * 44100 / rate);
    int16_t *in = malloc((size_t)total * 2 * sizeof *in);
    int16_t *out = malloc((size_t)(per_sector_out + 2) * 2 * sizeof *out);
    if (!in || !out) { fprintf(stderr, "FAIL: out of memory\n"); exit(1); }
    fill(in, total);

    XaResampler rs;
    xa_resampler_reset(&rs);
    long k = 0;
    int mismatches = 0;
    for (int s = 0; s < sectors; s++) {
        int n = xa_resampler_run(&rs, in + (size_t)s * frames_per_sector * 2,
                                 frames_per_sector, rate, out, per_sector_out + 2);
        /* Outputs exist for every k with k*rate/44100 < frames_seen - 1 (each
         * needs the frame after it). Steady sectors give per_sector_out; the
         * first one after a reset gives a little less. */
        long expect = total_out((long)(s + 1) * frames_per_sector, rate) -
                      (s ? total_out((long)s * frames_per_sector, rate) : 0);
        CHECK(n == expect, "%d Hz sector %d: %d frames out, expected %ld",
              rate, s, n, expect);
        for (int j = 0; j < n; j++, k++) {
            for (int ch = 0; ch < 2; ch++) {
                if (out[j * 2 + ch] != ideal(in, total, rate, k, ch))
                    mismatches++;
            }
        }
    }
    CHECK(total_out((long)2 * frames_per_sector, rate) -
          total_out(frames_per_sector, rate) == per_sector_out,
          "%d Hz: steady sectors do not yield %d frames", rate, per_sector_out);
    CHECK(mismatches == 0, "%d Hz: %d samples differ from the continuous stream",
          rate, mismatches);

    /* After a reset the next sector starts fresh: same as sector 0. */
    xa_resampler_reset(&rs);
    int n = xa_resampler_run(&rs, in, frames_per_sector, rate, out,
                             per_sector_out + 2);
    CHECK(n == total_out(frames_per_sector, rate),
          "%d Hz: reset did not restart the stream", rate);
    CHECK(out[0] == in[0] && out[1] == in[1],
          "%d Hz: first frame after reset is not the first input frame", rate);

    free(in);
    free(out);
}

int main(void) {
    run_stream(37800, 2016, 64);   /* stereo, 18 groups x 4 x 28 frames */
    run_stream(18900, 4032, 32);   /* mono-sized sector at the low rate */

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("cdrom_xa_resample_test: OK\n");
    return 0;
}
