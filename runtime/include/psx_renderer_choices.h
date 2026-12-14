// psx_renderer_choices.h - the renderers a player is offered.
//
// The launcher's Renderer list and the in-game menu's are indexed by the
// engine's renderer id (0 software, 1 OpenGL, 2 Vulkan; config_loader.h
// VIDEO_RENDERER_*), and recomp-ui leaves out an entry whose label is empty.
// The software renderer is not a player choice: it is slow, and only the
// hardware renderers are offered. It stays in every build for developers
// (`--renderer software`, game.toml [video] renderer = "software") and as the
// automatic fallback when the hardware renderer cannot start.

#pragma once

namespace PSXRecompV4 {

/* Pre-game launcher labels, then the in-game menu's (same ids). */
inline const char* const kPlayerRendererLabels[] = {"", "OpenGL (Recommended)", "Vulkan"};
inline const char* const kPlayerRendererMenuLabels[] = {"", "OpenGL", "Vulkan"};
inline constexpr int kPlayerRendererLabelCount = 3;

/* The renderer a settings.toml choice (the player's launcher choice) runs.
 * Software from an older launcher, and Vulkan for a title that does not offer
 * it, run OpenGL; `fallback` says which happened (null when none). */
struct PlayerRendererChoice {
    int renderer;
    const char* fallback;
};
inline PlayerRendererChoice player_saved_renderer(int saved, bool vulkan_offered) {
    if (saved == 2 && !vulkan_offered)
        return {1, "settings requested Vulkan, but this game does not offer Vulkan "
                   "in the launcher; using OpenGL."};
    if (saved == 0)
        return {1, "settings requested the software renderer, which is not a player "
                   "choice; using OpenGL (developers: --renderer software)."};
    return {saved, nullptr};
}

} // namespace PSXRecompV4
