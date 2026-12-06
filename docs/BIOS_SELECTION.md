# BIOS selection

Player applications ship compiled BIOS code and open the normal launcher Home
screen. The player selects the original game image there. There is no first-run
setup, Generate/Rebuild action, SDK download, or player-side BIOS compilation.

The stable compiled OpenBIOS path is the configured default. Its redistributable
data is bundled as `bios/openbios.bin` with `bios/OpenBIOS.LICENSE`. A fresh
installation needs only the original game image to use this default.

The standard build also contains the compiled SCPH-1001 v2.2 backend. A player
choosing it supplies the matching retail BIOS image in normal Settings. The
runtime validates data against the linked backend's identity. Missing or
unsupported data produces a validation error; it never starts a compiler.
Retail BIOS images are never packaged.

A developer can require retail BIOS with `[runtime] openbios = false`. The
normal launcher remains available; select the required image in Settings before
Play. This does not enable a setup wizard.

Explicit saved choices are retained. An empty selection uses OpenBIOS when
allowed. A fresh installation does not adopt a nearby retail dump automatically.
`--bios` is also an explicit runtime choice.

## Developer builds

Generate and compile before distribution. The shared entry accepts the original
retail BIOS as a developer input:

```
python psxrecomp/tools/title.py build --project-root . --disc ORIGINAL.cue --bios ORIGINAL_SCPH1001.BIN
```

The CMake input is `PSXRECOMP_BIOS_SCPH1001_IMAGE`. Its SHA-256 must match
`bios/SCPH1001.toml` (v2.2, 1995-09-18). The emitter reads the original without
changing it and writes C/stamps in the build tree. Neither retail image data nor
generated C belongs in a player package or source commit.

The common release command accepts the same developer `--bios` input and
compiles both declared backends. OpenBIOS remains first and is selected by
default. BIOS selection never requires the player to rebuild game code.

## Netplay

Peers agree on a BIOS before starting and validate its image identity. The
session selection affects that match only; it does not overwrite the player's
Settings or `bios.cfg` preference. Soft return restores the durable preference.
Preserve these identity and compatibility checks.

## Attribution

OpenBIOS comes from PCSX-Redux under MIT. Its image pin, upstream source and
recipe are in `bios/OpenBIOS.toml`; ship the vendored MIT notice with its data.
Retail BIOS data remains supplied by the player.
