"""Every SDL gamepad start in main.cpp comes after the shared controller settings.

A start without them gives the pad another identity than the other launch path
(issue #1132), and no other place in the runtime may set them on its own.
"""
import re
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / "src"
main = (SRC / "main.cpp").read_text(encoding="utf-8")

starts = [m.start() for m in re.finditer(
    r"SDL_Init(?:SubSystem)?\((?:flags\)|[^)]*SDL_INIT_(?:GAMECONTROLLER|GAMEPAD|JOYSTICK))", main)]
calls = [m.start() for m in re.finditer(r"psx_host_controller_hints\(\);", main)]
assert len(starts) == 2, "gamepad starts in main.cpp: %d, expected 2" % len(starts)
assert len(calls) == 2, "calls of psx_host_controller_hints: %d, expected 2" % len(calls)
for call, start in zip(calls, starts):
    assert call < start, "a gamepad start runs before the controller settings"
assert starts[0] < calls[1], "both calls come before the launcher's gamepad start"

for path in sorted(SRC.glob("*.c*")):
    text = path.read_text(encoding="utf-8", errors="replace")
    found = re.search(r"SDL_SetHint\w*\(\s*SDL_HINT_JOYSTICK_\w+", text)
    assert not found, "%s sets %s itself; use host_controller_hints.h" % (path.name, found.group(0))
print("PASS: both launch paths apply the controller settings before SDL starts gamepads")
