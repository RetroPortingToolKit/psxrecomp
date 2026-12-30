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
trusted plugin `psxrecomp.visual_remix`:

```toml
format_version = 11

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
  at present time (`RECOMP_REMIX_MODE_3D`, with the picture size and an empty
  draw list every frame) and the core's picture is shown instead. The core may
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
- The guest GPU, VRAM, the renderers' draw paths and their readbacks are not
  changed.

## Limits and safety

- Frame only. The PS1 GPU receives screen-space primitives with no depth,
  camera matrices or mesh identity, and no existing read-only seam in the GPU
  path can describe draws correctly, so no `RrmxDrawCall3D` list, depth, matrix
  or HUD mask is submitted.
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
- The OpenGL hook reads the window back on the thread that presents, once per
  presented image, at window resolution. That costs time only while a remix
  package is enabled.
- The framework shows no build version text of its own (the lobby version is
  a matchmaking key and is left alone). `psx_remix_format_build_version` gives
  a title that shows one the core's tag (`1.2.3+remix-core-1.0.2`) when a core
  is linked, and the caller's own text otherwise.

## Tests

Registered in `runtime/CMakeLists.txt` when the option is on:

- `visual_remix_capture_test`: a recording core. Nothing while inactive, the
  frame-only submission per picture and per size, read-only input, row stride
  and bottom-up readbacks, both output routes, device loss, shutdown order and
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
