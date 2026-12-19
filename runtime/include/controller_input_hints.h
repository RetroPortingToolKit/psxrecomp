#pragma once

#include "psx_sdl.h"

enum class ControllerInit { Launcher, Runtime };

// Apply before the first SDL gamepad scan, including direct starts. Reapply at
// runtime startup in case the launcher tore SDL down. Normal hint priority
// lets the user override either choice through the SDL environment.
static inline void psx_controller_input_hints(ControllerInit phase) {
#if defined(_WIN32) && defined(PSX_SDL3) && defined(PSX_WINDOWS_RAW_MULTITAP)
    (void)phase;
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT_CORRELATE_XINPUT, "0");
#else
    if (phase == ControllerInit::Runtime)
        SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
#endif
}
