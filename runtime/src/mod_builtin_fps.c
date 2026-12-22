/* The FPS readout as a choice in the Mods tab (default Off). The readout is the
 * one the FPS readout hotkey toggles; this only has it on when a session starts. */
#include "mod_plugins.h"

static void fps_counter_off(void) { psx_mod_set_fps_counter(0); }
static void fps_counter_on(void) { psx_mod_set_fps_counter(1); }

PSX_MOD_CONSTRUCTOR(psx_register_builtin_fps_plugin) {
    (void)psx_mod_register_session_reset_plugin("psx.fps-counter", fps_counter_off);
    (void)psx_mod_register_activation_plugin("psx.fps-counter", fps_counter_on);
}
