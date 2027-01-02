# HD FMV guest timeline contract

The optional `fmv_hd/` decoder replaces a 24-bit scanout only when the scanout
signature identifies a pack source frame. The presenter receives an immutable
`FmvHdTimeline` captured with that native scanout on the guest thread: guest
cycle, guest frame, execution epoch, CD stream generation and start LBA,
delivered sector LBA, and MDEC decode ordinal. FMVHD003 packs bind a movie to
an inclusive SetLoc range and provide one starting sector LBA per source
frame. The current delivered sector interval selects that source frame before
its signature is checked. This disambiguates identical source images across
movies and within one movie. An unmatched scanout or failed decode uses the
native frame. FMVHD002 packs lack stream/frame identity and are rejected by
default; `PSX_FMV_HD_LEGACY=1` enables the old signature-only behavior.

Within one recognized source frame, interpolated HD subframes advance from
guest cycles at 33,868,800 cycles/second. Repeated presents while the guest is
paused keep the same subframe. A new recognized source frame starts at
subframe zero. Savestate and rollback loads increment the execution epoch;
backward guest cycles or frame numbers and a new CD SetLoc/seek generation also
reset recognition. A new MDEC decode ordinal resets subframe phase even if the
source image is identical. A non-movie
scanout ends recognition, including a skip or movie end. Restart/context
recreation releases the decoder and all tracking.

The synthetic native test covers malformed packs, decode/worker failures,
restart, paused host time, guest-cycle advancement, a load epoch, duplicate
source images distinguished by sector LBA, seek generation, movie exit,
state-load and rollback epochs, and unmatched scanout fallback. Full runtime
builds and the focused test passed
on Windows and macOS with FMVHD003.

A short R4 local-disc replay used a local 80-frame synthetic FMVHD003 pack,
with no retail assets included here. It selected HD replacements at SetLoc
192822 and delivered LBAs 194127–194324 with zero dispatch misses. The first
replacement was at guest frame 1475, cycle 832608000, delivered LBA 194129,
and MDEC ordinal 260. CD audio input and host audio output counters were
active. A 0.5-second host pause held guest cycle, replacement count, and audio
counters; save/load incremented execution epoch from 1 to 2 and playback
resumed. These counters show active audio and a frozen pause timeline, but do
not measure exact audio/video lip-sync. During one unpaused movie interval,
guest time advanced 366.67 ms; SPU output advanced 16,170 samples at 44.1 kHz
(366.67 ms), CD input 16,464 samples (373.33 ms), and host output 15,876
samples (360.00 ms). This bounds counter-level cadence within 6.67 ms; it
does not compare sound content to image content.

In a second short replay, TCP Start skipped the movie. By guest frame 1494,
HD source tracking reset to -1, and the HD frame and lookup counts stopped
at 17 and 530 through frame 1514. CD input stopped while already queued host
audio drained; dispatch misses were zero. This exposed and fixed a 15-bit
present-path reset omission. R4's intro has no movie seek control; local
Rewind was off in this test configuration, and netplay rollback was inactive.

The title replay covers pause, skip, and state load. The focused test covers
seek generation and the rollback epoch transition. Exact content-level A/V
alignment remains unmeasured because the local replacement images are
synthetic. R4's current public candidate has no `fmv_hd/` pack and does not
pin this optional feature. A pack author must
record the source-frame sector table from the title's own stream, including
any prefetch behavior; if the table is wrong, the native scanout is the safe
fallback.

## Movies sampled as RGB555 textures

The OpenGL renderer can substitute an unsigned 15-bit MDEC frame used as a
direct-colour texture. The game still decodes, uploads and draws its own
primitives. Their screen positions, clipping, ordering, native mask and STP
semantics are preserved. Neither VRAM nor the audio path is rewritten.
Each match selects HD image `source_index * sub`. Repeated draws of the same
texture never advance playback.

The movie index, CD prefetch and unrelated decodes leave the renderer
alone. Without an ordinary texture pack, only a matching MDEC command
enables the existing native software VRAM mirror. Its 5-bit arithmetic
can round differently from OpenGL. Switching at startup would change
background textures even when no movie ever plays. The observer is installed
only on OpenGL. A matched decode drains earlier render commands before
recording its first eligible upload. This keeps a queued upload of the
previous frame from counting towards a repeated pose.

A seek or a full reset retires the movie on the first idle vblank,
even with an ordinary texture pack active. In a movie-only session
this returns control to GL. To prevent HD pixels from reaching guest reads without
quantizing the whole display, it restores only the conservative bounds of
movie draws and their VRAM copies. The renderer tracks eight rectangles,
merging on overflow and dropping completely overwritten regions. The raw
mirror is repacked before the next sample or readback. A transition into
24-bit display retains the normal full restage. Ordinary texture sessions
keep their existing authority and addressing rules.

Use the existing FMVHD003 directory, index, inclusive stream start range and
per-frame sector table. Set `src_w` and `src_h` to the visible rectangle within
the macroblock grid and `disp_w` and `disp_h` to the native display dimensions.
The source must fit on a single 256 by 256 texture page and be smaller than
the display on at least one axis. Screen offsets play no role in texture
recognition. Each signature cell covers integer pixel bounds computed by
flooring its two grid edges. Average the per-pixel luminance
`(77 * r5 + 150 * g5 + 29 * b5) >> 5`, discarding the fractional part.
The high bit is excluded from luminance but included in the VRAM check.

For one complete MDEC command, the matcher tries both row and column
macroblock order. It checks up to eight already delivered frame starts
within 75 sectors of the CD read head. The lowest absolute error wins
within one movie, preferring the latest delivered start on a tie within a
layout. Multiple matching movies are ambiguous. Prefetching images after
SetLoc cannot authorize a draw.

The adapter keeps four pending decodes, the last 256 uploads and four
verified placements. Whole uploads and strips ending on a corner can bind
only after the entire source was written and every visible word matches
the decode. Accepting the latest decode also retires older identical
payloads. A complete VRAM copy is checked again after masking. A seek
retires pending work. An unchanged, previously drawn frame can remain on
screen while the next stream starts. Writes revoke overlapping placements
and full restages forget them. A menu still copied before the first decode
can retain its own HD replacement only for a unique matching stream and
size, an exact full C16 upload match and an unchanged destination.

Ordinary texture matches take precedence. Windowed or wrapping samples,
indexed textures, incomplete uploads, ambiguous movies and unavailable
images do not receive a movie substitution. If the first draw misses the
decoder, the placement stays native until another verified upload, avoiding
mixed triangles. Embedded playback needs neither new pack fields nor a
game-specific plugin.

The `embedded_fmv_test` CTest target uses synthetic MDEC commands, two tiny
PNG images and an authored index. It exercises DMA output, source selection,
copy and overwrite behavior, stream changes, preview, repeated poses,
queued uploads, resets, teardown with a loaded pack and non-GL fallback.
Run it alongside `gpu_fmv_hd_test` for the 24-bit scanout path.
The hidden-context `gl_hd_texture_pack_test` checks movie-only teardown,
including copy feedback, guest readback and an untouched RGBA8 sample.
