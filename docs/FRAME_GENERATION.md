# Geometry interpolation replacement (in progress)

The legacy temporal crossfade, duplicate-frame smoother, inferred draw-list
interpolation, reprojection and guest draw replay paths are retired. Their
configuration keys cannot activate them. Rejection-only ABI adapters remain
while consumers migrate. The GL history, replay-image queue, temporal selector,
cost planner and output scheduler have been removed. Stereo and netplay own-view
VRAM transactions retain their separate backup, journal and restoration paths.
Historical investigations remain in Git history.

The replacement owns explicit scene snapshots and immutable texture versions.
Object identity, lifetime, topology, local vertices, transforms and camera domains
come from title source metadata. It never infers correspondence from screen
positions, depth, draw order or nearby coordinates. Arithmetic, untracked writes
and reset invalidate transported source tokens. Camera cuts, invalid metadata,
resource limits and unsupported command streams select the native fallback.

`presentation_scene.c` samples decomposed object and camera poses, shortest-arc
quaternion rotation and corresponding animated vertices. `presentation_draw.c`
clips before perspective division and preserves command/resource order.
`presentation_gpu.inc` renders into a separate GL target at the actual internal
resolution; retained native-word texture versions cannot be overwritten while
referenced. Source capture and rendering never execute guest code or modify
CPU, RAM or authoritative VRAM. Export readback is separate from live rendering.

The Ape development adapter captures skeletal, rigid, world, terrain and explicit
subdivision sources. Ordered asynchronous GPU snapshots prepare the midpoint
between adjacent complete scenes. The ordinary repeated-buffer presentation can
select that output after a nonblocking completion check. A missing or late pair
keeps the native presentation deadline. This supplies the fixed 60 FPS pilot.
Vulkan can also present the fixed midpoint using private color and depth-stencil
attachments and ordered copies of raw VRAM for its retained textures. The
ordinary Vulkan present selects an intermediate only when its fence is ready
and the display region repeats.

The opt-in display-rate pilot (`PSX_GEOMETRY_DISPLAY_RATE=1`) requires OpenGL
with the render and present threads active and a title with a scene provider.
After a qualified midpoint present, the render worker uses the active display
interval to schedule additional samples of the same pair. It gives pending
native records priority, estimates preparation cost, and reserves present
queue space for the next native frame. A late output or an unavailable slot
expires. At 120 and 144 Hz the current Ape producer has one eligible extra
slot per scene pair. The debug render-thread report counts eligible spans
and submitted extra frames separately.

Full-rate titles draw a new image every VBlank, so no native buffer repeats
and no midpoint present ever arms the extras. Such a title calls
`psx_presentation_gpu_set_native_display_rate(1)` with its prepare callback:
the ordinary native VRAM present then arms the same display-rate slots, the
native image itself stays exactly as drawn, and only the in-between slots are
prepared (crop = the native display rectangle; the title maps the slot alpha,
0.5..1, onto its own pair). A registered prepare callback also publishes the
display-rate timing without `PSX_GEOMETRY_DISPLAY_RATE`. Native-wide presents
and post effects are not armed. TombaRecomp's geometry interpolation mod is
the first user: it pairs the displayed frame with the next frame the game has
already completed (Tomba shows each ordering table one flip after drawing it),
so no source-frame latency is added.

Scheduling (`presentation_display_tick`): queued native records do not hold
back an in-between. It is built as soon as its slot is armed, so its GPU work
is queued ahead of the next native frame's, and a built image is presented at
its target time even with records pending (it is a quad and a present-thread
hand-off). The build estimate is a moving average, not the last spike, and a
build is attempted whenever it fits before the slot's expiry (target + a
quarter interval); a late image is presented before expiry. The tick does not
poll the image's GPU fence before handing it over: it is drawn and composed in
the render thread's context, and the present thread GPU-waits the composed
frame's fence before swapping. Without these, a
title whose emulation keeps the ring busy all frame (Tomba's top-down maps
upload their background every frame) lost a third of its in-betweens, one
slow build cancelled the next several slots, and in-betweens queued behind
native work were still on the GPU when their slot expired. A built image is
composed and handed over at once with its target time (`pt_submit_at`): the
present thread holds it until then and drops it if a newer frame queues behind
it or its slot has expired. Waiting on the render thread for the target missed
the slot's quarter-interval window whenever the next native frame's records
kept that thread busy through it (Tomba at 120 Hz: about 1 in 40 in-betweens,
each a visible 17 ms step). `{"cmd":"render_thread"}` reports the remaining
drops by cause under `display_rate_drop`, and present-thread drops as
`timed_skipped`.

Focused scene/draw, source-transport and title-producer checks cover identity,
discontinuities, clipping and state preservation. Actual-game 60 FPS checks have
qualified opening-level movement, camera turns, actual jumps and current-build
save/load at 3x, including matching Native/60 FPS guest fingerprints. A separate
3x GL fixture checks stereo restoration, native
surface preservation and full-resolution geometry PNG export. Broader scene coverage, display-rate support and
remaining consumer migration are still open. No complete replacement release
is claimed by these development checks.

Measure display-rate responsiveness against
the native baseline, targeting <=16.67 ms added median/p95 input-to-visible delay.
If complete bracketing frames cannot satisfy that budget, revisit the design
rather than introduce prediction or additional source-frame latency.

Track implementation and final qualification in central Beads issue
`beads-eio.3.445`.
