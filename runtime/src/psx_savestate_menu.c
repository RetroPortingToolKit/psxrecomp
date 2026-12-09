/* psx_savestate_menu.c - PSX adapter over recomp-ui's shared save-state
 * browser (recomp_state_browser.h). The browser draws and navigates; the
 * runtime keeps the slot files (savestate.h), the submit rules and the safe
 * boundary (main.cpp savestate_submit_slot), the pause loop and the keys. */

#include "psx_savestate_menu.h"

#include "host_keymap.h"
#include "savestate.h"

#include <stdio.h>
#include <string.h>

static int (*s_submit)(int slot, int save);
static void (*s_closed)(int reason);

void psx_savestate_menu_set_handlers(int (*submit)(int slot, int save),
                                     void (*closed)(int reason))
{
    s_submit = submit;
    s_closed = closed;
}

#if defined(PSX_HAS_STATE_BROWSER)

#include "recomp_state_browser.h"

typedef char psx_ssm_action_values_match[
    ((int)PSX_SAVESTATE_MENU_PREV == (int)RECOMP_STATE_BROWSER_PREV &&
     (int)PSX_SAVESTATE_MENU_NEXT == (int)RECOMP_STATE_BROWSER_NEXT &&
     (int)PSX_SAVESTATE_MENU_LOAD == (int)RECOMP_STATE_BROWSER_LOAD &&
     (int)PSX_SAVESTATE_MENU_SAVE == (int)RECOMP_STATE_BROWSER_SAVE &&
     (int)PSX_SAVESTATE_MENU_BACK == (int)RECOMP_STATE_BROWSER_BACK &&
     PSX_SAVESTATE_MENU_HELD_TOGGLE == (unsigned)RECOMP_STATE_BROWSER_HELD_TOGGLE &&
     (int)PSX_SAVESTATE_MENU_CLOSED_REQUESTED == (int)RECOMP_STATE_BROWSER_CLOSED_REQUESTED &&
     (int)PSX_SAVESTATE_MENU_CLOSED_HOST == (int)RECOMP_STATE_BROWSER_CLOSED_HOST) ? 1 : -1];

static RecompStateBrowser *s_browser;

static int slot_info(void *context, int slot, RecompStateBrowserSlotInfo *out)
{
    int64_t mtime = 0;
    int disc;
    (void)context;
    if (savestate_slot_mtime(slot, &mtime)) {
        out->occupied = 1;
        out->saved_unix = mtime;
    }
    /* A state another disc of the set left here: loading it mounts that disc,
     * so the row says which one. */
    disc = savestate_slot_disc(slot);
    if (disc >= 1 && disc != savestate_disc_scope())
        snprintf(out->detail, sizeof(out->detail), "DISC %d", disc);
    return 1;
}

static int read_thumbnail(void *context, int slot, uint32_t *argb, int w, int h)
{
    (void)context;
    return savestate_read_thumb(slot, argb, w, h);
}

static int request(void *context, int slot, RecompStateBrowserOp op)
{
    (void)context;
    return s_submit ? s_submit(slot, op == RECOMP_STATE_BROWSER_OP_SAVE) : 0;
}

static void closed(void *context, RecompStateBrowserCloseReason reason)
{
    (void)context;
    if (s_closed) s_closed((int)reason);
}

static const RecompStateBrowserHint kHints[] = {
    {RECOMP_STATE_BROWSER_GLYPH_DPAD, NULL, "SLOT", RECOMP_STATE_BROWSER_ACTION_NONE},
    {RECOMP_STATE_BROWSER_GLYPH_CROSS, NULL, "LOAD", RECOMP_STATE_BROWSER_LOAD},
    {RECOMP_STATE_BROWSER_GLYPH_SQUARE, NULL, "SAVE", RECOMP_STATE_BROWSER_SAVE},
    {RECOMP_STATE_BROWSER_GLYPH_CIRCLE, NULL, "BACK", RECOMP_STATE_BROWSER_BACK},
};

static RecompStateBrowser *browser(void)
{
    if (!s_browser) {
        RecompStateBrowserConfig c;
        memset(&c, 0, sizeof(c));
        c.api_version = RECOMP_STATE_BROWSER_API_VERSION;
        c.slot_count = SAVESTATE_SLOTS;
        c.thumb_width = SAVESTATE_THUMB_W;
        c.thumb_height = SAVESTATE_THUMB_H;
        c.hints = kHints;
        c.hint_count = sizeof(kHints) / sizeof(kHints[0]);
        c.footer_text = "KEYS: ARROWS SLOT  ENTER/L LOAD  SHIFT+ENTER/S SAVE  ESC BACK";
        c.callbacks.slot_info = slot_info;
        c.callbacks.read_thumbnail = read_thumbnail;
        c.callbacks.request = request;
        c.callbacks.closed = closed;
        s_browser = recomp_state_browser_create(&c);
        if (!s_browser)
            fprintf(stderr, "psxrecomp: save-state browser could not be created\n");
    }
    return s_browser;
}

int psx_savestate_menu_available(void) { return browser() != NULL; }

int psx_savestate_menu_open(void)
{
    char key[32];
    RecompStateBrowser *b = browser();
    if (!b) return 0;
    host_keymap_label(HOST_KEYMAP_SAVE_STATE_MENU, key, sizeof(key));
    recomp_state_browser_set_open_key_label(b, key);
    recomp_state_browser_open(b);
    return 1;
}

void psx_savestate_menu_close(void)
{
    if (s_browser) recomp_state_browser_close(s_browser);
}

int psx_savestate_menu_is_open(void)
{
    return s_browser && recomp_state_browser_is_open(s_browser);
}

void psx_savestate_menu_press(int action)
{
    if (s_browser) (void)recomp_state_browser_press(s_browser, (RecompStateBrowserAction)action);
}

void psx_savestate_menu_select_slot(int slot)
{
    if (s_browser) (void)recomp_state_browser_select_slot(s_browser, slot);
}

void psx_savestate_menu_poll(unsigned held_mask, uint32_t now_ms)
{
    if (s_browser) recomp_state_browser_poll(s_browser, held_mask, now_ms);
}

void psx_savestate_menu_set_unavailable(const char *reason)
{
    RecompStateBrowser *b = browser();
    if (b) recomp_state_browser_set_unavailable(b, reason);
}

void psx_savestate_menu_get_state(int *open, int *selected_slot, int *unavailable)
{
    if (open) *open = psx_savestate_menu_is_open();
    if (selected_slot) *selected_slot = s_browser ? recomp_state_browser_selected_slot(s_browser) : 0;
    if (unavailable)
        *unavailable = s_browser && recomp_state_browser_unavailable(s_browser) != NULL;
}

void psx_savestate_menu_note_slots_changed(void)
{
    if (s_browser) recomp_state_browser_invalidate(s_browser);
}

int psx_savestate_menu_needs_present(void)
{
    return psx_savestate_menu_is_open();
}

int psx_savestate_menu_overlay_image(const uint32_t **pixels, int *w, int *h)
{
    const uint32_t *panel = s_browser ? recomp_state_browser_image(s_browser, w, h) : NULL;
    if (pixels) *pixels = panel;
    if (!panel) {
        if (w) *w = 0;
        if (h) *h = 0;
        return 0;
    }
    return 1;
}

#else /* !PSX_HAS_STATE_BROWSER: a build without recomp-ui has no browser. */

int psx_savestate_menu_available(void) { return 0; }
int psx_savestate_menu_open(void) { return 0; }
void psx_savestate_menu_close(void) {}
int psx_savestate_menu_is_open(void) { return 0; }
void psx_savestate_menu_press(int action) { (void)action; }
void psx_savestate_menu_select_slot(int slot) { (void)slot; }
void psx_savestate_menu_poll(unsigned held_mask, uint32_t now_ms)
{
    (void)held_mask;
    (void)now_ms;
}
void psx_savestate_menu_set_unavailable(const char *reason) { (void)reason; }
void psx_savestate_menu_get_state(int *open, int *selected_slot, int *unavailable)
{
    if (open) *open = 0;
    if (selected_slot) *selected_slot = 0;
    if (unavailable) *unavailable = 0;
}
void psx_savestate_menu_note_slots_changed(void) {}
int psx_savestate_menu_needs_present(void) { return 0; }
int psx_savestate_menu_overlay_image(const uint32_t **pixels, int *w, int *h)
{
    if (pixels) *pixels = NULL;
    if (w) *w = 0;
    if (h) *h = 0;
    return 0;
}

#endif
