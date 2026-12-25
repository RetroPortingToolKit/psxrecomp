/* The controller settings both launch paths apply before SDL starts gamepads
 * (host_controller_hints.h). The Xbox HIDAPI driver is asked for on Windows
 * only. */
#include "host_controller_hints.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void expect(const char *name, const char *want)
{
    const char *got = SDL_GetHint(name);
    if (want ? (!got || strcmp(got, want)) : got != NULL) {
        fprintf(stderr, "FAIL %s: %s, expected %s\n", name, got ? got : "(unset)",
                want ? want : "(unset)");
        failures++;
    }
}

static void check_hints(const char *raw, const char *correlate)
{
    psx_host_controller_hints();
    expect(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    expect(SDL_HINT_JOYSTICK_HIDAPI, "1");
    expect(SDL_HINT_JOYSTICK_RAWINPUT, raw);
#ifdef PSX_SDL3
    expect(SDL_HINT_JOYSTICK_RAWINPUT_CORRELATE_XINPUT, correlate);
#else
    (void)correlate;
#endif
    expect(SDL_HINT_JOYSTICK_HIDAPI_STEAM, "1");
#ifdef _WIN32
    expect(SDL_HINT_JOYSTICK_HIDAPI_XBOX, "1");
#else
    expect(SDL_HINT_JOYSTICK_HIDAPI_XBOX, NULL);
#endif
}

int main(int argc, char **argv)
{
    const char *raw = argc > 1 ? argv[1] : "0";
    const char *correlate = argc > 2 ? argv[2] : NULL;
    check_hints(raw, correlate);
    check_hints(raw, correlate);
    if (failures) return 1;
    puts("PASS: controller settings");
    return 0;
}
