#ifdef NDEBUG
#undef NDEBUG
#endif
#include "launcher_device.h"
#include "psx_special_devices.h"

#include <cassert>
#include <string>

int main() {
    assert(PSXRecompV4::launcher_source_from_device("mouse", true) == 3);
    assert(PSXRecompV4::launcher_device_from_source(3, "keyboard", true) == "mouse");
    assert(PSXRecompV4::launcher_device_from_source(0, "mouse", true) == "none");

    assert(PSXRecompV4::launcher_controller_can_share(true, true));
    assert(!PSXRecompV4::launcher_controller_can_share(true, false));
    assert(!PSXRecompV4::launcher_controller_can_share(false, true));
    using PSXRecompV4::launcher_device_from_source;
    using PSXRecompV4::launcher_source_from_device;

    assert(launcher_source_from_device("") == 0);
    assert(launcher_source_from_device(" none ") == 0);
    assert(launcher_source_from_device("Keyboard") == 1);
    assert(launcher_source_from_device("gamepad") == 2);
    assert(launcher_source_from_device("030000005e0400008e02000000000000") == 2);

    assert(launcher_device_from_source(0, "keyboard") == "none");
    assert(launcher_device_from_source(1, "none") == "keyboard");
    assert(launcher_device_from_source(2, "keyboard") == "gamepad");
    assert(launcher_device_from_source(2, "none") == "gamepad");
    assert(launcher_device_from_source(2, " auto ") == "auto");
    assert(launcher_device_from_source(
        2, " 030000005e0400008e02000000000000 ") ==
        "030000005e0400008e02000000000000");

    /* PS1 Mouse seat: shown as None, kept as mouse if left there. */
    assert(PSXRecompV4::launcher_device_is_mouse(" Mouse "));
    assert(!PSXRecompV4::launcher_device_is_mouse("keyboard"));
    assert(launcher_source_from_device("mouse") == 0);
    assert(launcher_device_from_source(0, "mouse") == "mouse");
    assert(launcher_device_from_source(1, "mouse") == "keyboard");
    assert(launcher_device_from_source(2, "mouse") == "gamepad");

    /* Special devices are opt-in per title; none is offered by default. */
    using namespace PSXRecompV4;
    assert(special_device_from_name(" GunCon ") == SPECIAL_DEVICE_GUNCON);
    assert(special_device_from_name("jogcon") == SPECIAL_DEVICE_JOGCON);
    assert(special_device_from_name("dualshock") == 0);
    for (unsigned d : {SPECIAL_DEVICE_MOUSE, SPECIAL_DEVICE_GUNCON,
                       SPECIAL_DEVICE_NEGCON, SPECIAL_DEVICE_JOGCON})
        assert(!special_device_offered(kSpecialDevicesNone, d));
    {
        /* Default off: a saved PS1 Mouse and neGcon fall back to the seat's
         * standard pad (title default device and mode). */
        std::string device = "mouse"; int mode = kSpecialDeviceNegconPadMode;
        assert(offered_player_seat(kSpecialDevicesNone, device, mode, "keyboard", 2) ==
               (SPECIAL_DEVICE_MOUSE | SPECIAL_DEVICE_NEGCON));
        assert(device == "keyboard" && mode == 2);
        assert(special_device_list(SPECIAL_DEVICE_MOUSE | SPECIAL_DEVICE_NEGCON) ==
               "PS1 Mouse, neGcon");
        /* Standard choices are untouched. */
        device = "030000005e0400008e02000000000000"; mode = 1;
        assert(offered_player_seat(kSpecialDevicesNone, device, mode, "keyboard", 2) == 0);
        assert(device == "030000005e0400008e02000000000000" && mode == 1);
    }
    {
        /* Opt-in: a GunCon title keeps a saved GunCon, still drops neGcon. */
        std::string device = "guncon"; int mode = kSpecialDeviceNegconPadMode;
        assert(offered_player_seat(SPECIAL_DEVICE_GUNCON, device, mode, "none", 1) ==
               SPECIAL_DEVICE_NEGCON);
        assert(device == "guncon" && mode == 1);
        device = "guncon"; mode = 1;
        assert(offered_player_seat(SPECIAL_DEVICE_GUNCON, device, mode, "none", 1) == 0);
    }
    return 0;
}
