# CI helpers and local title releases

Title releases are built locally through the shared framework tools using
`packaging/release.toml`. Start with
[`../RELEASING_A_TITLE.md`](../RELEASING_A_TITLE.md), then
[`BUNDLED_RELEASES.md`](BUNDLED_RELEASES.md) for source-input and payload rules.

## Retired hosted title releases

The hosted title-release workflow is gone from the default branch and its
title callers have been retired. The old
[`templates/game-release.yml`](templates/game-release.yml) remains a historical
reference. Do not copy it into a title repository or use older scaffolding,
`tools/generate_ci` or `tools/migrate_bundled_release.py` to restore that flow.
Their advice to commit generated game C is obsolete: generated output stays
in the developer build tree.

Note: the project scaffolding (`tools/new_project_layout/`),
`tools/ci/check_generated.sh` and the templates in `templates/` still
implement the retired layout in which a title commits `generated/`. They are
due for removal; until then, do not follow them.

The historical template's OS matrix, version-bumping inputs, emitter cache
and configure assertions describe that template, not a currently supported
hosted release service. Keep the actual local release procedure and the
framework's current checks as the authority.

## Shared helpers

These tools remain shared framework mechanisms; titles must not copy them.
Some checks retain assumptions from the historical template, as noted below.

| Script | Role |
|---|---|
| `tools/package_title_release.py` | Supported local title release command; generates artifact checksums and verifies finished artifacts. |
| `tools/ci/check_bios_stamps.sh` | Check the framework's committed BIOS emitter stamps; used by `pr-bios-stamps`. |
| `tools/ci/normalize_version.sh` | Normalize/write `VERSION` and `TAG`; `--next` derives a version from existing tags. |
| `tools/ci/check_boot_exe.sh` | Check agreement between the configured boot-EXE names. |
| `tools/ci/check_generated.sh` | Historical check for tracked generated C; its tracked-output requirement is not source-build guidance. |
| `tools/ci/record_pins.sh` | Log framework, recomp-ui and recomp-net revisions. |
| `tools/ci/verify_pins.sh` | Optional local check against `framework_pins.txt`. |
| `tools/ci/build_emitters.sh` | Build developer-side game/BIOS emitters. |
| `tools/ci/sign_windows.sh` | Sign staged Windows binaries when a certificate is supplied. |
| `tools/package_game_release.sh` | Shared staging/ZIP helper used by developer packaging procedures. |
| `tools/release_stage.py` | Shared staging surface for the mod catalog and compiled overlay cache. |
| `tools/bundle_mingw_dlls.sh` | Resolve imported non-system DLLs beside Windows executables. |
| `cmake/toolchain-macos-osxcross.cmake` | Developer cross-toolchain configuration. |
| `templates/game.gitignore` | Historical title ignores for build outputs and original retail inputs; it leaves `generated/` tracked (retired layout). |

`package_setup_host.sh` / `stage_setup_sdk.sh` are retired setup-host helpers;
they are not a player release procedure. Player packages contain compiled
code. `[overlay_toolchain] ship` in `packaging/release.toml` defaults to
`false`, so by default no build tools ship and nothing is compiled on the
player's machine. A title that sets it to `true` ships `overlay_toolchain/`,
which compiles further overlays from the player's disc and a backend for
another known retail BIOS image from the player's dump
([`../BIOS_SELECTION.md`](../BIOS_SELECTION.md)).

## Title responsibilities

Keep authored game data, hook bodies, mod content, configuration and
`packaging/release.toml` in the title repository. Use engine/shared-library
mechanisms for the launcher, build and packaging. Keep generated output and
original disc/proprietary BIOS inputs out of Git. The normal launcher selects
and validates the original image; leave `PSX_SETUP_WIZARD` at its default
(`OFF`).

For netplay titles, retain the existing `PSX_NETPLAY ON` setting before
`include(runtime.cmake)`; `ENABLE_NETPLAY_IF_PRESENT` alone is too late.

## Windows code signing

Windows 11 **Smart App Control** (on by default on new installs) allows an
executable only if it carries a valid Authenticode signature or its exact
hash already has reputation. Every build is a new hash, so an unsigned
release is blocked outright, with no "run anyway".

When a certificate is configured, the shared packager
(`tools/package_title_release.py`) runs `tools/ci/sign_windows.sh` over the
staged Windows tree before zipping. It signs the game executable and every
DLL (an embedded `toolchain/` pack is left alone) with SHA-256 and an RFC 3161
timestamp, then verifies each signed file.

| Secret / variable | Meaning |
|---|---|
| `WINDOWS_SIGN_PFX_BASE64` | PKCS#12 certificate encoded as base64 (`base64 -w0 cert.pfx`). |
| `WINDOWS_SIGN_PFX` | Path to the `.pfx`, for local use instead of the base64 form. |
| `WINDOWS_SIGN_PFX_PASSWORD` | Certificate password; omit for a passwordless certificate. |
| `WINDOWS_SIGN_TIMESTAMP_URL` | Optional timestamp service; defaults to `http://timestamp.digicert.com`. |
| `WINDOWS_SIGN_DESCRIPTION` | Optional description shown in Windows file properties/UAC. |

**No certificate = no signing, and the package still builds** (the packager
logs that the binaries ship unsigned). A certificate that is present but
fails to sign is fatal. Code signing does not replace the normal artifact
verification or authorize a release upload.

Certificate choice: an OV certificate satisfies Smart App Control at once,
while SmartScreen reputation still builds over downloads. An EV certificate
or Azure Trusted Signing is trusted by both immediately. Trusted Signing
does not hand out a `.pfx`; wiring it means a different signing step, not
this script.

Because the shipped executable **is** the game, the signature covers what
the player runs. The retired setup-host model could not offer that: the
binary players ran was built on their own machine and carried no signature.

## Release checklist

Use [`../RELEASING_A_TITLE.md`](../RELEASING_A_TITLE.md) and
[`BUNDLED_RELEASES.md`](BUNDLED_RELEASES.md#title-checklist).
