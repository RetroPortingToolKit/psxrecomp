/* menu_look_choices.h -- the in-game menu's look rows as player settings.
 *
 * Each look row of psx_menu_host.h edits the player setting the launcher
 * shows for it: the same settings.toml key and the same choices
 * (recompiler/src/player_settings.h, kExtraPlayerSettings). With
 * PSX_MENU_SESSION_LAUNCHER_CHOICES a row's value is the index of one of
 * the launcher's choices, in the launcher's order; an on/off row is 0 off,
 * 1 on. Without it the fixed lists psx_menu_host.h documents (a provider's
 * own labels) map onto the same keys. Pure: no runtime state. */
#ifndef PSX_MENU_LOOK_CHOICES_H
#define PSX_MENU_LOOK_CHOICES_H

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "psx_menu_host.h"
#include "player_settings.h"
#include "player_setting_labels.h"

namespace psx_menu_look {

/* One settings.toml change: set key to value, or remove the key. */
struct Edit {
    std::string key, value;
    bool erase;
};
using Edits = std::vector<Edit>;

/* The player setting a look row shows; nullptr for any other setting. */
inline const char* setting_id(int setting) {
    switch (setting) {
    case PSX_MENU_SESSION_INTERNAL_RESOLUTION: return "video.internal_resolution";
    case PSX_MENU_SESSION_PGXP: return "video.geometry_correction";
    case PSX_MENU_SESSION_CRT_FILTER: return "video.crt_filter";
    case PSX_MENU_SESSION_ANTIALIASING: return "video.antialiasing_mode";
    case PSX_MENU_SESSION_SCANLINES: return "video.scanlines";
    case PSX_MENU_SESSION_SMOOTHING: return "video.antialiasing";
    case PSX_MENU_SESSION_TEXTURE_FILTERING: return "video.texture_filtering";
    case PSX_MENU_SESSION_DITHERING: return "video.dithering";
    }
    return nullptr;
}

inline bool is_row(int setting) { return setting_id(setting) != nullptr; }

inline const PSXRecompV4::PlayerSettingSpec* spec(int setting) {
    const char* id = setting_id(setting);
    if (!id) return nullptr;
    for (const auto& s : PSXRecompV4::kExtraPlayerSettings)
        if (PSXRecompV4::player_setting_id(s) == id) return &s;
    return nullptr;
}

/* The launcher's choices of a look row: their values in order, the
 * on/off rows as false, true. Built once from the setting's spec. */
inline const std::vector<std::string>& choice_values(int setting) {
    static const std::vector<std::string> none;
    static const std::vector<std::string>* table = [] {
        static std::vector<std::string> rows[PSX_MENU_SESSION_DITHERING + 1];
        for (int s = 0; s <= PSX_MENU_SESSION_DITHERING; ++s) {
            const auto* sp = is_row(s) ? spec(s) : nullptr;
            if (!sp) continue;
            if (sp->kind == PSXRecompV4::PlayerSettingKind::Boolean) {
                rows[s] = {"false", "true"};
                continue;
            }
            if (sp->kind != PSXRecompV4::PlayerSettingKind::Choice) continue;
            std::string list = sp->choices;
            for (size_t at = 0; at <= list.size();) {
                const size_t comma = list.find(',', at);
                const size_t end = comma == std::string::npos ? list.size() : comma;
                if (end > at) rows[s].push_back(list.substr(at, end - at));
                at = end + 1;
            }
        }
        return rows;
    }();
    return is_row(setting) ? table[setting] : none;
}

inline bool is_boolean(int setting) {
    const auto* sp = spec(setting);
    return sp && sp->kind == PSXRecompV4::PlayerSettingKind::Boolean;
}

/* Number of launcher choices; 0 for an on/off row (and for no row). */
inline int choice_count(int setting) {
    return is_boolean(setting) ? 0 : (int)choice_values(setting).size();
}

/* The launcher's label of choice index; nullptr past the end or for an
 * on/off row. */
inline const char* choice_label(int setting, int index) {
    if (is_boolean(setting) || index < 0) return nullptr;
    const auto& values = choice_values(setting);
    if (index >= (int)values.size()) return nullptr;
    const char* label = PSXRecompV4::player_setting_choice_label(setting_id(setting), values[index]);
    return label ? label : values[index].c_str();
}

/* Index of value among the launcher's choices (on/off rows: false 0, true
 * 1); -1 when the value is none of them. */
inline int choice_index(int setting, const std::string& value) {
    const auto& values = choice_values(setting);
    for (size_t i = 0; i < values.size(); ++i)
        if (values[i] == value) return (int)i;
    return -1;
}

/* The settings.toml changes for launcher choice index. PGXP turns
 * perspective-correct textures on and off with vertex correction; a
 * resolution is one id: the separate dynamic-resolution key is removed, so
 * Auto (and only Auto) is dynamic. */
inline bool launcher_edits(int setting, int index, Edits& out) {
    const auto& values = choice_values(setting);
    if (index < 0 || index >= (int)values.size()) return false;
    out.clear();
    out.push_back({setting_id(setting), values[index], false});
    if (setting == PSX_MENU_SESSION_PGXP) out.push_back({"video.perspective_texturing", values[index], false});
    if (setting == PSX_MENU_SESSION_INTERNAL_RESOLUTION) out.push_back({"video.dynamic_resolution", "", true});
    return true;
}

/* ---- The fixed lists (a provider without PSX_MENU_SESSION_LAUNCHER_CHOICES) */
inline const char* const* legacy_values(int setting, int* count) {
    static const char* const kIres[] = {"1x", "2x", "3x", "4x", "5x", "6x", "8x"};
    static const char* const kOff[] = {"false", "true"};
    static const char* const kCrt[] = {"raw", "crt"};
    static const char* const kAa[] = {"off", "fxaa", "fxaa_hq"};
    static const char* const kSmooth[] = {"", "true", "false"};  /* game, smooth, sharp */
    static const char* const kTexture[] = {"", "nearest", "bilinear", "xbr"};
    static const char* const kDither[] = {"off", "on", "fine"};
    struct List { const char* const* v; int n; };
    List l{nullptr, 0};
    switch (setting) {
    case PSX_MENU_SESSION_INTERNAL_RESOLUTION: l = {kIres, 7}; break;
    case PSX_MENU_SESSION_PGXP:
    case PSX_MENU_SESSION_SCANLINES: l = {kOff, 2}; break;
    case PSX_MENU_SESSION_CRT_FILTER: l = {kCrt, 2}; break;
    case PSX_MENU_SESSION_ANTIALIASING: l = {kAa, 3}; break;
    case PSX_MENU_SESSION_SMOOTHING: l = {kSmooth, 3}; break;
    case PSX_MENU_SESSION_TEXTURE_FILTERING: l = {kTexture, 4}; break;
    case PSX_MENU_SESSION_DITHERING: l = {kDither, 3}; break;
    }
    if (count) *count = l.n;
    return l.v;
}

inline int legacy_count(int setting) {
    int n = 0;
    (void)legacy_values(setting, &n);
    return n;
}

/* The fixed-list index a row shows. saved is the row's settings.toml value
 * ("" when unset), shown the value in effect (saved, else the title's).
 * Game default (Smoothing, Texture filtering) is an unset key. A value the
 * list has no entry for shows the nearest lower scale (resolution), On (a
 * CRT model) or the first entry, and stays saved until the row changes. */
inline int legacy_index(int setting, const std::string& saved, const std::string& shown) {
    int n = 0;
    const char* const* v = legacy_values(setting, &n);
    if (!v) return -1;
    const bool by_saved = setting == PSX_MENU_SESSION_SMOOTHING || setting == PSX_MENU_SESSION_TEXTURE_FILTERING;
    const std::string& value = by_saved ? saved : shown;
    for (int i = 0; i < n; ++i)
        if (value == v[i]) return i;
    if (setting == PSX_MENU_SESSION_CRT_FILTER) return value.empty() ? 0 : 1;
    if (setting == PSX_MENU_SESSION_INTERNAL_RESOLUTION) {
        int parsed = PSX_IR_UNSET;
        if (psx_ir_parse(value.c_str(), &parsed) && psx_ir_is_scale(parsed)) {
            const int scale = PSX_IR_SCALE_BASE - parsed;
            int best = 0;
            for (int i = 0; i < n; ++i)
                if (std::atoi(v[i]) <= scale) best = i;
            return best;
        }
    }
    return 0;
}

/* The settings.toml changes for fixed-list index. current is the row's
 * value in effect: CRT filter On keeps a CRT model already chosen. */
inline bool legacy_edits(int setting, int index, const std::string& current, Edits& out) {
    int n = 0;
    const char* const* v = legacy_values(setting, &n);
    if (!v || index < 0 || index >= n) return false;
    out.clear();
    std::string value = v[index];
    if (setting == PSX_MENU_SESSION_CRT_FILTER && index == 1 && choice_index(setting, current) > 0) value = current;
    out.push_back({setting_id(setting), value, value.empty()});
    if (setting == PSX_MENU_SESSION_PGXP) out.push_back({"video.perspective_texturing", value, false});
    if (setting == PSX_MENU_SESSION_INTERNAL_RESOLUTION) out.push_back({"video.dynamic_resolution", "", true});
    return true;
}

/* The row's value once edits are saved (the first edit is the row's own
 * key); "" when it was removed. */
inline std::string value_after(const Edits& edits) {
    return edits.empty() || edits[0].erase ? std::string() : edits[0].value;
}

}  // namespace psx_menu_look

#endif
