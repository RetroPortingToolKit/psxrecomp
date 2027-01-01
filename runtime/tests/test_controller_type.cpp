#include "psx_controller_type.h"

#include <cstdio>

int main() {
    struct Case { const char* name; bool wheel; } cases[] = {
        {"Logitech G29 Driving Force Racing Wheel", true},
        {"Logitech G920", true},
        {"Thrustmaster T300 RS", true},
        {"Fanatec CSL Elite", true},
        {"MOZA R5", true},
        {"Xbox Wireless Controller", false},
        {"Sony DualSense Wireless Controller", false},
        {"Nintendo Switch Pro Controller", false},
        {nullptr, false},
        {"", false},
    };
    for (const auto& test : cases) {
        if (psx_controller_name_is_wheel(test.name) != test.wheel) {
            std::fprintf(stderr, "classification failed: %s\n",
                         test.name ? test.name : "(null)");
            return 1;
        }
    }
    struct HotplugCase {
        bool selected, open, attached;
        const char* selected_guid;
        const char* active_guid;
        bool close;
    } hotplug[] = {
        {true, false, false, "wheel-a", nullptr, false},
        {true, true, true, "wheel-a", "wheel-a", false},
        {true, true, false, "wheel-a", "wheel-a", true},
        {true, true, true, "wheel-b", "wheel-a", true},
        {false, true, true, "wheel-a", "wheel-a", true},
        {true, true, true, nullptr, "wheel-a", false},
    };
    for (const auto& test : hotplug) {
        if (psx_controller_handle_needs_close(test.selected, test.open,
                test.attached, test.selected_guid, test.active_guid) != test.close) {
            std::fprintf(stderr, "hotplug policy failed\n");
            return 1;
        }
    }
    /* Steam desktop-layout guard: physical Valve pads only, never Steam
     * Input's virtual pad (28DE:11FF) or another vendor. */
    if (!psx_controller_is_physical_valve_pad(0x28DE, 0x1304) ||
        !psx_controller_is_physical_valve_pad(0x28DE, 0x1102) ||
        psx_controller_is_physical_valve_pad(0x28DE, 0x11FF) ||
        psx_controller_is_physical_valve_pad(0x045E, 0x0B12)) {
        std::fprintf(stderr, "valve pad classification failed\n");
        return 1;
    }
    /* Keyboard seats own their keys in either seat, also after adopting a pad;
     * netplay and shared development input reserve none. */
    {
        const int pad_keys[] = {2, 1}, keys_pad[] = {1, 2}, adopted_keys[] = {2, 1};
        const bool none[] = {false, false}, first[] = {true, false};
        if (psx_keyboard_owner_seats(pad_keys, none, 2, false, false) != 2u ||
            psx_keyboard_owner_seats(keys_pad, none, 2, false, false) != 1u ||
            psx_keyboard_owner_seats(adopted_keys, first, 2, false, false) != 3u ||
            psx_keyboard_owner_seats(pad_keys, none, 1, false, false) != 0u ||
            psx_keyboard_owner_seats(pad_keys, none, 2, true, false) != 0u ||
            psx_keyboard_owner_seats(pad_keys, none, 2, false, true) != 0u) {
            std::fprintf(stderr, "keyboard owner policy failed\n");
            return 1;
        }
    }
    if (!psx_keyboard_seat_should_adopt_pad(0, 1, false, false) ||
        psx_keyboard_seat_should_adopt_pad(1, 1, false, false) ||
        psx_keyboard_seat_should_adopt_pad(0, 2, false, false) ||
        psx_keyboard_seat_should_adopt_pad(0, 0, false, false) ||
        psx_keyboard_seat_should_adopt_pad(0, 1, true, false) ||
        psx_keyboard_seat_should_adopt_pad(0, 1, false, true)) {
        std::fprintf(stderr, "keyboard seat adoption policy failed\n");
        return 1;
    }
    if (psx_steam_desktop_echo_active(false, true, 1000, 1000, 150) ||
        !psx_steam_desktop_echo_active(true, true, 1000, 0, 150) ||
        !psx_steam_desktop_echo_active(true, false, 1100, 1000, 150) ||
        psx_steam_desktop_echo_active(true, false, 1200, 1000, 150) ||
        psx_steam_desktop_echo_active(true, false, 1000, 0, 150)) {
        std::fprintf(stderr, "steam desktop echo policy failed\n");
        return 1;
    }
    std::puts("controller type classification: passed");
    if (!psx_controller_recovery_needed(true, true, false, 10, 0) ||
        psx_controller_recovery_needed(true, true, true, 1000, 0) ||
        psx_controller_recovery_needed(false, false, false, 1000, 0) ||
        psx_controller_recovery_needed(true, false, false, 499, 0) ||
        !psx_controller_recovery_needed(true, false, false, 500, 0) ||
        psx_controller_recovery_needed(true, false, false, 999, 500) ||
        !psx_controller_recovery_needed(true, false, false, 1000, 500)) {
        std::fprintf(stderr, "missed-event recovery/retry policy failed\n");
        return 1;
    }
    std::puts("controller recovery: detached, healthy, keyboard and bounded retries passed");
    return 0;
}
