// Alt+Enter goes back to the fullscreen mode the player last had, whichever way
// it was chosen. Runs on SDL's dummy driver, with a stand-in for the exclusive
// display mode the driver does not have.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "psx_sdl.h"
#if defined(PSX_SDL3)
static bool test_closest_mode(SDL_DisplayID, int, int, float, bool, SDL_DisplayMode*) { return true; }
static bool test_set_mode(SDL_Window*, const SDL_DisplayMode*) { return true; }
#define SDL_GetClosestFullscreenDisplayMode test_closest_mode
#define SDL_SetWindowFullscreenMode test_set_mode
#endif
#include "window_fullscreen.h"
#include <cassert>
#include <cstdio>

int main(int, char**) {
    SDL_SetHint("SDL_VIDEO_DRIVER", "dummy");
    SDL_SetHint("SDL_VIDEODRIVER", "dummy");   /* SDL2's name */
    if (SDL_Init(SDL_INIT_VIDEO) != 0) return 1;
    SDL_Window* window = SDL_CreateWindow("Fullscreen toggle", 0, 0, 640, 480, SDL_WINDOW_HIDDEN);
    assert(window);
    PsxWindowFullscreen state;
    const auto set = [&](int mode) { assert(psx_window_fullscreen_set(window, &state, mode) == 0); };
    const auto alt_enter = [&] { set(psx_window_fullscreen_toggled(state)); return state.mode; };

    /* Never fullscreen before: borderless. */
    assert(alt_enter() == 1 && alt_enter() == 0);
    /* Exclusive from the menu, then "Window" there: exclusive again. */
    set(2);
    assert(alt_enter() == 0 && alt_enter() == 2);
    set(0);
    assert(alt_enter() == 2);
    /* Started exclusive, borderless from the menu. */
    set(1);
    assert(alt_enter() == 0 && alt_enter() == 1);
    /* A refused change is not remembered. */
    assert(psx_window_fullscreen_set(window, &state, 3) == -1);
    assert(alt_enter() == 0 && alt_enter() == 1);

    SDL_DestroyWindow(window);
    SDL_Quit();
    std::puts("fullscreen toggle: ok");
    return 0;
}
