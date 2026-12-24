#pragma once
/* SDL's controller settings, applied before the first SDL gamepad start.
 *
 * The runtime starts SDL's gamepads in two places: before the launcher, or
 * itself when there is no launcher. A pad's identity (name, GUID, driver)
 * depends on the settings in force at that moment, so both places call this
 * first and the pad picked in the launcher is the one the game opens. */
#include "psx_sdl.h"

static inline void psx_host_controller_hints(void)
{
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    /* Prefer SDL's own HIDAPI driver over platform-native so Steam's virtual
     * Xbox controller (injected by Steam Input / Remote Play) is enumerated
     * as a game controller rather than a raw HID device. */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
#if defined(_WIN32) && defined(PSX_SDL3) && defined(PSX_WINDOWS_RAW_MULTITAP)
    /* XInput stops at four pads. Raw Input reports each pad on its own; without
     * the correlation SDL does not tie a pad back to one of the four. */
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT_CORRELATE_XINPUT, "0");
#else
    SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
#endif
    /* SDL3 aliases the SDL2-era PS5 rumble hint to enhanced reports. Enabling
     * it also preserves DualSense rumble on the explicit SDL2 fallback. */
    SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE, "1",
                            SDL_HINT_OVERRIDE);
#ifdef _WIN32
    /* HIDAPI's Xbox driver is off by default on Windows, where Xbox pads are
     * normally read through Raw Input. With that disabled above nothing would
     * claim a physical Xbox pad. Other systems read these pads natively; there
     * the driver opened a Bluetooth pad in XInput mode and got no input from
     * it (issue #1132). */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "1");
#endif
    /* Direct launches also need SDL's opt-in Steam Controller driver. */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1");
}
