# Native texture preview

Gregware-p originally contributed this feature in
[BenGlut/psxrecomp#1](https://github.com/BenGlut/psxrecomp/pull/1).
This port keeps the same Git author and combines the
[preview implementation](https://github.com/Gregware-p/psxrecomp/commit/2f7c2552c529b9392d1168cf6e8a60e3bf9d5fdc)
and the [test that distinguishes a skipped draw from a native texel](https://github.com/Gregware-p/psxrecomp/commit/82271de64c8090ff99264478694509290a8dcbed).

The runtime bypasses replacement lookup while tracking uploads and retaining
decoded images. The host shortcut is opt-in. A game's key binding, texture
pack and handling of retained backgrounds stay with that game.

On [master at 76458d96](https://github.com/RetroPortingToolKit/psxrecomp/commit/76458d969881cbfa5ca11c48be95687dfda04289)
the port preserves deferred lease allocation. The shared GL fixture already
defines the render-pass flag. It now reports the same 320-pixel display width
as its display-info stub, allowing the standalone renderer to link.

Windows x64, Clang 22.1.8 and SDL3 validation covered the GL HD pack in both
high-resolution modes, the native baseline, texture filtering, HD pack and
hashed-name pack tests, host key mapping and compilation with and without
the shortcut. A Micro Machines V3 PAL replay stayed in sync for 1,962 frames.
