# Visual Remix

Visual Remix is an optional presentation adapter for
[recomp-remix-api](https://github.com/RetroPortingToolKit/recomp-remix-api).
A remix changes the finished picture only. It is off by default twice over: the
adapter is not compiled unless a build asks for it, and a build that has it does
nothing until a player enables a remix package in the Mods tab.

## Building

```sh
cmake -S runtime -B runtime/build -G Ninja -DPSX_ENABLE_VISUAL_REMIX=ON
```

A title sets the same option in its own configure step.

The option needs the `external/shared-cores/recomp-remix-api` submodule. It is
not needed for any other build and is not one of the required shared cores. If
it is missing, configuring stops with the command to run:

```sh
git submodule update --init external/shared-cores/recomp-remix-api
```

A build without the option contains none of the adapter and needs no extra
checkout. With the option, one of three implementations is linked at build time:

| Setting | Linked | Effect |
| --- | --- | --- |
| (default) | `recomp-remix-api::stub` | No core. An enabled remix package prints one notice and the game runs normally. |
| `PSX_REMIX_USE_SAMPLE_CORE=ON` | `recomp-remix-api::sample_core` | Small public CPU sample, for tests. |
| `RECOMP_REMIX_CORE_DIR=<path>` | the core at that path | A separately distributed core. A wrong path stops configuring. |

Configuring prints which one was chosen, for example
`psxrecomp: Visual Remix linked: recomp-remix-api::stub`. There is no runtime
library loading, no search path, no environment variable and no settings key.

The adapter files follow this repository's license, and recomp-remix-api (the
header, the stub and the sample core) is MIT. A core given through
`RECOMP_REMIX_CORE_DIR` is linked into the game binary, so anyone who
distributes such a build must hold a license for that core that permits it.

The option is attached in `psxrecomp_add_runtime_target`, so it reaches every
runtime target a consumer builds, including board targets (`BOARD` other than
`PS1_RETAIL`). It has only been run on the retail PS1 configuration; a board
with a different VRAM size is untested.

## Packages

A remix is a data-only `.psxmod` package: a normal `manifest.toml` plus a
`remix.json` (and its data files) at the package root, as described in
recomp-remix-api's `docs/REMIX_PACKAGE_FORMAT.md`. The manifest names the
trusted plugin `psxrecomp.visual_remix` (also in
[examples/visual-remix](examples/visual-remix/manifest.toml); put the game's
own id in `game_id`):

```toml
format_version = 11
id = "example.visual-remix"
version = "1.0.0"
name = "Example Visual Remix"
author = "example"
description = "Shows the game through a Visual Remix scene."
resolver = "declarative"
save_compatibility = "shared"

[[target]]
game_id = "*"

[[feature]]
id = "visual-remix"
name = "Visual Remix"
group = "Visual"
default_enabled = false

[[plugin]]
feature = "visual-remix"
id = "psxrecomp.visual_remix"
netplay = "host_only"
```

`netplay = "host_only"` is the right class for it (see
[MOD_PACKAGES.md](MOD_PACKAGES.md), "Host-only plugins"): the feature then
stays out of the plan fingerprint, so save states, the derived-disc cache and
netplay plan checks are the same with or without the remix. It does not make
the remix run in a match; see "Limits and safety". A plain `[[plugin]]` entry
works too, with the usual fingerprint.

The usual package rules apply unchanged: the target must match the game, the
archive carries no code, and an executable built without the adapter refuses
the enabled package before launch ("trusted plugin is unavailable:
psxrecomp.visual_remix") instead of ignoring it. The adapter reads only inside
the committed package's own root (`psx_mod_current_package_root`). The remix
core checks the `game_id` inside `remix.json` against the running game and
fails closed on a malformed file, an unsupported version or a path that leaves
the package.

## What the adapter does

- With no remix package enabled: nothing is created, logged or allocated. Each
  present-time hook is one null check.
- With a package enabled: the finished ARGB8888 picture is handed to the core
  at present time (`RECOMP_REMIX_MODE_3D`, with the picture size, its depth, a
  mask of the HUD and an empty draw list every frame) and the core's picture is
  shown instead. The core may
  return a larger picture; it is fitted to the same game rectangle.
- Where it hooks, by picture backend:

  | Backend | Hook | Picture given to the core |
  | --- | --- | --- |
  | OpenGL (default) | `pres_record` in `gpu_gl_renderer.c`, where the post-effect chains run and before them (`gl_remix.inc`) | The composed game rectangle of the window, read back, for VRAM, native-wide, source-geometry and CPU (FMV) presents |
  | Software | the SDL texture upload in `main.cpp` | The CPU display picture at its internal scale |
  | Vulkan | none | Not remixed; the stock picture is shown |

- On OpenGL an active remix is treated like an active post-effect chain: the
  display-rate replay extras and scanout motion step aside, so every image
  that reaches the window went through the core. Post effects, the on-screen
  display, bezel artwork and hold-last still apply on top or around it.
- The guest GPU, VRAM, the pictures the renderers draw and their readbacks are
  not changed.

## Depth and the HUD mask

The PS1 has no Z buffer. What it has is the screen Z (SZ) the GTE computes for
every vertex it projects, and the PGXP dataflow shadow already ties that value
to the vertex word a GP0 packet carries. While a package is active:

- `gpu.c` looks up the SZ of each polygon and line vertex by packet address
  (`gte_precision_load_word`, which only answers when the stored word still
  matches). The shadow is switched on for this, without geometry correction,
  texture correction or precise culling, so nothing the guest can read changes.
- The renderer repeats each draw into a picture of depths in host memory
  (`psx_remix_depth.c`), in VRAM coordinates and in its own drawing order.
  Drawing offset and area, texture windows,
  transparent texels, fills, uploads and copies are followed. Each framebuffer
  keeps its own depths, so a presented picture always gets the depths of the
  draws that made it. Native-wide surfaces are followed with their margins.
- That work runs on one thread of its own (`psx_remix_worker.c`). The renderer
  copies each call, the words of an upload included, into a ring and goes on.
  The calls run in order, and the present waits for the last of them before the
  picture is submitted, so the result is the same bit for bit and belongs to
  that picture. The thread exists while a remix is active, not otherwise: device
  loss, a new session and shutdown finish its calls and end it. A save state
  that is loaded arrives as an upload of VRAM like any other. Without a thread
  the calls run at once.
- `depth_01` is `1 - H / SZ`, with H the GTE projection plane distance: 0 at the
  plane where one unit is one pixel, and nearer, and 1 at infinity. A pixel
  nothing was drawn to is 1. The depths have one sample per native pixel and
  are enlarged to the size of the submitted picture.

A draw without a GTE origin (a sprite, a rectangle, a flat polygon) is placed by
these facts, never by its colours:

| Where it is drawn | What is submitted |
| --- | --- |
| Before the first 3D draw of the frame | The backdrop: depth 1 |
| Among the 3D draws of an ordering table | The depth of its table entry, on the scale the 3D draws of the same table give; without a usable scale, the depth of the 3D draw before it |
| After all 3D draws, outside that table, or in its nearest entry | The HUD: `hud_mask_argb` is set, and the scene's depth stays underneath |

The nearest entry is the last one before the end marker, or the last one in use.
In the second case a polygon only counts as HUD when the title config names its
sprite functions (`[widescreen]` `sprite_tag_funcs`), because it could be a sprite
close to the camera. A named sprite drawn as a polygon is always part of the
world. The packets those functions build are followed in 4:3 too: widescreen
keeps no tags there, so the adapter keeps its own, in host memory. A blended rectangle over the whole drawing area is a fade, not HUD.

A picture is submitted flat, 0 everywhere and with no mask, when it shows no 3D
scene (less than a sixteenth of it is GTE geometry: menus, boot logos), and when
it is not one plain part of VRAM: movies and other CPU-composed pictures,
source-geometry presents, split-screen panes and cropped views.

## Direct or one present later

With OpenGL every picture starts out the direct way: readback, core and upload
run one after the other inside the present, and the picture is shown at once.
Where that does not fit into the frame, the core runs beside the game:

- A thread waits for the readback and runs the core while the game goes on. The
  next present shows the result, so every picture appears one present later.
  Post effects and the on-screen display are drawn after it and are not late.
- Two slots take turns. Each holds one picture with its own depth and HUD mask.
  Pictures are shown in order, each of them once. An unchanged display shows the
  picture under way and hands the core nothing new, and one under way when the
  display goes off is shown before the black. When this way begins, the window
  keeps its picture for one present.
- The core's context is used by the thread between handing a picture over and
  taking it back, and by the presenting thread otherwise, never by both.
- The change is made when three of four frames in two seconds of normal speed
  reached the frame pacer too late. The way back is taken at most once per
  session, after ten seconds in which the core's whole time would have fitted
  with a third to spare, and only at a moment when no picture is lost by it. A
  machine that keeps up never leaves the direct way and has no added delay.
- A resize, a loaded save state, a rewind and split-screen panes drop the picture
  under way. Device loss, a new session and shutdown finish it and end the
  thread. Fast forward changes nothing in the order.
- The engine's own render thread and OpenGL present thread keep the direct way,
  and so does a driver that gives no second, sharing context. The software
  renderer always uses the direct way.

## Limits and safety

- No draw list. The PS1 GPU receives screen-space primitives with no camera
  matrices or mesh identity, so no `RrmxDrawCall3D` list and no matrices are
  submitted.
- The depth is as good as the link from a packet to the GTE. A game that builds
  its vertices on the CPU, or changes them after the GTE, has draws without a
  GTE origin, and they are placed by the table above. A game that never uses
  the GTE is always flat.
- A HUD drawn between the 3D draws, or in a table entry that is not the nearest
  one, is not in the mask: it gets the depth of its entry. The other way round,
  a sprite drawn as a plain rectangle in the nearest entry is masked.
- Blended 3D polygons (water, glass) keep the depth of what is behind them.
  Polylines and texels the GPU drew itself are not followed exactly: the first
  are left out, the second count as opaque.
- Depth edges are native pixels. At a higher internal resolution a polygon edge
  in the picture can be up to one native pixel away from its edge in the depth.
- Tried in one game, Tomba!: boot, title, the first field, its HUD and speech
  boxes, with the OpenGL renderer in native widescreen and in 4:3, and with
  the software renderer. Other games are not tested, nor are movies with a real core.
- Presentation only. Nothing here reads or writes guest memory, advances a
  device, or is saved in a state. Game logic, saves, replays, netplay digests
  and VRAM screenshots see the unmodified picture. A capture of the composed
  window (`present_shot`, hold-last) shows what the player sees.
- Netplay: a remix is never active in a match. The session start tells the
  adapter whether the session is a match (`psx_remix_begin_session`), and the
  adapter then refuses to create a remix, with one line
  `[psx_remix] Visual Remix is off in netplay. Running normally.`, even for a
  package whose plugin stays on in a match (`netplay = "host_only"`,
  `"local_view"` or `"input"`). The present-time hook also returns the stock
  picture whenever `psx_netplay_active()` is true. Both are covered by
  `visual_remix_capture_test`, and `visual_remix_mods_test` runs the real mod
  runtime's netplay commit for a `host_only` package and for a plain one.
- If the core loses its GPU device, the adapter logs
  `[psx_remix] Visual Remix disabled after GPU device loss. Running normally.`
  once, drops the remix and keeps presenting the normal picture.
- A remix is created at a session start and dropped at the next one, after the
  renderer has stopped. The exits that leave through `std::exit` end the
  process without destroying it, as they do for the OpenGL renderer.
- The OpenGL hook reads the window back once per presented image, at window
  resolution. The depth and the mask are finished meanwhile on their own thread.
  Then there are two ways, see "Direct or one present later" below.
- The display ring of builds with diagnostic rings copies all of VRAM back every
  vblank and waits for the GPU each time. It steps aside while a remix is active,
  as it does for the render thread. `PSX_DISPLAY_RING=1` keeps it.
  In Tomba! at 1280x720 native widescreen on an RTX 4080 SUPER machine a field
  frame takes 4 ms of work without a remix and 10 to 12.5 ms with one, about 3.5
  of them in the core, and keeps the full 59.94 Hz the direct way. A MacBook Air
  (Apple silicon) reaches 65 to 97 % that way, by run. There the core runs beside the
  game, a frame takes 7 ms of work and the full speed is kept.
- The framework shows no build version text of its own (the lobby version is
  a matchmaking key and is left alone). `psx_remix_format_build_version` gives
  a title that shows one the core's tag (`1.2.3+remix-core-1.0.2`) when a core
  is linked, and the caller's own text otherwise.

## Tests

Registered in `runtime/CMakeLists.txt` when the option is on:

- `visual_remix_depth_test`: a recording core and the draws of small scenes.
  Depth by SZ, backdrop, sprites by table entry, HUD mask, double buffers, wide
  surfaces, transparent texels, copies, clipped and enlarged pictures, the
  pictures that must be flat, and random commands with and without the thread.
- `visual_remix_beside_test`: a core that numbers what it gets, on its thread.
  Each picture with its own depth and mask, shown once, in order and one present
  later; one user of the context at a time; when this way is taken and left;
  loaded states, a match, device loss, a refused context and shutdown.
- `visual_remix_capture_test`: a recording core. Nothing while inactive, one
  submission per picture and per size, read-only input, row stride,
  the buffer a readback fills, both output routes, device loss, shutdown order and
  the netplay rule.
- `visual_remix_stub_test`: the default link. Notice path and untouched
  version text.
- `visual_remix_sample_test`: the public sample core, its sample pack and the
  malformed, missing and mismatched packs.
- `visual_remix_mods_test`: the whole route through the real mod runtime with
  a package on disk: disabled, enabled, disabled again, another game, and
  netplay with and without `netplay = "host_only"`.
- `visual_remix_mods_absent_test`: the same package against a mod runtime
  without the adapter is refused when enabled.
- `visual_remix_core_test`: the adapter test against `RECOMP_REMIX_CORE_DIR`
  when one is given.
