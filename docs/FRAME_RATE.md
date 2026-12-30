# Frame-rate presentation

## Frame interpolation

In Mods, enable **Frame interpolation** for smoother movement on OpenGL.
The option is off by default. It temporarily enables the render and
presentation threads for this session. Turning it off restores the saved
thread choices on the next launch. A display that refreshes at 60 Hz
can show a midpoint for a game drawing at 30 Hz. A game drawing at
60 Hz needs a display running at 120 Hz or faster to double its rate.
The option can add one original frame of display latency.

The game still samples input, advances the world and produces audio at
its usual rate. Generated pictures are only sent to the display. Movies,
interlaced output above 288 lines, netplay, post-processing chains and
unsupported presentation paths keep their ordinary pictures. Motion
can pause when the drawing cadence changes or the renderer falls behind.

### How the renderer chooses a picture

- `runtime/src/scanout_motion.inc` tracks completed images before the
  on-screen display. A page flip or a write into the visible page
  counts as a new source. Two consistent intervals establish the cadence.
  On a regular repeated field, a midpoint uses the otherwise repeated
  slot. With enough display time, extra slots can show quarter steps.
- `runtime/src/scanout_layers.inc` handles sprite-heavy, full-rate scenes.
  It pairs textured rectangles by shape, texture coordinates, texture
  page and palette, then translates matched pairs in a private target
  while the original resources are bound. It tracks which page the game
  is displaying separately from the page being drawn. Each previous
  rectangle can supply at most one motion vote per picture. Within a
  batch, the closest claimant wins. A tie in either direction gives
  no vote. For motion over two pixels, the next candidate must be at
  least 1.5 times as far away. Later batches cannot reuse a claim or
  switch to a farther match. Nearby pieces drawn together with one
  palette move as a group. When there is no clear agreement on their
  motion, they stay at the new pose's original position. The debug
  command `render_thread` reports competing claims (`conflicts`) and
  rejected ties or near-ties (`ambiguous`) under `scanout_motion`.
- Other scenes use a multiscale search over the two original images.
  The renderer checks neighboring estimates, protects stationary artwork
  and selects a single pose for each output sample. Repeated patterns,
  newly visible scenery and transparent edges can still produce mistakes.
  A scene change detector rejects large unmatched changes. The original
  endpoints are the only history inputs.

### Existing providers

A catalog with an `.enhancement.geometry-interpolation` package keeps
that provider and its preferences. The shared package is omitted until
the title retires its provider. Known object and camera identities can
give a title more information than is available in the finished pictures.

After a title retires its geometry package, the player keeps an explicit
shared selection, including Off. Otherwise a single retired provider's
saved choice carries over. For the old `frame-rate` option, 60 meant
native speed and maps to Off. Higher targets use automatic scheduling.
The old selection remains available to earlier versions.

## Retired settings

The old image crossfade, motion-adaptive blending, flip tracker and temporal
output scheduler have been removed. The legacy interpolation activation APIs
reject requests; stale settings and environment switches cannot enable them.

The source-geometry replacement is described in [FRAME_GENERATION.md](FRAME_GENERATION.md).
It uses explicit scene identities, owned geometry and immutable resources.
Presentation samples must not execute guest code or postpone native deadlines.

Native VBlank-rate changes alter the simulated machine and are separate from
presentation interpolation. Stereo and per-player views use independent
[view transactions](RENDER_PASSES.md).
