/* The renderers a player is offered (psx_renderer_choices.h): the launcher's
 * and the in-game menu's lists leave Software out (recomp-ui skips an empty
 * label) while keeping the engine's renderer ids, and a saved Software or
 * unoffered Vulkan choice runs OpenGL. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "psx_renderer_choices.h"

#include <cassert>
#include <cstring>
#include <initializer_list>

int main() {
    using namespace PSXRecompV4;
    /* Index = engine renderer id: 0 software, 1 OpenGL, 2 Vulkan. */
    assert(kPlayerRendererLabelCount == 3);
    for (const char* const* labels : {kPlayerRendererLabels, kPlayerRendererMenuLabels}) {
        assert(labels[0] && labels[0][0] == '\0');          /* Software: not listed */
        assert(std::strstr(labels[1], "OpenGL") == labels[1]);
        assert(std::strcmp(labels[2], "Vulkan") == 0);
    }
    /* Saved choices. */
    assert(player_saved_renderer(1, false).renderer == 1 && !player_saved_renderer(1, false).fallback);
    assert(player_saved_renderer(2, true).renderer == 2 && !player_saved_renderer(2, true).fallback);
    assert(player_saved_renderer(2, false).renderer == 1 && player_saved_renderer(2, false).fallback);
    const auto software = player_saved_renderer(0, true);
    assert(software.renderer == 1 && software.fallback &&
           std::strstr(software.fallback, "--renderer software"));
    return 0;
}
