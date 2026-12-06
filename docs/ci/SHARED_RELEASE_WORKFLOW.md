# Shared title release tools

Build title releases locally through the shared engine tools, including
`tools/package_title_release.py`, from an exact default-branch engine commit.
The hosted title-release workflow is gone from the default branch; its title
callers were removed or disabled. A disabled caller pinned to an older engine
commit still resolves the workflow at that commit. Keep runtime pins on the
engine's default-branch history.

A player package links the compiled game and only the OpenBIOS backend
(`PSXRECOMP_BIOS_STEMS=OpenBIOS`); the player supplies the original disc.
Overlays come from static AOT units linked into the executable, a staged
original-disc AOT cache, and/or the bundled overlay toolchain
(`[overlay_toolchain] ship`), which compiles further overlays from the
player's disc at run time.

Regional products can use `package_title_release.py package-existing` with
`[aot] mode = "audited-cache"`. Supply the exact Release build, original-disc
audit attempt and emitter. The builder checks the game ID, byte guards,
configuration tag and every staged native module digest, then runs the normal
payload, native dependency, manifest and extracted-artifact checks. Regional
disc gates and extra payload assertions remain title-owned post-stage hooks.
