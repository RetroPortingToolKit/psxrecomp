#include "controller_input_hints.h"
#include <cstdio>
#include <cstring>

static int failures;

static void check(const char* name, const char* expected) {
    const char* actual = SDL_GetHint(name);
    if (expected ? (!actual || std::strcmp(actual, expected)) : actual != nullptr) {
        std::fprintf(stderr, "%s expected %s, got %s\n", name,
                     expected ? expected : "unset", actual ? actual : "unset");
        ++failures;
    }
}

int main() {
    constexpr auto raw = SDL_HINT_JOYSTICK_RAWINPUT;
    constexpr auto correlate = SDL_HINT_JOYSTICK_RAWINPUT_CORRELATE_XINPUT;
#ifdef PSX_WINDOWS_RAW_MULTITAP
    const char* launcher = "1";
    const char* runtime = "1";
    const char* correlation = "0";
#else
    const char* launcher = nullptr;
    const char* runtime = "0";
    const char* correlation = nullptr;
#endif

    // Check the values SDL will see before opening a physical device.
    psx_controller_input_hints(ControllerInit::Launcher);
    check(raw, launcher);
    check(correlate, correlation);
    psx_controller_input_hints(ControllerInit::Runtime);
    check(raw, runtime);
    check(correlate, correlation);

    // A direct start has no earlier launcher hints.
    SDL_ResetHint(raw);
    SDL_ResetHint(correlate);
    psx_controller_input_hints(ControllerInit::Runtime);
    check(raw, runtime);
    check(correlate, correlation);

    SDL_ResetHint(raw);
    SDL_ResetHint(correlate);
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), raw, "0", true);
    SDL_SetEnvironmentVariable(SDL_GetEnvironment(), correlate, "1", true);
    psx_controller_input_hints(ControllerInit::Launcher);
    check(raw, "0");
    check(correlate, "1");
    psx_controller_input_hints(ControllerInit::Runtime);
    check(raw, "0");
    check(correlate, "1");
    return failures != 0;
}
