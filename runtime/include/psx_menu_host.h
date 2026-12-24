/* psx_menu_host.h -- the runtime's contract with an in-game menu provider.
 *
 * psxrecomp owns this header. A frontend (recomp-ui, recomp-launcher, or any
 * other) implements PsxMenuProvider; the runtime implements PsxMenuHost. The
 * runtime keeps every policy (pause, live settings, mod changes, disc/tray,
 * netplay session start/exit) on its side, so all providers get the same
 * behaviour. Nothing here is specific to one frontend.
 *
 * Selection: no provider is registered by default, so a title's existing UI
 * (recomp-ui) and its pin are unchanged. A title that wants a provider
 * registers it with psx_menu_set_provider() before the game window opens
 * (for example from a static initializer in the title's own code).
 *
 * Threads: attach/event/is_open/set_open run on the main thread; draw runs on
 * the thread that owns the GL context (host_overlay.h P2) with the window
 * framebuffer bound. PsxMenuHost calls may come from either; the runtime
 * applies them on the main thread at the next frame. */
#ifndef PSX_MENU_HOST_H
#define PSX_MENU_HOST_H

#include "host_overlay.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PSX_MENU_ABI_VERSION 2
/* PsxMenuHost.default_selection is present (appended, ABI-compatible). */
#define PSX_MENU_HOST_HAS_DEFAULT_SELECTION 1
/* PsxMenuHost.state_* (save-state slots) are present (appended). */
#define PSX_MENU_HOST_HAS_SAVE_STATES 1

/* PsxMenuHost.session_* are present (appended, ABI-compatible). */
#define PSX_MENU_HOST_HAS_SESSION 1
/* session_* settings. */
enum {
    PSX_MENU_SESSION_WINDOW_SCALE = 1,    /* 1..4, x 320 pixels wide; windowed only */
    PSX_MENU_SESSION_VOLUME = 2,          /* 0..100 */
    PSX_MENU_SESSION_CONTROLLER_PORT = 3, /* 0: controller 1 in port 1; 1: in port 2 */
    PSX_MENU_SESSION_REINSERT_DISC = 4    /* set to 1: lid cycle with the same disc */
};
/* Restart game (the provider sets it to 1, then asks for
 * PSX_MENU_EXIT_RELAUNCH, which restarts straight into the mounted disc; the
 * 1 makes that restart a cold boot, without the save state or replay the game
 * was started from) and the look rows. A look row edits the player setting
 * the launcher shows for it (settings.toml) and saves every change there.
 * The internal resolution, antialiasing and dithering apply live; a
 * session_set that returns PSX_MENU_SESSION_AT_RESTART was saved and takes
 * effect with the quick restart when the menu closes. */
#define PSX_MENU_HOST_HAS_LOOK_ROWS 1
enum { PSX_MENU_SESSION_RESTART_GAME = 5,
       PSX_MENU_SESSION_INTERNAL_RESOLUTION = 6,  /* 0..6: 1x 2x 3x 4x 5x 6x 8x */
       PSX_MENU_SESSION_PGXP = 7,                 /* 0/1, restart */
       PSX_MENU_SESSION_CRT_FILTER = 8,           /* 0/1, restart */
       PSX_MENU_SESSION_ANTIALIASING = 9,         /* 0 off, 1 FXAA, 2 FXAA HQ */
       PSX_MENU_SESSION_SCANLINES = 10,           /* 0 off, 1 on, restart */
       PSX_MENU_SESSION_SMOOTHING = 11,           /* 0 game, 1 smooth, 2 sharp, restart */
       PSX_MENU_SESSION_TEXTURE_FILTERING = 12,   /* 0 game, 1 nearest, 2 bilinear, 3 xBR, restart */
       PSX_MENU_SESSION_DITHERING = 14 };         /* 0 off, 1 console, 2 fine */
#define PSX_MENU_SESSION_AT_RESTART 2
/* The look rows with the launcher's choices (PsxMenuHost.session_choice,
 * appended). OR PSX_MENU_SESSION_LAUNCHER_CHOICES into a look row's setting
 * for session_get/set/enabled: the value is then the index of one of the
 * launcher's choices for that player setting, in the launcher's order, and
 * session_choice(setting, i) names choice i (NULL past the last). A row
 * whose session_choice(setting, 0) is NULL is on/off (0 off, 1 on). Without
 * the bit a row keeps the fixed lists above. */
#define PSX_MENU_HOST_HAS_LOOK_CHOICES 1
#define PSX_MENU_SESSION_LAUNCHER_CHOICES 0x100
/* PsxMenuHost.setting_* are present (appended, ABI-compatible). The ids are
 * every setting of the launcher's Settings pages (player_settings.h, plus
 * video.fov_scale, video.fast_boot, video.bios_hle, video.low_latency_input,
 * memcard.dir, controller.mouse_sensitivity, controller.mouse_capture) and
 *   video.renderer      software, opengl, vulkan (when the title offers it)
 *   video.vsync         on, immediate, adaptive, vrr
 *   video.fullscreen    0 window, 1 borderless, 2 exclusive
 *   video.window_width  320..7680; 0 from get: fits the display
 *   audio.volume        0..100
 *   hotkeys.fast_forward_speed  1..5 times real time, in tenths
 *   hotkeys.fast_forward_mode   hold, toggle
 * A setting of a controller device is known only when the title offers the
 * device. Environment and command-line overrides still win. */
#define PSX_MENU_HOST_HAS_PLAYER_SETTINGS 1
#define PSX_MENU_SETTING_REFUSED 0    /* unknown, not valid, or not now (netplay) */
#define PSX_MENU_SETTING_LIVE 1       /* saved, in effect from the next frame */
#define PSX_MENU_SETTING_AT_RESTART 2 /* saved for the next start */

/* request_exit */
enum {
    PSX_MENU_EXIT_QUIT = 0,         /* leave the game (netplay: back to the lobby) */
    PSX_MENU_EXIT_TO_FRONTEND = 1,  /* end the session, re-enter the frontend loop in-process */
    PSX_MENU_EXIT_RELAUNCH = 2      /* restart this process with its original arguments */
};

/* video_apply returns PSX_VIDEO_RESTART_* bits (host_overlay.h) plus this one:
 * during a netplay match only presentation applies; the rest waits. */
#define PSX_MENU_RESTART_AFTER_MATCH (1u << 31)

/* The shared launcher C ABI (recomp_launcher.h) that recomp-ui and
 * recomp-launcher both speak for the pre-game launcher. Optional: a provider
 * that uses it gets the same game info, mod catalogue and lobby objects the
 * pre-game launcher gets; one that does not ignores these entries. */
struct RecompLauncherCGameInfo;
struct RecompLauncherCSettings;

typedef struct PsxMenuHost {
    int abi_version;                /* PSX_MENU_ABI_VERSION */
    /* Pause the guest and audio (host_overlay.h P1). Returns 0 when refused
     * (netplay): the menu then stays open without pausing. */
    int  (*set_paused)(int paused);
    int  (*netplay_active)(void);
    /* Video settings: current values, and a live apply (P4) that also saves
     * settings.toml. Returns the restart bits of the fields that wait. */
    void     (*video_get)(PsxHostVideoSettings *out);
    unsigned (*video_apply)(const PsxHostVideoSettings *next);
    /* Mod feature switch (option == NULL, value "true"/"false") or option.
     * Saved to mods/state.toml; returns 1 when it applied live (P5), 0 when it
     * waits for the next start. Refused (0, unsaved) during netplay. */
    int  (*mod_set)(const char *package_id, const char *feature_id,
                    const char *option_id, const char *value);
    /* Reload keybinds.ini / input.ini / config.ini after the menu wrote them. */
    void (*reload_bindings)(void);
    /* PSX_MENU_EXIT_*. Applied on the main thread; the menu is closed and its
     * pause dropped before the session ends. */
    void (*request_exit)(int how);
    /* Disc/tray: the runtime's production tray policy (psx_disc_tray.h),
     * shared with its own disc menu and hotkeys; count is 0 without a
     * multi-disc roster or a policy. insert queues the lid cycle for the main
     * thread: 0 = queued, -1 = no such disc, 3 = refused (netplay). */
    int  (*disc_count)(void);
    int  (*disc_mounted)(void);                 /* 1-based, 0 = none */
    const char *(*disc_path)(int disc_1based);
    int  (*disc_insert)(int disc_1based);
    /* Shared launcher ABI helpers (see above); NULL in builds without it. */
    void     (*launcher_game_info)(struct RecompLauncherCGameInfo *out);
    void     (*launcher_settings_get)(struct RecompLauncherCSettings *out);
    unsigned (*launcher_settings_apply)(const struct RecompLauncherCSettings *next);
    const char *assets_dir;          /* the title's assets folder */
    /* 1 when the runtime chose this provider because the title chose none
     * (the UI library's default provider, recomp_ui_psx_menu.h). Such a
     * provider keeps the title's default presentation: it may decline to
     * attach when it would only add a menu the title did not have. */
    int default_selection;
    /* Save states: the runtime's slots (savestate.h), the same files as its
     * own save-state hotkey menu. slot_count is 0 without save states.
     * available is 0 while save/load is refused (netplay, a title block).
     * info returns 1 when the slot holds a state and sets *mtime (seconds
     * since the Unix epoch); thumb fills w*h ARGB pixels (1 = had one).
     * save/load validate now and queue the request for the main thread
     * (1 = queued, 0 = refused: unavailable, bad slot, or an empty slot to
     * load). The request runs at the guest's next safe boundary, so a
     * provider closes its menu (drops its pause) after asking. */
    int  (*state_slot_count)(void);
    int  (*state_available)(void);
    int  (*state_info)(int slot, long long *mtime);
    int  (*state_thumb)(int slot, unsigned *argb, int w, int h);
    int  (*state_save)(int slot);
    int  (*state_load)(int slot);
    /* Session rows (PSX_MENU_SESSION_*); NULL when the runtime offers none.
     * get returns 0 for a setting the runtime does not have. set queues the
     * change for the main thread and returns 0 when refused. enabled is 0
     * while the setting cannot change (window size in fullscreen, port swap
     * under netplay or a multitap, reinsert without a disc). */
    int  (*session_get)(int setting, int *value_out);
    int  (*session_set)(int setting, int value);
    int  (*session_enabled)(int setting);
    /* The launcher's choices of a look row (PSX_MENU_HOST_HAS_LOOK_CHOICES):
     * the label of choice index, NULL past the last or for an on/off row.
     * The text stays valid for the process. */
    const char *(*session_choice)(int setting, int index);
    /* Player settings by their settings.toml name, "section.key"
     * (PSX_MENU_HOST_HAS_PLAYER_SETTINGS, below). get writes the value as
     * text: the player's choice, or the title's own value when there is none.
     * It returns 1, or 0 for an unknown setting or a buffer that is too small.
     * set and reset return PSX_MENU_SETTING_*; reset removes the player's
     * choice, so the title's own value counts again. Both save settings.toml. */
    int  (*setting_get)(const char *id, char *out, int cap);
    int  (*setting_set)(const char *id, const char *value);
    int  (*setting_reset)(const char *id);
} PsxMenuHost;

typedef struct PsxMenuProvider {
    int abi_version;                /* PSX_MENU_ABI_VERSION */
    const char *name;
    void *ctx;
    /* Once per GL context, with it current. Returns 0 to decline. */
    int  (*attach)(void *ctx, void *sdl_window, void *gl_context, const PsxMenuHost *host);
    /* Every SDL event first; 1 = consumed (the game does not see it). The
     * provider opens itself (its own key/pad binding) from here. */
    int  (*event)(void *ctx, const void *sdl_event);
    int  (*is_open)(void *ctx);
    void (*set_open)(void *ctx, int open);
    /* Draw over the presented frame (P2). */
    void (*draw)(void *ctx, int framebuffer_w, int framebuffer_h);
    /* Before its GL context goes away (session end, rematch), with it current;
     * attach follows for the next context. */
    void (*detach)(void *ctx);
} PsxMenuProvider;

/* Register (or clear, NULL) the in-game menu provider. Main thread, before
 * the game window opens; a provider with another ABI version is refused. */
int  psx_menu_set_provider(const PsxMenuProvider *provider);
const PsxMenuProvider *psx_menu_provider(void);

/* The disc/tray policy publishes itself here (PsxMenuHost disc_* entries). */
typedef struct PsxMenuDiscOps {
    int  (*count)(void);
    int  (*mounted)(void);
    const char *(*path)(int disc_1based);
    int  (*insert)(int disc_1based);
} PsxMenuDiscOps;
void psx_menu_set_disc_ops(const PsxMenuDiscOps *ops);
const PsxMenuDiscOps *psx_menu_disc_ops(void);

#ifdef __cplusplus
}
#endif
#endif
