# Shared title application

Each title keeps `title.toml`, `game.toml`, its seeds, mod data, artwork and its
own hook bodies. Its CMake entry includes `psxrecomp/cmake/PsxTitle.cmake` and
calls `psxrecomp_add_title()`. Do not copy a launcher or build/package scripts.

Use the shared entry from a recursive clone:

```
python psxrecomp/tools/title.py build --project-root . --disc ORIGINAL.cue
```

`add` creates a new declaration from an original disc and runs generation;
`generate` refreshes an existing declaration. Both use the existing original-disc
preparation and AOT pipeline. Inputs are read only. Generated game code lives in
`build/generated/game`, emitters in the shared engine's `recompiler/build`, and app objects in
`build/<mode>`. The compiler, CMake and Ninja must be installed.

Modes are `quick` (default), `release` (optimized), `debug` (diagnostic rings
available), `REFERENCE` (explicit reference implementation), and `qa` (stops at
the first native coverage miss). No mode arms diagnostic recording rings.
Normal builds execute valid runtime mods and report interpreted coverage.

`title.toml` describes executable/artwork, supported players, the existing
widescreen package, hook sources and optional compile/link requirements. Hooks
remain game-owned; engine code never checks a title identifier.

The only release entry is `tools/package_title_release.py`, with title-owned
`packaging/release.toml`. Windows packages attribute DLLs to exact MSYS2 files,
static code by markers and COFF symbols, vendor tools to pinned archive members,
and font/image bytes to reviewed notice catalogs. Unknown inputs stop packaging.
Title artwork entries belong in `packaging/release/asset-notices.json`, keyed by
SHA-256, with component, upstream and notices (file and SHA-256). Every notice
must contain the actual licence text; a link alone does not satisfy attribution.

Exit reports begin with guest instruction counts and native/interpreted shares.
Missed instructions are a subset of interpreted instructions. Native CFG spans
are counted at block entry; full-function and reference interpreters count
instruction dispatch. These are execution coverage counts, not elapsed time.
