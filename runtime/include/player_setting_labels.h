/* player_setting_labels.h -- the names the launcher's Settings pages and the
 * in-game menu show for the choices of a player setting
 * (recompiler/src/player_settings.h). */
#ifndef PSX_PLAYER_SETTING_LABELS_H
#define PSX_PLAYER_SETTING_LABELS_H

#include <string>
#include "internal_resolution.h"

namespace PSXRecompV4 {
/* The label of one value of a Choice setting; nullptr shows the value. */
inline const char* player_setting_choice_label(const std::string& id, const std::string& value) {
    if (id == "video.internal_resolution") {
        if (value == "default") return "Game default";
        for (const auto& preset : k_psx_ir_presets)
            if (value == preset.id) return preset.label;
    }
    if (id == "video.texture_filtering") {
        if (value == "nearest") return "Nearest";
        if (value == "bilinear") return "Bilinear";
        if (value == "stable") return "Stable 3D (OpenGL)";
        if (value == "xbr") return "xBR";
    }
    return nullptr;
}
}  // namespace PSXRecompV4

#endif
