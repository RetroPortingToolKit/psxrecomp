# Releasing a title

One framework command cuts every player release, for every title, on Windows
and Linux. A title keeps only its release config, `packaging/release.toml`.
Release fixes land here once instead of in a forked packager per title.

## Commands

From the title repository root, with submodules checked out at their pins:

```powershell
# Windows host: Windows ZIP, Linux AppImage (through WSL), or both
psxrecomp/tools/package_title_release.ps1 --channel public   --platform all
psxrecomp/tools/package_title_release.ps1 --channel playtest --platform all
```

```sh
# Native Linux host: the AppImage
psxrecomp/tools/package_title_release.sh --channel public
psxrecomp/tools/package_title_release.sh --channel playtest
```

`--channel` is required and has no default. Without it the command fails at
once with `PACKAGING FAILED`. Artifacts land in `dist/`:

| Channel | Diagnostics default | Windows | Linux |
|---|---|---|---|
| `public` | recording on, display off | `<Name>-v<ver>-windows-x64.zip` | `<Name>-v<ver>-linux-x86_64.AppImage` |
| `playtest` | recording on, display off | `<Name>-v<ver>-playtest-windows-x64.zip` | `<Name>-v<ver>-playtest-linux-x86_64.AppImage` |

Each artifact has a `.sha256` file beside it. `RELEASE_MANIFEST.json` inside
the package records the channel, version, title/framework/recomp-ui commits,
mod list, imports or glibc, and a hash for every file. The command never tags,
pushes or uploads.

Other options: `--jobs N` (default `min(6, cores-2)`), `--out-dir`,
`--work-dir` (default `build-package/<platform>`), `--toolchain-bin`
(Windows MinGW, default `C:\msys64\mingw64\bin`), and `--allow-dirty`.
Without `--allow-dirty`, uncommitted tracked changes, including a submodule
moved off its pin, are refused. With it they are recorded in the manifest, so
that package must not be published.

`--recompiler-build-dir PATH` lets serial title builds reuse one native emitter
build directory. Each invocation still configures it against the current
framework and builds both emitter targets with the selected absolute tools.
Use a separate directory per host/platform/toolchain. This option never shares
title runtime objects, PGO profiles or per-title `--work-dir` data. A WSL build
uses its own native emitter directory.

`verify --channel C ARTIFACT...` extracts finished artifacts and re-runs every
check. The command already does this after each package.

`--disc PATH` names the original disc for the online-play check, for packaging
and for `verify`. The default is `disc` (or the first of `discs`) under
`[game]` in the title's config.

## Online play must start

The engine admits a match only when the title's host profile catalog names the
exact build that runs ([NETPLAY.md](NETPLAY.md)). An engine, compiler or title
change gives the build a new execution identity, a new engine can also bring a
new bundled BIOS, and a catalog that still names the old ones refuses every
match. No other check notices.

So the last verification step starts the program from the extracted ZIP or
AppImage, hidden and muted, as player one of a two-player LAN session:

- `netplay waiting for peer` means the match is admitted. The check then ends
  that private copy.
- `netplay refused: <reason>` fails the package, and `PACKAGING FAILED` repeats
  the program's reason word for word.
- An exit with neither answer fails the package with the last output lines.

It has no time limit: it ends when the program answers or exits. On Linux it
uses SDL's offscreen driver, so it needs no display. The addresses are names
(`localhost`), so a profile that is limited to numeric loopback, such as a lab
profile, does not count. A missing disc is an error, not a skip. Packages with
regional backends start every backend that offers online play, each with the disc
its own config names.

A refusal is not fixed in the packager. Qualify the new build with two real
players, then update the title's catalog for that identity.

## Publishing the verified artifacts

Packaging writes local files; publication is a separate step. Treat each
artifact and its adjacent `<artifact>.sha256` as one upload pair. A release
with an artifact but no matching checksum is incomplete.

1. After the final archive bytes are fixed, run the shared verification from
   the title root for every artifact selected for publication, for example:

   ```powershell
   psxrecomp/tools/package_title_release.ps1 verify --channel public dist/<Name>-v<ver>-windows-x64.zip
   ```

   Verification refuses a missing or mismatched checksum. If an archive is
   intentionally repackaged, regenerate its sidecar only after that final
   packaging step, using the `sha256sum` format (`<hash>  <artifact-basename>`),
   then repeat the complete verification. Never reuse a checksum for older bytes.
2. Enumerate the exact artifact/checksum pairs to upload; select both files
   for each platform. Uploading only `*.zip` or `*.AppImage` omits the sidecars.
3. Before publishing the release draft, inspect its attached asset list and
   confirm one matching `.sha256` for every archive/AppImage. Download the
   selected pairs and run `sha256sum -c ./*.sha256` in their directory. A
   missing sidecar or failed checksum blocks publication.

## Save states from an older release

Do not promise players that save states carry over to a new release: a state is
only sure to load in the build that made it. Release notes tell players to save
to the memory card before they update. Memory cards are not affected.

A state from another build is still tried when a player loads it, and loads when
all of these match:

- the BIOS, the game (its entry address and the executable the build was
  generated from), and the size of main memory;
- the save format: `BOOT_STATE_VERSION` and `BOOT_STATE_FORMAT_REVISION`;
- the faithful or enhanced profile, the PGXP or widescreen code flavor, and
  `PSX_SAVESTATE_IMPL_TAG`;
- the extra memory of mods and enhancements, and the mods that keep data in the
  state;
- the address the game resumes at, and that of every other runnable thread, which
  must be in game memory. A save made while the BIOS runs waits up to half a
  second for game code, then saves anyway.

Otherwise the state is refused, the running game does not change, and the player
is told that the state does not fit. The log says what differs, and
`savestate_slot_compatible()` (`savestate.h`) gives the same text for one slot.
Netplay, rewind, input recordings, replays and checkpoints always need the exact
build, and so do the states of external arcade boards. States without a build
record (`no_build_record` in the log) stay with their own build.

The check compares numbers, not behaviour. Whoever changes these keeps it honest:

- A changed state section needs one of the two format numbers raised, so that old
  states are refused and not misread. `runtime/tests/test_save_state_format.py`
  fails until that is done. It cannot see a saved value that gets a new meaning in
  other code; raise a number for that too.
- Mods or hooks that give their saved memory a new meaning need a new data
  version (`PSXModSnapshotProvider.version`), and a native replacement whose
  private execution state changes needs a new `SNAPSHOT_TAG`
  ([GUEST_IMPLEMENTATIONS.md](GUEST_IMPLEMENTATIONS.md)).

## What the command does

Any failure ends with `PACKAGING FAILED: <reason>` and a non-zero exit code.
No step warns and then continues.

1. **Provenance.** Reads the title, framework and recomp-ui commits and checks
   for tracked changes.
2. **Emitters.** Builds `psxrecomp-game` and `psxrecomp-bios` before any slow
   step. The overlay toolchain needs both.
3. **Sources.** Regenerates the recompiled OpenBIOS if it is missing, then
   regenerates the game C from the disc. For AOT mode `static`, it also builds
   the static AOT units from the original disc. On Windows, `--platform linux`
   or `all` prepares the sources once there. The WSL build then compiles those
   same audited sources.
4. **Build.** Release, diagnostic tools off unless the recipe explicitly
   preserves diagnostic rings, OpenBIOS-only backend
   (`PSXRECOMP_BIOS_STEMS=OpenBIOS`), `PSX_RELEASE_CHANNEL=<channel>`, and
   `PSX_GAME_VERSION` from the title's version file. Every flag the command
   owns is read back from `CMakeCache.txt`. A title's `cmake_args` may not set
   any of them. Native GNU C/C++ with Ninja defaults to the qualified selective
   PGO workflow: baseline, generate, one muted hidden boot, then strict use.
   Only the three shared runtime helpers are instrumented; generate/use rebuild
   those helpers and relink. Other toolchains and cross builds retain an
   explicitly recorded portable unprofiled build.
5. **Stage.** Stages these items:
   - the executable and its version stamp
   - launcher assets (recomp-ui builds only)
   - OpenBIOS and its MIT notice
   - `game.toml` and `game_options.toml`
   - the mod catalog, checked against the build's own catalog list.
     Developer-channel features are removed from public packages.
     Public packages also reject `psx.enhancement.cd-speed` and
     `psx.enhancement.fast-loading`, including physical leftover package
     paths, independently of the title's exclusion list. Pass
     `EXCLUDE_BUILTIN_MODS` to `psxrecomp_add_game_runtime` to omit them;
     hiding or disabling their features does not remove their packages.
   - for AOT mode `cache`, the original-disc AOT cache with
     `AOT_CACHE_AUDIT.json`
   - the overlay toolchain, if the title ships it
   - framework, recomp-ui and third-party notices. Both platforms scan the
     shipped binaries against `tools/release/licenses/static/SOURCES.json`
     and copy the notices of the statically compiled code they contain, plus
     the asset notices; Windows adds its MSYS2/SDK runtime notices under
     `licenses/windows`, Linux its statically linked SDL licence under
     `licenses/linux`. Every shared library file a Linux package ships (a
     frozen helper's, a bundled Python's, those linuxdeploy copies) is matched
     to the installed package or wheel it came from; `shared-libraries.tsv`
     and `deployed-libraries.tsv` there name it and its licence text. A
     library without both is an error.
   - the title's files
   - `START_HERE.txt` with `@VERSION@` filled in. A template without the
     token is an error. A Linux package uses `[linux] start_here`, or else
     the engine's AppImage guide (`tools/release/templates/START_HERE-linux.txt`);
     a Linux guide that gives Windows instructions or no AppImage
     instructions is an error.
   - the execution contract
6. **Gates.** Refuses the package if it contains any of these: disc images,
   retail BIOS images, `.bin` files other than `bios/openbios.bin`, saves,
   memory cards, save states, personal settings or mod state, generated or
   other C sources outside `overlay_toolchain/`, or build-kit trees. It also
   checks that the Playtest Diagnostics defaults match the channel, and runs
   `tools/ci/audit_playtest_diagnostics_package.py --mode <channel>`. On
   Windows the executable must import only system DLLs. For AOT mode `static`,
   every audited unit must match its receipt and be linked into the executable.
   A diagnostics package that the config does not declare is an error.
7. **Package and verify.** Writes a Windows ZIP with portable `/` names, or
   builds a Linux AppImage with `tools/package_appimage.sh`. The AppImage uses
   fixed linuxdeploy `1-alpha-20251107-1` and appimagetool `1.9.1`, checked by
   SHA-256. The command writes the `.sha256` file, then extracts the artifact
   and verifies it.
8. **Start online play.** Applies to titles built with `PSX_NETPLAY=ON`
   (`[build] netplay = true` in `title.toml`); other titles are not started.
   See [Online play must start](#online-play-must-start).

Linux needs `cmake`, `ninja` (or make), `gcc`, Python 3.11+, ImageMagick,
`curl`, `file` and the SDL3/OpenGL development packages. On a Windows host,
the Linux half runs inside the default WSL distribution, using the same
checkout through `/mnt/<drive>`. The build tree stays on that drive. Only the
payload, AppDir and verification extraction use `/tmp`, and they are removed
afterwards.

## The backstop: no package without a channel

`runtime/psx_release_channel.cmake` makes `PSX_RELEASE_CHANNEL`
(`public` | `playtest`) the only release input. `PSX_PUBLIC_RELEASE` is now
derived from it. Configure fails in these cases:

- a channel other than `public` or `playtest`
- `-DPSX_PUBLIC_RELEASE=ON` without a channel (the old way to ask for a public
  build)
- a `PSX_PUBLIC_RELEASE` value that contradicts the channel

A tree configured with no channel is a dev build. The packager configures its
own tree with the channel, then reads it back before staging.

### Titles with their own launcher

A title that declares `launcher = "external"` in `title.toml`, or whose build
sets `PSX_RECOMP_UI=OFF`, ships without recomp-ui: no recomp-ui commit, assets,
box art or licence is required or packaged. Every other check is unchanged. Add
the external launcher's own files and notices through `[payload]`.

## `packaging/release.toml`

Unknown keys are errors, so a typo cannot silently drop a step.

```toml
schema = 1

[product]
name = "JerseyDevilRecomp"            # artifact name prefix (and AppImage data dir token)
display_name = "Jersey Devil Recompiled"
exe_name = "JerseyDevil_Recompiled"   # staged executable; default = CMake OUTPUT_NAME
version_file = "packaging/release/VERSION"   # raw text = PSX_GAME_VERSION and @VERSION@
# game_toml = "game.toml"             # codegen config (default)
# player_game_toml = "game.toml"      # shipped config (default = game_toml)
# runtime_target = "psx-runtime"
# zip_folder = "MediEvilIIRecomp"     # optional single top-level ZIP folder
launcher_boxart = "launcher_assets/img/boxart.tga"   # staged copy must match (recomp-ui only)

[build]
cmake_args = ["-DPSX_SDL_BACKEND=SDL3", "-DPSX_PGXP_VARIANT=OFF"]
# windows_cmake_args / linux_cmake_args: per-platform extras
# regenerate = true                   # psxrecomp-game --config game.toml first
# binary_identity = "{version}+{commit12}"   # bytes the executable must contain
# selective_pgo = true                # default for supported native GNU/Ninja
# pgo_train_frames = 600               # actual guest frames, integer 1..18000
# pgo_train_headless = true            # software boot work, no SDL window/audio
# preserve_diagnostic_rings = false   # explicit owner-approved player exception;
#                                     # also needs build.release_diag_rings in title.toml
# Legacy pgo_train_seconds maps to seconds * 60 guest frames; it is not a deadline.

[aot]
mode = "cache"        # cache: ship the original-disc AOT cache
                      # static: compile audited units into the exe
                      # none
profile = "aot/overlays.json"
# cps = true          # default: true for static, false for cache

[overlay_toolchain]
ship = true           # bundle the runtime overlay compiler

[diagnostics]         # required if the catalog has a *.diagnostics package
game_id = "SCUS-94907"
package_id = "jerseydevil.diagnostics"
# replay_helper = false   # title records with its own tool (no replay-diagnostics.py)

[payload]
start_here = "packaging/release/START_HERE.txt"   # must contain @VERSION@
files = ["README.md", { from = "packaging/release/input.ini", to = "input.ini" }]
# An external launcher's "recomplauncher.json" here also goes to the AppImage root.
# build_files = ["..."]   # extra files from beside the built executable

[linux]
app_run = "packaging/linux/AppRun"    # @VERSION@ @APP_NAME@ @EXE_NAME@ @PAYLOAD_DIR@
                                      # @ENV_PREFIX@ @ARTIFACT_NAME@ are filled in
desktop_file = "packaging/linux/io.github.mstan.JerseyDevilRecomp.desktop"
icon = "launcher_assets/img/boxart.tga"   # PNG, or converted with ImageMagick
payload_dir = "jerseydevilrecomp"         # usr/share/<payload_dir>
env_prefix = "JERSEYDEVIL_RECOMP"
# prune_unreferenced_libs = true      # drop usr/lib entries the exe does not load
# start_here = "packaging/linux/START_HERE.txt"   # Linux guide; default: engine AppImage guide

# Optional title steps, run at prepare | post_build | post_stage. Tokens:
# {python} {root} {framework} {channel} {platform} {version} {build_dir}
# {work_dir}, plus {exe} (post_build) and {stage} (post_stage). A non-zero
# exit fails the release.
# [[hooks.post_stage]]
# command = ["{python}", "tools/check_my_payload.py", "{stage}"]
# platforms = ["windows", "linux"]
```

`build.preserve_diagnostic_rings` is a boolean and defaults to false. An explicit
approved exception sets `PSX_DEBUG_TOOLS=ON` while retaining optimized Release
code. Configure checks, retained-build checks and `RELEASE_MANIFEST.json` must
agree with that declaration. Packaged players keep their TCP listener off until
the player enables its mod or `PSX_DEBUG_SERVER=1` explicitly requests it;
preserving diagnostic recorders alone does not start a listener.

Selective PGO is a release **build step**, separate from gameplay regression
tests. Each title gets fresh profiles from its own instrumented production
binary and normal shutdown. Boot-only training does not establish gameplay
correctness, representative coverage or a performance gain for that title.
The strict [shared workflow](performance/runtime-hot-pgo.md) verifies the exact
three source/object commands, actual headers, compiler and configuration, and
rejects missing or incompatible profiles. It keeps DEBUG and IPO off and global
`PSX_PGO` empty. Failed training never silently becomes an unprofiled release.

Training uses a hidden normal SDL presenter, dummy host audio and private
memory cards, data/cache and temporary paths. It observes the existing BENCH
marker after the requested actual guest-frame workload (600 frames by default).
The runtime then takes its own normal shutdown path and flushes the profiles;
the packager waits for that normal exit without a startup or shutdown deadline.
It uses no desktop input, window messages or TCP transport. An early/nonzero
exit or missing profiles is a real failure; an observer error retains the owned
PID and never kills or requests quit from an otherwise healthy child.
Run packaging under the appropriate shared capacity reservation when automated.

Use a fresh, short `--work-dir` for each profile recipe; Windows GCC profile
paths must stay below its existing path limit. Phase binaries, profiles,
training logs/private data and receipts remain under that build workspace for
review and cleanup. The player archive contains only the final use binary;
`RELEASE_MANIFEST.json` records phase receipt hashes and profile hashes/sizes,
without private build paths or profile blobs. Payload checks reject gcov and
other compiler training files. `selective_pgo = false` explicitly selects the
ordinary build and records that choice. Unsupported compiler/generator or
cross-target combinations record `portable-unprofiled`; this is not a PGO claim.

`aot.mode = "static"` checks `generated/AOT_STATIC_AUDIT.json` in these ways:
every pair is valid, the recipe count matches `expected_records`, the
`game.toml` and profile hashes match, each unit's hash matches its receipt,
and each unit appears in the executable's link line.

## Migrating a title

Rules for every migrated title:

- Delete the forked packagers (`tools/package_release.ps1`,
  `tools/package_appimage.sh`, `tools/package_release.py`, prepare scripts,
  `scripts/package_setup_release.sh`) and their tests.
- Write `packaging/release.toml`.
- Put `@VERSION@` in `START_HERE.txt`.
- Remove any title CMake that forces `PSX_PUBLIC_RELEASE`.
- Pin the latest psxrecomp and recomp-ui.

Prove the migration with both channels on both platforms, then verify the
artifacts. Titles migrated so far: Jersey Devil and MediEvil II. The backlog
is tracked in bead `beads-eio.3.369`.

### Packaging retained builds with current tools

Run the current engine's `tools/package_title_release.py` against the retained
title checkout and its original work directory with `--reuse-build`. The
packager reads the compiled engine path from the retained CMake cache and
requires its commit to equal the title's committed `psxrecomp` gitlink. The
release receipt still requires the exact title, compiled engine, UI, recipe,
executable and cache identities. Tracked changes in either the compiled source
or the packaging tools are refused.

`framework_commit` in the manifest identifies the compiled engine; the separate
`packager_commit` identifies the tools used to assemble the archive. A notices
or packaging-only fix therefore does not require recompiling unchanged code.
Regional compiled-cache DLLs retain their exact path/hash attribution in the
parent package. An unlisted DLL or changed declared module still fails.
