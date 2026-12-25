# Windows SDL3 controller discovery

Gregware-p authored the [original change](https://github.com/Gregware-p/psxrecomp/commit/804fb86acf4fef43e920d8eec4a1f85a6076398c)
in [Gregware-p/psxrecomp](https://github.com/Gregware-p/psxrecomp)
and retains Git authorship here. The port applies both hints in
`psx_host_controller_hints()`, behind an opt-in build flag. Game-specific
flags, logging, settings persistence and SIO changes are excluded.

On `fa5e969a`, the SDL hint, startup order and binding tests passed on
Windows (SDL3 and SDL2) and Linux (SDL3). Both Windows SDL3 configurations
reached game entry through the launcher and directly, with a local
timestamp cast in recomp-image-core for Clang. The eight-pad hardware
run was on an earlier game build.
