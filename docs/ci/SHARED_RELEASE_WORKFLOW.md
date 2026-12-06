# Shared title release tools

Build title releases locally through the shared engine tools, including
`tools/package_title_release.py`, from an exact default-branch engine commit.
The unused hosted title-release workflow and its title callers have been
removed. Keep runtime pins on the engine's default-branch history.

Player packages contain compiled game and BIOS backends. Required retail data
comes from the player's original disc image or BIOS selection in the normal
launcher; generation and compilation stay in the developer build workflow.

Regional products can use `package_title_release.py package-existing` with
`[aot] mode = "audited-cache"`. Supply the exact Release build, original-disc
audit attempt and emitter. The builder checks the game ID, byte guards,
configuration tag and every staged native module digest, then runs the normal
payload, native dependency, manifest and extracted-artifact checks. Regional
disc gates and extra payload assertions remain title-owned post-stage hooks.
