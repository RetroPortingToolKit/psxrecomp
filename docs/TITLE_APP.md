# Shared title application

Each title keeps `title.toml`, `game.toml`, its seeds, mod data, artwork and its
own hook bodies. Its CMake entry includes `psxrecomp/cmake/PsxTitle.cmake` and
calls `psxrecomp_add_title()`. Do not copy a launcher or build/package scripts.

Player builds contain compiled code and open the normal Home image picker.
There is no first-run wizard, Generate/Rebuild control, player SDK or compiler.
The CLI below is a developer source-build tool outside that player flow.

Use the shared entry from a recursive clone:

```
python psxrecomp/tools/title.py build --project-root . --mode release --disc ORIGINAL.cue --bios ORIGINAL_SCPH1001.BIN
```

`add` creates a new declaration from an original disc and runs generation;
`generate` refreshes an existing declaration. Both use the existing original-disc
preparation and AOT pipeline. Inputs are read only. Generated game code lives in
`build/generated/game`, emitters in the shared engine's `recompiler/build`, and app objects in
`build/<mode>`. The compiler, CMake and Ninja must be installed.
New titles also receive the release data, version, player instructions and
desktop metadata needed by the same packager. No executable helper is copied.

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
Linux packages render the engine's `tools/new_project_layout/templates/AppRun.in`
with product data. Omit `linux.app_run`; titles retain their desktop metadata,
artwork, payload name and existing data-directory environment prefix.

Exit reports begin with guest instruction counts and native/interpreted shares.
Missed instructions are a subset of interpreted instructions. Native CFG spans
are counted at block entry; full-function and reference interpreters count
instruction dispatch. These are execution coverage counts, not elapsed time.

Every build shown to a person must be optimized. Quick/Debug builds are for
agent engineering checks only; a passing game never creates an exception.

`title.launcher` selects the launcher. The default, `"recomp-ui"`, builds the
shared one from the title's `recomp-ui` submodule. A title that ships its own
declares `launcher = "external"`: the build then sets `PSX_RECOMP_UI=OFF` and
needs no `recomp-ui` checkout. The external launcher starts the executable with
`--disc`. `title.py add --launcher external` creates such a title without adding
the submodule.

Regional declarations use `--manifest title_region.toml` and may inherit a base
declaration. Sections merge shallowly: explicitly clear inherited hook lists,
guest implementations and source properties when a region has different code.
The build supports declared generators, source-boundary rewrites, hash headers,
implementation choices, memory-card controls and merged mod catalogs. Generator
inputs and outputs are explicit; unchanged fingerprints reuse existing outputs.
`@TITLE@`, `@BUILD@`, `@GENERATED@` and `@ENGINE@` resolve to their actual roots.
Generators emit into the build tree and retain title-specific data algorithms;
generation, compilation, cache auditing and packaging stay in the engine.

`prepare_disc.extra_files` declares any nested original-disc data a developer
generator needs. Normal preparation validates the original image and extracts
those files automatically. A generated AOT profile may use `@BUILD@/…` in the
release declaration; the same generators materialize it before AOT compilation.
Use `payload.build_trees` for declared directory payloads such as media workers.

Existing Windows regional bundles use `[[backend]]` declarations naming a
regional release `config`, its relative `destination`, and `platforms=["windows"]`.
The parent product supplies `backend_catalog`. Each recipe uses the same
prepare/build/check/stage sequence and shared emitters, including its own audited
native cache. The packager archives the combined stage once and verifies every
backend manifest. Normal image selection and revision/card isolation remain the
shared runtime's responsibility. No title-private staging script is needed.
