# Windows SDL3 controller discovery

Gregware-p wrote the [original change](https://github.com/Gregware-p/psxrecomp/commit/804fb86acf4fef43e920d8eec4a1f85a6076398c)
in [Gregware-p/psxrecomp](https://github.com/Gregware-p/psxrecomp)
and remains the Git author of the runtime change here.

The port keeps the early Raw Input and XInput correlation hints in both
startup paths. It exposes them through an off-by-default CMake option
and shares the hint helper with the tests. It leaves out game-specific
build flags, startup logging, controller persistence and SIO changes.

On master at `e59d6f7a`, a Windows SDL3 consumer built with the default
and opt-in policies. Both startup paths reached game entry with the
opt-in build. Both SDL hint tests and the binding snapshot test passed.
The eight-controller hardware result covers the earlier input policy.
