#include "mod_plugins.h"
#include "gpu_gl_renderer.h"

static void motion_on(void) { gl_renderer_set_scanout_motion(1); }
static void motion_off(void) { gl_renderer_set_scanout_motion(0); }

PSX_MOD_CONSTRUCTOR(psx_register_builtin_interpolation) {
    (void)psx_mod_register_session_reset_plugin("psx.scanout-motion", motion_off);
    (void)psx_mod_register_activation_plugin("psx.scanout-motion", motion_on);
}
