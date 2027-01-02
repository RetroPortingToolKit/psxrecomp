#pragma once
#include <stdint.h>
#include "psx_sdl.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * psx_keybinds — configurable KEYBOARD -> PlayStation DualShock keybinds.
 *
 * INI-driven, generated next to the exe as `keybinds.ini` on first run. Covers
 * every DualShock input: the D-pad, the four face buttons (Cross/Circle/
 * Square/Triangle), the shoulders (L1/L2/R1/R2), Start/Select, the stick
 * clicks (L3/R3), and — for the keyboard analog path — the left and right
 * analog-stick directions. Each input maps to one SDL_Scancode; "None"
 * (SDL_SCANCODE_UNKNOWN) leaves it unbound.
 *
 * This is the KEYBOARD map only. Game-controller (gamepad) button mapping is a
 * separate concern handled by input.ini (see main.cpp load_input_config).
 *
 * Up to PSXKB_MAX_PLAYERS keyboard players (P1..P5). Every player ships with the
 * same default keyboard map (the framework's historical P1 layout); "Reset to
 * Defaults" restores that map for any slot. Simultaneous multi-keyboard play
 * still needs distinct binds per slot — only one physical keyboard.
 *
 * The launcher's Controls page edits these live through the rebind API below
 * (get/set/reset/save) and persists to the same keybinds.ini; the runtime
 * re-reads the file at startup via psx_keybinds_init.
 */

#define PSXKB_MAX_PLAYERS 5

/* Shared pseudo-scancodes for INI Mouse1..Mouse5. Keep them outside SDL's
 * keyboard array and check them before indexing it. Mouse3 is right. */
#define PSXKB_MOUSE_SC_BASE 512
#define PSXKB_MOUSE_SC(btn) ((SDL_Scancode)(PSXKB_MOUSE_SC_BASE + (btn)))
#define PSXKB_IS_MOUSE_SC(sc) \
    ((int)(sc) > PSXKB_MOUSE_SC_BASE && (int)(sc) <= PSXKB_MOUSE_SC_BASE + 5)

/* Button indices — stable order, matches the order keybinds.ini writes and the
 * order the launcher's rebind chips are laid out. Keep in sync with kButtons[]
 * in psx_keybinds.c. */
enum PsxKeybindButton {
    PSX_KB_UP = 0, PSX_KB_DOWN, PSX_KB_LEFT, PSX_KB_RIGHT,
    PSX_KB_CROSS, PSX_KB_CIRCLE, PSX_KB_SQUARE, PSX_KB_TRIANGLE,
    PSX_KB_L1, PSX_KB_R1, PSX_KB_L2, PSX_KB_R2,
    PSX_KB_L3, PSX_KB_R3,
    PSX_KB_START, PSX_KB_SELECT,
    PSX_KB_LS_UP, PSX_KB_LS_DOWN, PSX_KB_LS_LEFT, PSX_KB_LS_RIGHT,
    PSX_KB_RS_UP, PSX_KB_RS_DOWN, PSX_KB_RS_LEFT, PSX_KB_RS_RIGHT,
    PSX_KB_COUNT
};

typedef struct {
    SDL_Scancode up, down, left, right;
    SDL_Scancode cross, circle, square, triangle;
    SDL_Scancode l1, r1, l2, r2;
    SDL_Scancode l3, r3;
    SDL_Scancode start, select;
    SDL_Scancode ls_up, ls_down, ls_left, ls_right;   /* left analog stick */
    SDL_Scancode rs_up, rs_down, rs_left, rs_right;   /* right analog stick */
} PsxPlayerBinds;

typedef struct {
    PsxPlayerBinds player[PSXKB_MAX_PLAYERS]; /* [0]=P1 .. [4]=P5 */
} PsxKeyBinds;

/* Initialize from <exe_dir>/keybinds.ini. Generates a default file if one does
 * not exist. exe_path may be NULL/argv[0]/the exe directory itself — the .ini is
 * placed in that file's directory (or the path itself when it is an existing
 * directory or ends in a path separator). Executable names need no extension. */
void psx_keybinds_init(const char *exe_path);

/* Read-only view of the current bindings. */
const PsxKeyBinds *psx_keybinds_get(void);
/* Trusted title mod's temporary sampling profile. Does not edit or save the
 * user's primary/alternate bindings. Cleared at each session boundary. */
int psx_keybinds_set_session_player(int player, const PsxPlayerBinds *profile);
void psx_keybinds_clear_session_players(void);

/* Local slots routed to the keyboard (bit 0 = P1). The keys and mouse buttons
 * they bind belong to them: another slot's keyboard overlay no longer reads
 * those sources. Sources no keyboard slot binds stay available to every slot.
 * Sampling policy only; saved bindings never change. Zero clears it. */
void psx_keybinds_set_keyboard_owners(uint32_t players);

/* Runtime-owned host controls consumed by optional local input capture.
 * Suppression is per source/player, before PSX folding, and lasts through
 * release. It never clears a merged PSX button held by another source. */
void psx_keybinds_suppress_control(int player, SDL_Scancode sc);
void psx_keybinds_release_control(int player, SDL_Scancode sc);
int psx_keybinds_control_suppressed(int player, SDL_Scancode sc);
/* Host hotkey polling gets a keyboard view excluding consumed P1 sources.
 * The original SDL state and other players' PSX folds remain unchanged. */
void psx_keybinds_host_keys(const uint8_t *keys, uint8_t out[SDL_NUM_SCANCODES]);

/* ── Runtime read helpers (keyboard -> PSX pad), player is 1..PSXKB_MAX_PLAYERS */

/* Build the 16-bit ACTIVE-LOW PSX button word for `player` from the SDL
 * keyboard state (bits per the standard PSX pad word; unbound inputs never
 * assert). Returns 0xFFFF (all released) if `keys` is NULL or player is out of
 * range. AND this into the pad word (an unpressed source leaves bits high). */
uint16_t psx_keybinds_pad_word(const uint8_t *keys, int player);

/* Fill analog-stick bytes (0x80 centred): out[0]=LX, out[1]=LY, out[2]=RX,
 * out[3]=RY, from the player's stick-direction binds. A bound direction held
 * drives that axis to the extreme (0x00 / 0xFF). Untouched axes stay centred.
 * Only overwrites axes that have a live bound press, so callers can pre-seed. */
void psx_keybinds_sticks(const uint8_t *keys, int player, uint8_t out[4]);

/* True if any of the player's D-pad direction binds is currently held (used by
 * the hybrid pad-mode auto-switch: a D-pad press flips the pad to digital). */
int psx_keybinds_dpad_active(const uint8_t *keys, int player);

/* ── Rebind API (launcher Controls page) ──────────────────────────────────── */
/* Buttons are indexed 0..PSX_KB_COUNT-1 (see PsxKeybindButton). Scancodes, not
 * keycodes (keybinds.ini stores SDL scancode names). Players are 1-based. */
int          psx_keybinds_button_count(void);
const char  *psx_keybinds_button_name(int button);          /* "up".."rs_right" */
const char  *psx_keybinds_button_label(int button);         /* pretty, e.g. "Cross" */
SDL_Scancode psx_keybinds_get_button(int player, int button);
void         psx_keybinds_set_button(int player, int button, SDL_Scancode sc);
/* Alternate (secondary) binding per control: both the primary and the alt
 * assert the input (e.g. cross = X, Mouse1). Stored in keybinds.ini as a
 * comma-separated second name; SDL_SCANCODE_UNKNOWN = no alt. */
SDL_Scancode psx_keybinds_get_button_alt(int player, int button);
void         psx_keybinds_set_button_alt(int player, int button, SDL_Scancode sc);
/* Reset one player's bindings to the shared built-in primary defaults and
 * clear that player's alternate bindings. */
void         psx_keybinds_reset_player(int player);
/* Persist the current bindings to keybinds.ini (path resolved by
 * psx_keybinds_init; call that first). */
void         psx_keybinds_save(void);

/* ── GunCon controls (PS1B-305) ────────────────────────────────────────────── */
/* The light-gun seat's host controls, in keybinds.ini [guncon]. The pointer
 * aims; these press the gun's trigger and its side buttons A (left side) and
 * B (right side). no_light holds "no light" (aim off-screen, e.g. to reload);
 * offscreen_shot holds no light and the trigger together (RE Survivor walks
 * on it). Each control has a primary and an optional alt binding, keys or
 * Mouse1..5, like the pad binds. A file without [guncon] keeps the defaults:
 * trigger = Mouse1; a = Mouse3 (right button), A; b = Mouse2 (middle), D;
 * no_light = Mouse4; offscreen_shot = W. */
enum PsxGunconControl {
    PSX_GC_TRIGGER = 0, PSX_GC_A, PSX_GC_B, PSX_GC_NO_LIGHT, PSX_GC_OFFSCREEN_SHOT,
    PSX_GC_COUNT
};
/* 1 while the control's primary or alt binding is held. */
int          psx_keybinds_guncon_held(const uint8_t *keys, int control);
/* The control's primary (alt == 0) or alt binding; UNKNOWN when unbound. */
SDL_Scancode psx_keybinds_guncon_get(int control, int alt);
const char  *psx_keybinds_guncon_name(int control);        /* ini key */

#ifdef __cplusplus
}
#endif
