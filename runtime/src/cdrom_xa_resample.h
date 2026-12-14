/*
 * XA-ADPCM output resampler: native 37800/18900 Hz to the 44100 Hz CD-audio
 * stream, by linear interpolation.
 *
 * XA audio is one continuous signal that only happens to arrive in sectors
 * (PSX-SPX "CDROM XA Audio ADPCM Compression"), so the resampler keeps its
 * state across sectors:
 *   - the last native frame of the previous sector, which the first outputs of
 *     the next sector interpolate from;
 *   - the fractional phase, which must not restart at 0 on every sector.
 * Restarting per sector made the last output of each sector repeat the
 * previous sample instead of moving toward the next sector, an error at the
 * sector rate (18.75 Hz at 2x speed) of up to ~1.6% of full scale.
 *
 * Header-only so the unit test (tests/test_cdrom_xa_resample.c) exercises the
 * same code as cdrom.c.
 */
#ifndef PSXRECOMP_CDROM_XA_RESAMPLE_H
#define PSXRECOMP_CDROM_XA_RESAMPLE_H

#include <stdint.h>

typedef struct XaResampler {
    int     valid;    /* prev[] holds the previous sector's last frame */
    int     phase;    /* fractional position, in 1/44100 of a native frame */
    int16_t prev[2];  /* previous sector's last native frame (L, R) */
} XaResampler;

static inline void xa_resampler_reset(XaResampler *rs) {
    rs->valid = 0;
    rs->phase = 0;
    rs->prev[0] = rs->prev[1] = 0;
}

/* Resample one sector of interleaved stereo frames. Output frame k sits at
 * position k*sample_rate/44100 of the stream [rs->prev, in[0..in_frames-1]],
 * so a steady stream yields exactly in_frames*44100/sample_rate frames per
 * sector (2352 at 37800 Hz, 9408 for 4032 frames at 18900 Hz). The first
 * sector after a reset has no previous frame and yields slightly fewer
 * (2351 / 9406): the frames needing the next sector come out with it.
 * Requires sample_rate < 44100. Returns the number of frames written. */
static inline int xa_resampler_run(XaResampler *rs, const int16_t *in,
                                   int in_frames, int sample_rate,
                                   int16_t *out, int max_frames) {
    if (!rs || !in || !out || in_frames <= 0 || sample_rate <= 0 ||
        sample_rate >= 44100 || max_frames <= 0)
        return 0;
    int out_frames = 0;
    int pos = rs->valid ? -1 : 0;   /* -1 = rs->prev */
    int phase = rs->valid ? rs->phase : 0;

    while (pos + 1 < in_frames && out_frames < max_frames) {
        for (int ch = 0; ch < 2; ch++) {
            int32_t cur = (pos < 0) ? rs->prev[ch] : in[pos * 2 + ch];
            int32_t next = in[(pos + 1) * 2 + ch];
            /* 64-bit product: |next - cur| reaches 65535 and phase 44099. */
            out[out_frames * 2 + ch] =
                (int16_t)(cur + ((int64_t)(next - cur) * phase) / 44100);
        }
        out_frames++;

        phase += sample_rate;
        while (phase >= 44100) {
            phase -= 44100;
            pos++;
        }
    }

    /* sample_rate < 44100, so pos advances by at most one frame per output and
     * the loop ends with pos == in_frames - 1 (unless max_frames cut it short):
     * the frame the next sector's first output interpolates from. */
    rs->prev[0] = in[(in_frames - 1) * 2 + 0];
    rs->prev[1] = in[(in_frames - 1) * 2 + 1];
    rs->phase = phase;
    rs->valid = 1;
    return out_frames;
}

#endif /* PSXRECOMP_CDROM_XA_RESAMPLE_H */
