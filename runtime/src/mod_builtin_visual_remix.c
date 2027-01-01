/*
 * Framework-owned Visual Remix presentation mod (docs/VISUAL_REMIX.md).
 *
 * Built only with PSX_ENABLE_VISUAL_REMIX. Registration alone changes
 * nothing: the adapter stays inert until a player enables a data-only package
 * whose manifest names this plugin, and the package's own root is the only
 * place it reads from. An executable without this file refuses such a package
 * before launch, like any other plugin it does not contain.
 */
#include "mod_plugins.h"
#include "psx_remix.h"

static void builtin_visual_remix_activate(void) {
    char root[4096] = "";
    char game_id[128] = "";
    (void)psx_mod_current_game_id(game_id, sizeof game_id);
    /* An unresolved root is passed on empty: the adapter reports it. */
    (void)psx_mod_current_package_root(root, sizeof root);
    (void)psx_remix_activate_package(game_id, game_id, root, NULL, 0);
}

/* Before every plan activates, including plans without this plugin. */
static void builtin_visual_remix_reset(void) {
    psx_remix_shutdown();
}

PSX_MOD_CONSTRUCTOR(psx_register_builtin_visual_remix_plugin) {
    (void)psx_mod_register_activation_plugin(PSX_REMIX_PLUGIN_ID,
                                             builtin_visual_remix_activate);
    (void)psx_mod_register_session_reset_plugin(PSX_REMIX_PLUGIN_ID,
                                                builtin_visual_remix_reset);
}
