# Bundled releases

Build title releases locally with the shared framework command,
`tools/package_title_release.py`, using the title's `packaging/release.toml`.
See [../RELEASING_A_TITLE.md](../RELEASING_A_TITLE.md) for the supported
commands and artifact verification.

Hosted title-release workflows are retired. The old
[`templates/game-release.yml`](templates/game-release.yml) is a historical
reference, not an installation procedure. Do not recreate a title release
workflow from it or from the older migration/scaffolding tools.

A player release ships the **compiled game**. The developer generates and
compiles it from the original retail image; the player supplies that original
image. By default nothing is compiled on the player's machine and no build
tools ship: `[overlay_toolchain] ship` in `packaging/release.toml` defaults to
`false`, and `PSX_SETUP_WIZARD` (the first-run wizard with Generate & rebuild)
defaults to `OFF` in `runtime/runtime.cmake`. Both options still exist. With
`[overlay_toolchain] ship = true` the package carries `overlay_toolchain/`,
and the runtime uses it to compile further overlays from the player's disc and
to build a backend for another known retail BIOS image from the player's dump
(see [../BIOS_SELECTION.md](../BIOS_SELECTION.md)).

## What the title commits

| Input | Source control |
|---|---|
| Title configuration, hooks, mod data and release metadata | Commit the authored inputs and the reproducible generation/build recipe. |
| Generated game C, headers, ranges, overlay units and generation receipts | Never commit recompiler output. Generate it in the developer's build tree from the original retail image. |
| Framework BIOS backends | Pin the framework on its default-branch history; backend generation and stamp maintenance belong to the framework's developer workflow. |
| Original disc images and proprietary BIOS data | Never commit or distribute them. The developer uses their own inputs; the player supplies the required matching original image/data. |

Keep build directories, generated output and original retail inputs out of
Git. [`templates/game.gitignore`](templates/game.gitignore) still follows the
retired layout and leaves `generated/` tracked (see [README.md](README.md)).
Do not use an old helper's requirement for tracked generated files as release
guidance.

## Local release flow

1. Pin the framework and recomp-ui to default-branch commits and prepare the
   title's original image locally.
2. Generate the title's game and overlay code in the developer build tree,
   then compile the optimized Release binary. Reuse unchanged build outputs
   where the shared release procedure permits it.
3. Stage the compiled executable, required runtime data, mod catalog and
   notices. Use the stable compiled OpenBIOS path by default and include its
   redistributable image/data with the MIT notice. A retail BIOS backend is
   compiled by the developer and uses the player's matching image/data; never
   distribute proprietary BIOS data.
4. Run the shared packager's payload, dependency, manifest and extracted-artifact
   verification, then retain each artifact's `.sha256` sidecar for publication.
   No disc, proprietary BIOS, generated sources, local settings or saves
   belong in the player package, and no build tools unless
   `[overlay_toolchain] ship` is set.

## Overlays

Generate and compile required overlays during the developer source build from
the original disc. Static AOT units link into the executable; any separately
staged compiled cache must retain its normal identity, expected-byte guards
and audit receipts. Do not commit generated overlay C.

The shared title packager stages a compiled overlay cache through
`[aot] mode = "cache"` or `"audited-cache"` in `packaging/release.toml`. It
does not read `PSX_OVERLAY_CACHE_ROOT`; only the older prebuilt wrapper
template (`tools/new_project_layout/templates/package_prebuilt_release.sh.in`)
does, passing it to `package_game_release.sh --overlay-cache-root`.

## Execution-bound staging and Linux AppImage

`package_game_release.sh --stage-only` performs the same payload/catalog/cache
gates and execution binding as ZIP packaging, then stops before compression. It
preserves an existing ZIP. The payload is `dist/stage-game-<artifact>`; staging
still replaces that stage directory, so use a separate artifact label for each
candidate/profile. Missing or mismatched build `.execution.json` sidecars fail
packaging. Windows binding runs after signing and records the final binary SHA256.

On native Linux x86_64, wrap that validated Linux payload without a compiler or
AOT invocation:

```bash
bash "$fw/tools/package_game_release.sh" --root "$title" --build-dir "$build" \
  --artifact linux-x64 --zip-prefix "$package" --exe-name "$exe" \
  --display-name "$name" --recompiler-build "$emitter_build" \
  --overlay-cache-root "$audited_linux_cache" --stage-only
SOURCE_DATE_EPOCH="$(git -C "$title" show -s --format=%ct HEAD)" \
  bash "$fw/tools/package_appimage.sh" \
    --payload "$title/dist/stage-game-linux-x64" --exe-name "$exe" \
    --payload-name "$payload_name" --app-run "$rendered_app_run" \
    --desktop-file "$desktop" --icon "$png_icon" --output "$appimage" --jobs 2
```

AppRun and desktop metadata are fully rendered title inputs. AppRun must use
`usr/bin/<exe>` and `usr/share/<payload-name>` and preserve user settings/cards
under a writable data directory. The wrapper creates AppDir on the native Linux
filesystem, gives SDL access to its real-ELF assets, rejects Windows binaries,
and binds the ELF after linuxdeploy may rewrite it. A prior payload hash cannot
substitute for that final-byte receipt. Output must be a fresh path; AppDir is
retained for inspection. This wrapper does not qualify gameplay or the artifact.

The wrapper uses versioned upstream URLs and the following official GitHub asset
digests, checked 2026-10-07 UTC with small metadata requests only:

| Tool release | Asset provenance | SHA256 |
|---|---|---|
| linuxdeploy `1-alpha-20251107-1` | [Asset 313839329](https://api.github.com/repos/linuxdeploy/linuxdeploy/releases/assets/313839329) | `c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d` |
| appimagetool `1.9.1` | [Asset 324406736](https://api.github.com/repos/AppImage/appimagetool/releases/assets/324406736) | `ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0` |

These release records are not marked immutable. Every tool fetch/cache use still
checks the pinned SHA256; changed bytes fail verification. The old continuous
pins are not reused merely because a cache exists. Real tool execution and a
native Linux artifact test remain necessary before claiming an AppImage.

## Reusing developer builds

Reuse unchanged artifacts and compiler caches for host/UI-only changes when
the shared local procedure supports them. The retired workflow's
`reuse_cached_emitters` input does not describe a live hosted release path.
Do not change runtime pins to a side branch to obtain a cache hit.

## What players do

| Step | Meaning |
|---|---|
| Install | Extract the compiled release, open the normal launcher and select the original disc. |
| Update | Replace the compiled package while preserving saves, settings and explicit player choices. |
| Retail BIOS | Optional. With no BIOS chosen the game uses OpenBIOS; a player who owns a retail dump selects it in the launcher or settings and it is remembered. A title that requires a retail BIOS prompts for one ([../BIOS_SELECTION.md](../BIOS_SELECTION.md)). |

## Migrating a title that predates this

Follow [../RELEASING_A_TITLE.md](../RELEASING_A_TITLE.md#migrating-a-title)
(the "Migrating a title" section) and use the shared engine tools. Keep title
configuration and hook bodies in the title repository. Older scaffolding and
`tools/migrate_bundled_release.py` can write hosted workflows or un-ignore
`generated/`; those behaviors are obsolete and must not be followed.

## Title checklist

- Authored inputs and a reproducible developer source-build recipe are committed.
- Generated code and original disc/BIOS inputs remain uncommitted.
- `packaging/release.toml` selects the supported shared local release procedure.
- The player package contains optimized compiled code and required runtime
  data/notices. `[overlay_toolchain] ship` stays at its default (`false`), so
  no build tools ship and nothing is compiled on the player's machine.
- Each release artifact is verified and published with its `.sha256` sidecar.
