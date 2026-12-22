#include "host_keymap.h"
#include "psx_sdl.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

static void check(int cond, const char *what) {
    if (!cond) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static int mod_ctrl(void) { return (int)KMOD_CTRL; }
static int mod_alt(void) { return (int)KMOD_ALT; }

int main(int argc, char **argv) {
    uint8_t keys[SDL_NUM_SCANCODES];
    char label[32];
    const char *cfg = "host_keymap_test.ini";
    FILE *f;
    (void)argc;
    (void)argv;

    memset(keys, 0, sizeof(keys));
    host_keymap_load(NULL);
    check(host_keymap_match(HOST_KEYMAP_QUICK_SAVE, (int)SDLK_F5, 0),
          "F5 quick saves by default");
    check(!host_keymap_match(HOST_KEYMAP_QUICK_SAVE, (int)SDLK_F5, KMOD_LSHIFT),
          "Shift+F5 cannot overwrite the quick save");
    check(host_keymap_match(HOST_KEYMAP_QUICK_LOAD, (int)SDLK_F5, KMOD_LSHIFT) &&
          host_keymap_match(HOST_KEYMAP_QUICK_LOAD, (int)SDLK_F5, KMOD_RSHIFT),
          "either Shift+F5 quick loads");
    check(!host_keymap_match(HOST_KEYMAP_QUICK_LOAD, (int)SDLK_F5, 0),
          "plain F5 cannot load");
    check(host_keymap_match(HOST_KEYMAP_ANALOG_MODE, (int)SDLK_F3, 0),
          "Analog button defaults to F3");
    check(host_keymap_match(HOST_KEYMAP_OPEN_LAUNCHER, (int)SDLK_l, mod_ctrl()),
          "menu primary matches recomp-ui Ctrl+L default");
    check(host_keymap_match(HOST_KEYMAP_OPEN_LAUNCHER, (int)SDLK_F10, 0),
          "menu also accepts F10");
    check(host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_RETURN, mod_alt()),
          "default fullscreen includes Alt+Return");
    check(host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_f, mod_ctrl()),
          "default fullscreen includes Ctrl+F");
    /* A real key event carries only one side's modifier bit. */
    check(host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_f, (int)KMOD_LCTRL),
          "Ctrl+F matches a left-Ctrl-only press");
    check(host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_RETURN, (int)KMOD_RALT),
          "Alt+Return matches a right-Alt-only press");
    check(host_keymap_match(HOST_KEYMAP_CAPTURE_MARK, (int)SDLK_m, (int)KMOD_LCTRL),
          "default capture mark is Ctrl+M");
    check(!host_keymap_match(HOST_KEYMAP_CAPTURE_MARK, (int)SDLK_m, 0),
          "plain M does not trigger the capture mark");
    check(host_keymap_match(HOST_KEYMAP_SWAP_CONTROLLER_PORTS, (int)SDLK_F6,
                            (int)KMOD_LCTRL),
          "default port swap is Ctrl+F6");
    check(!host_keymap_match(HOST_KEYMAP_SWAP_CONTROLLER_PORTS, (int)SDLK_F6, 0) &&
          host_keymap_match(HOST_KEYMAP_SCANLINES, (int)SDLK_F6, 0) &&
          !host_keymap_match(HOST_KEYMAP_SCANLINES, (int)SDLK_F6, (int)KMOD_LCTRL),
          "plain F6 stays scanlines and does not swap ports");
    keys[SDL_SCANCODE_TAB] = 1;
    check(host_keymap_down(HOST_KEYMAP_TURBO, keys, 0),
          "default turbo is held by Tab");
    keys[SDL_SCANCODE_TAB] = 0;
    check(host_keymap_match(HOST_KEYMAP_VOLUME_UP, (int)SDLK_KP_PLUS, 0),
          "default volume up is keypad plus");
    check(host_keymap_match(HOST_KEYMAP_VOLUME_DOWN, (int)SDLK_KP_MINUS, 0),
          "default volume down is keypad minus");
    check(host_keymap_match(HOST_KEYMAP_DISPLAY_PERF, (int)SDLK_f, 0),
          "default display perf is F");
    check(host_keymap_match_event(HOST_KEYMAP_DISPLAY_PERF,
                                  (int)SDLK_UNKNOWN,
                                  (int)SDL_SCANCODE_F, 0),
          "default display perf accepts its physical scancode");

    check(host_keymap_match(HOST_KEYMAP_MOUSE_CAPTURE, SDLK_F10, KMOD_LCTRL),
          "native Mouse capture uses Ctrl+F10");
    check(!host_keymap_match(HOST_KEYMAP_MOUSE_CAPTURE, SDLK_F10, 0),
          "plain F10 remains the launcher hotkey");
    {
        int bound = 0;
        for (int sc = 1; sc < SDL_NUM_SCANCODES; ++sc)
            bound |= host_keymap_match_event(HOST_KEYMAP_HD_TEXTURE_PREVIEW,
                                             (int)SDLK_UNKNOWN, sc, 0);
        check(!bound, "HD texture preview has no default key");
    }
    f = fopen(cfg, "wb");
    check(f != NULL, "create temporary config.ini");
    if (!f) return 1;
    fputs("[KeyMap]\n"
          "Fullscreen = F11\n"
          "Turbo = Q\n"
          "VolumeUp = Up\n"
          "VolumeDown = Down\n"
          "DisplayPerf = F10\n"
          "OpenLauncher = Ctrl+O\n"
          "QuickSave = Ctrl+F3\n"
          "QuickLoad = F4\n"
          "MouseCapture = Ctrl+M\n"
          "HdTexturePreview = ]\n",
          f);
    fclose(f);

    host_keymap_load(cfg);
    check(host_keymap_match_event(HOST_KEYMAP_QUICK_SAVE, SDLK_UNKNOWN,
                                  SDL_SCANCODE_F3, KMOD_RCTRL),
          "quick save rebind accepts physical scancode and one-sided Ctrl");
    check(host_keymap_match(HOST_KEYMAP_QUICK_LOAD, SDLK_F4, 0) &&
          !host_keymap_match(HOST_KEYMAP_QUICK_SAVE, SDLK_F5, 0) &&
          !host_keymap_match(HOST_KEYMAP_QUICK_LOAD, SDLK_F5, KMOD_SHIFT),
          "quick rebinds replace both defaults");
    check(host_keymap_match(HOST_KEYMAP_OPEN_LAUNCHER, (int)SDLK_o, mod_ctrl()),
          "menu accepts its rebind");
    check(!host_keymap_match(HOST_KEYMAP_OPEN_LAUNCHER, (int)SDLK_F10, 0),
          "menu rebind removes the default alias");
    check(!host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_f, mod_ctrl()),
          "fullscreen rebind disables Ctrl+F fallback");
    check(host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_F11, 0),
          "fullscreen rebind uses F11");
    memset(keys, 0, sizeof(keys));
    keys[SDL_SCANCODE_TAB] = 1;
    check(!host_keymap_down(HOST_KEYMAP_TURBO, keys, 0),
          "turbo rebind disables Tab fallback");
    keys[SDL_SCANCODE_TAB] = 0;
    keys[SDL_SCANCODE_Q] = 1;
    check(host_keymap_down(HOST_KEYMAP_TURBO, keys, 0),
          "turbo rebind uses Q");
    check(host_keymap_match(HOST_KEYMAP_VOLUME_UP, (int)SDLK_UP, 0),
          "volume up rebind uses Up");
    check(host_keymap_match(HOST_KEYMAP_VOLUME_DOWN, (int)SDLK_DOWN, 0),
          "volume down rebind uses Down");
    check(!host_keymap_match(HOST_KEYMAP_DISPLAY_PERF, (int)SDLK_f, 0),
          "display perf rebind disables F fallback");
    check(!host_keymap_match_event(HOST_KEYMAP_DISPLAY_PERF,
                                   (int)SDLK_UNKNOWN,
                                   (int)SDL_SCANCODE_F, 0),
          "display perf rebind disables the old F scancode");
    check(host_keymap_match(HOST_KEYMAP_DISPLAY_PERF, (int)SDLK_F10, 0),
          "display perf rebind uses F10");
    check(host_keymap_match_event(HOST_KEYMAP_DISPLAY_PERF,
                                  (int)SDLK_UNKNOWN,
                                  (int)SDL_SCANCODE_F10, 0),
          "display perf rebind accepts the F10 scancode");
    check(host_keymap_match(HOST_KEYMAP_MOUSE_CAPTURE, (int)SDLK_m, mod_ctrl()) &&
          !host_keymap_match(HOST_KEYMAP_MOUSE_CAPTURE, (int)SDLK_F10, 0),
          "mouse capture rebind uses Ctrl+M and drops F10");

    check(host_keymap_match_event(HOST_KEYMAP_HD_TEXTURE_PREVIEW, (int)SDLK_UNKNOWN,
                                  (int)SDL_SCANCODE_RIGHTBRACKET, 0) &&
          !host_keymap_match_event(HOST_KEYMAP_HD_TEXTURE_PREVIEW, (int)SDLK_UNKNOWN,
                                   (int)SDL_SCANCODE_RIGHTBRACKET, KMOD_LCTRL),
          "HD texture preview takes its key from config.ini");

    f = fopen(cfg, "wb");
    check(f != NULL, "create temporary explicit-unbind config.ini");
    if (!f) return 1;
    fputs("[KeyMap]\n"
          "SaveStateMenu = None\n"
          "OpenLauncher = None\n"
          "QuickSave = None\n"
          "QuickLoad = None\n",
          f);
    fclose(f);

    host_keymap_load(cfg);
    check(!host_keymap_match(HOST_KEYMAP_QUICK_SAVE, SDLK_F5, 0) &&
          !host_keymap_match(HOST_KEYMAP_QUICK_LOAD, SDLK_F5, KMOD_SHIFT),
          "quick actions can both be explicitly unbound");
    check(!host_keymap_match_event(HOST_KEYMAP_SAVE_STATE_MENU,
                                   (int)SDLK_UNKNOWN,
                                   (int)SDL_SCANCODE_F7, 0),
          "explicit save-state-menu unbind disables F7");
    check(host_keymap_label(HOST_KEYMAP_SAVE_STATE_MENU, label,
                            sizeof(label))[0] == 0,
          "explicit save-state-menu unbind has no fallback label");
    check(!host_keymap_match(HOST_KEYMAP_OPEN_LAUNCHER, (int)SDLK_l, mod_ctrl()) &&
          !host_keymap_match(HOST_KEYMAP_OPEN_LAUNCHER, (int)SDLK_F10, 0),
          "explicit menu unbind removes both defaults");
    check(host_keymap_match(HOST_KEYMAP_FULLSCREEN, (int)SDLK_RETURN,
                            mod_alt()),
          "missing fullscreen line still keeps default after explicit unbind");

    remove(cfg);
    if (failures) {
        fprintf(stderr, "host_keymap_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("PASS: host keymap defaults and rebinds\n");
    return 0;
}
