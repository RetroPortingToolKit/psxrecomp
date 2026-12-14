#ifndef PSX_SAVESTATE_MENU_H
#define PSX_SAVESTATE_MENU_H

/* psx_savestate_menu -- the F7 save-state browser. The browser itself is
 * recomp-ui's shared component (recomp_state_browser.h); this is the PSX
 * adapter: slot metadata and thumbnails from savestate.h, Save/Load through
 * the runtime's own submit rules, and the names the renderers, OSD and debug
 * server already use. Built without the shared browser (no recomp-ui in a
 * PSX_RECOMP_UI=OFF build), psx_savestate_menu_available() is 0 and the
 * browser never opens. */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Actions and held bits, the same values as RecompStateBrowserAction and its
 * held mask. */
enum {
    PSX_SAVESTATE_MENU_PREV = 0,
    PSX_SAVESTATE_MENU_NEXT = 1,
    PSX_SAVESTATE_MENU_LOAD = 2,
    PSX_SAVESTATE_MENU_SAVE = 3,
    PSX_SAVESTATE_MENU_BACK = 4
};
#define PSX_SAVESTATE_MENU_HELD(action) (1u << (action))
#define PSX_SAVESTATE_MENU_HELD_TOGGLE  (1u << 5)

/* Closed callback reasons (RecompStateBrowserCloseReason). */
enum {
    PSX_SAVESTATE_MENU_CLOSED_BACK = 0,
    PSX_SAVESTATE_MENU_CLOSED_REQUESTED = 1,
    PSX_SAVESTATE_MENU_CLOSED_HOST = 2
};

/* The runtime's handlers, set once before the menu is used (main thread).
 * submit: validate and queue a save (save=1) or load of slot; 1 = accepted.
 * closed: the browser closed. */
void psx_savestate_menu_set_handlers(int (*submit)(int slot, int save),
                                     void (*closed)(int reason));

int  psx_savestate_menu_available(void);
/* Returns 1 when open (or already open), 0 without the shared browser. */
int  psx_savestate_menu_open(void);
void psx_savestate_menu_close(void);
int  psx_savestate_menu_is_open(void);
void psx_savestate_menu_press(int action);
void psx_savestate_menu_select_slot(int slot);
void psx_savestate_menu_poll(unsigned held_mask, uint32_t now_ms);

/* A visible mode/ownership restriction; NULL clears it. */
void psx_savestate_menu_set_unavailable(const char *reason);
void psx_savestate_menu_get_state(int *open, int *selected_slot, int *unavailable);
void psx_savestate_menu_note_slots_changed(void);
int  psx_savestate_menu_needs_present(void);
int  psx_savestate_menu_overlay_image(const uint32_t **pixels, int *w, int *h);

#ifdef __cplusplus
}
#endif

#endif /* PSX_SAVESTATE_MENU_H */
