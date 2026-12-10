# Shared title release tools

Build title releases locally through the shared engine tools, including
`tools/package_title_release.py`, from an exact default-branch engine commit.
The hosted title-release workflow is gone from the default branch; its title
callers were removed or disabled. A disabled caller pinned to an older engine
commit still resolves the workflow at that commit. Keep runtime pins on the
engine's default-branch history.

A player package links the compiled game and only the OpenBIOS backend
(`PSXRECOMP_BIOS_STEMS=OpenBIOS`); the player supplies the original disc.
Overlays come from static AOT units linked into the executable and/or a
staged original-disc AOT cache, which retains its audit checks. The bundled
overlay toolchain (`[overlay_toolchain] ship`) is off by default; when a title
turns it on, the package carries `overlay_toolchain/` and the runtime compiles
further overlays from the player's disc, and a backend for another known
retail BIOS image from the player's dump, at run time
(`docs/BIOS_SELECTION.md`). Generated code stays in the developer build tree;
it is never committed to a title repository.

Regional products can use `package_title_release.py package-existing` with
`[aot] mode = "audited-cache"`. Supply the exact Release build, original-disc
audit attempt and emitter. The builder checks the game ID, byte guards,
configuration tag and every staged native module digest, then runs the normal
payload, native dependency, manifest and extracted-artifact checks. Regional
disc gates and extra payload assertions remain title-owned post-stage hooks.
