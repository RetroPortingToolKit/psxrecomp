# Compiled player packages

Use `tools/package_title_release.py`, documented in
[`RELEASING_A_TITLE.md`](../RELEASING_A_TITLE.md). Titles keep release data and
their own hooks, with no private launcher or build pipeline.

Packages contain compiled game and BIOS code, runtime libraries,
redistributable data, mods and required notices. The player selects the original
game image on the normal launcher screen. OpenBIOS data and its MIT notice are
bundled. Retail BIOS data is supplied only when selected or required in Settings.

Setup-host distribution is retired. Never ship a stub that asks the player to
Generate/Rebuild, install an SDK, download compilers, or compile a BIOS. Normal
title builds require compiled game inputs. Packaging refuses developer tools and
source payloads. Playtest packages use the same player-facing contract.

## Source and CI inputs

Commit declarations, seeds, hooks and the recipes/data needed to reproduce
generation from original developer inputs. Generate C and compiled overlay
caches in the build tree; never commit recompiler output, discs, retail BIOS
images or machine-local build paths.

CI must obtain authorized original inputs privately and use the engine's
generation/build/package commands. Workflows relying on committed generated C
or distributing setup SDKs are obsolete. Cut releases from merged defaults and
retain source/dependency identities.

## Contents

- Include compiled game code and precompiled BIOS backends.
- Include pinned OpenBIOS data and its actual MIT notice.
- Attribute runtime libraries, fonts and artwork; fail on unknown components.
- Exclude raw game/retail BIOS images, generated source, user state, compiler
  profiles, emitters, compilers, SDKs and build trees.
- Preserve runtime mods, guarded guest/image writes and content imports.

Build tools belong to the developer workflow outside player packages.

## Hosted workflows and publication

Hosted title-release workflows are retired. The historical
`templates/game-release.yml` is not a source for new title workflows; use the
shared local packager and the title's `packaging/release.toml`.

Retain each verified release artifact's `.sha256` sidecar for publication.
Upload the artifact and its checksum together. Signing, when configured, runs
before final artifact verification; it does not replace source, dependency,
payload or final-byte checks.
