// psx_special_devices.h - the special PlayStation controller devices a title
// offers its players.
//
// The standard pads (digital pad, DualShock) are always offered. Every other
// device the engine can present is opt-in per title: game.toml
// [controller] special_devices = ["mouse", "guncon", "negcon", "jogcon"].
// A title that names none offers none, so a player never sees a controller
// Type, a setting or a saved choice for a device the game does not use.
// Developer tooling (the debug server's pad-type override, tests that inject a
// type) does not go through this.

#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace PSXRecompV4 {

enum SpecialDevice : unsigned {
    SPECIAL_DEVICE_MOUSE  = 1u << 0, // "mouse":  Sony PS1 Mouse (a port device, settings device "mouse")
    SPECIAL_DEVICE_GUNCON = 1u << 1, // "guncon": Namco GunCon (a port device, settings device "guncon")
    SPECIAL_DEVICE_NEGCON = 1u << 2, // "negcon": Namco neGcon (a pad mode, settings mode "negcon")
    SPECIAL_DEVICE_JOGCON = 1u << 3, // "jogcon": Namco JogCon (presented for a steering-wheel input)
};
inline constexpr unsigned kSpecialDevicesNone = 0u;
inline constexpr unsigned kSpecialDevicesAll =
    SPECIAL_DEVICE_MOUSE | SPECIAL_DEVICE_GUNCON | SPECIAL_DEVICE_NEGCON | SPECIAL_DEVICE_JOGCON;
/* PadMode PAD_MODE_NEGCON (config_loader.h pins the value). */
inline constexpr int kSpecialDeviceNegconPadMode = 3;

inline std::string special_device_lower(const std::string& text) {
    const auto first = std::find_if_not(text.begin(), text.end(),
        [](unsigned char c) { return std::isspace(c) != 0; });
    const auto last = std::find_if_not(text.rbegin(), text.rend(),
        [](unsigned char c) { return std::isspace(c) != 0; }).base();
    std::string out = first < last ? std::string(first, last) : std::string();
    std::transform(out.begin(), out.end(), out.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

/* The game.toml name of one device, or 0 for a name that is none of them. */
inline unsigned special_device_from_name(const std::string& name) {
    const std::string n = special_device_lower(name);
    if (n == "mouse") return SPECIAL_DEVICE_MOUSE;
    if (n == "guncon") return SPECIAL_DEVICE_GUNCON;
    if (n == "negcon") return SPECIAL_DEVICE_NEGCON;
    if (n == "jogcon") return SPECIAL_DEVICE_JOGCON;
    return 0;
}

inline const char* special_device_label(unsigned device) {
    switch (device) {
    case SPECIAL_DEVICE_MOUSE:  return "PS1 Mouse";
    case SPECIAL_DEVICE_GUNCON: return "GunCon";
    case SPECIAL_DEVICE_NEGCON: return "neGcon";
    case SPECIAL_DEVICE_JOGCON: return "JogCon";
    default:                    return "";
    }
}

inline bool special_device_offered(unsigned offered, unsigned device) {
    return device != 0 && (offered & device) == device;
}

/* The special device a settings.toml pN_device string selects; 0 for the
 * standard sources (none, keyboard, a gamepad alias or GUID). */
inline unsigned special_device_of_player_device(const std::string& device) {
    const std::string d = special_device_lower(device);
    if (d == "mouse") return SPECIAL_DEVICE_MOUSE;
    if (d == "guncon") return SPECIAL_DEVICE_GUNCON;
    return 0;
}

/* The special device a pad mode presents; 0 for the standard pad modes. */
inline unsigned special_device_of_pad_mode(int mode) {
    return mode == kSpecialDeviceNegconPadMode ? SPECIAL_DEVICE_NEGCON : 0u;
}

/* A seat's saved choice, limited to what the title offers. A device the title
 * does not offer falls back to the seat's standard pad (the title's default
 * device and mode for that seat). Returns the devices that were dropped; the
 * caller logs them. Values are only replaced in memory: the caller decides
 * what is written back. */
inline unsigned offered_player_seat(unsigned offered, std::string& device, int& mode,
                                    const std::string& fallback_device,
                                    int fallback_mode) {
    unsigned dropped = 0;
    const unsigned by_device = special_device_of_player_device(device);
    if (by_device && !special_device_offered(offered, by_device)) {
        dropped |= by_device;
        device = special_device_of_player_device(fallback_device) ? std::string("none")
                                                                  : fallback_device;
    }
    const unsigned by_mode = special_device_of_pad_mode(mode);
    if (by_mode && !special_device_offered(offered, by_mode)) {
        dropped |= by_mode;
        mode = special_device_of_pad_mode(fallback_mode) ? 1 /* PAD_MODE_ANALOG */
                                                         : fallback_mode;
    }
    return dropped;
}

/* One line naming the dropped devices, e.g. "PS1 Mouse, neGcon". */
inline std::string special_device_list(unsigned devices) {
    std::string out;
    for (unsigned bit = 1; bit <= SPECIAL_DEVICE_JOGCON; bit <<= 1) {
        if (!(devices & bit)) continue;
        if (!out.empty()) out += ", ";
        out += special_device_label(bit);
    }
    return out;
}

} // namespace PSXRecompV4
