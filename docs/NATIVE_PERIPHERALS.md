# Native PS1 pointer devices and neGcon

The runtime can present a PS1 Mouse or GunCon to the guest through SIO. This is
separate from a game's mouse-to-stick mod.

## A title opts in

Every device other than the standard pads (digital pad, DualShock) is offered
only by a title that names it in `game.toml`:

```toml
[controller]
special_devices = ["mouse"]   # any of "mouse", "guncon", "negcon", "jogcon"
```

The default is none. For a title that does not list a device: the launcher and
the in-game menu do not offer its Type, its settings are not listed, a
`settings.toml` choice of it (`pN_device = "mouse"` / `"guncon"`,
`pN_mode = "negcon"`) falls back to the seat's standard pad with one
`psxrecomp: player N saved ...` line on stdout, and a steering wheel is a
standard pad instead of a JogCon. Saved device settings
(`mouse_sensitivity`, `mouse_capture`,
`experimental_jogcon_force_feedback_invert`) stay in `settings.toml`. A
`game.toml` `p1_device`/`p2_device` default that names a device needs the
device listed. The debug server's pad-type override is developer tooling and
is not limited by the list. A title that adopts the shared runtime and uses one
of these devices adds it to the list when it moves to this engine.

A device's own settings are its configuration, not general input settings:
the launcher shows PS1 Mouse sensitivity and pointer capture on the
Controller page's Configure view while that seat's Type is PS1 Mouse, and
Invert JogCon force feedback there for a pad Type (a wheel on any pad Type is
the JogCon). A launcher without controller-device options
(`RECOMP_LAUNCHER_HAS_DEVICE_OPTIONS`) lists them under the device's own
heading on the General page, still only for a title that offers the device.

## Seats

Configure a seat in `settings.toml` (the title lists `"mouse"`):

```toml
[controller]
p1_device = "mouse"
p2_device = "keyboard"
mouse_sensitivity = 1.0
mouse_capture = true
```

Mouse sensitivity accepts values from 0.05 through 10. Invalid values keep the
default. Ctrl+F10 releases or captures the pointer; change `MouseCapture` in
`config.ini`'s `[KeyMap]` section to rebind it. F10 keeps its existing launcher
action. Losing focus or opening a host menu releases capture and clears input.
Short clicks that end between host input samples reach the next guest poll.
Unpolled clicks expire after a quarter second of guest time.

### Rescue Shot

Build the title with the shared runtime and set Player 1's **Type** to
**PS1 Mouse** in the launcher; its **Input** becomes **Mouse**. Keep
`p1_device = "mouse"` if the launcher already saved that choice: it loads as
Type PS1 Mouse, Input Mouse. The title lists `special_devices = ["mouse"]` and
can drop the original mouse patches and the `supports_ps_mouse` entry from
`game.toml` when switching to the shared runtime.
In the guest menus, check pointer movement and clicks. In a stage, check
aiming in both directions, single shots, repeated left clicks, and release.

Use `p1_device = "guncon"` (launcher: Type **GunCon**, Input **Mouse**; the
title lists `"guncon"`) for absolute pointer aiming. Its coordinates follow
the guest display ranges and the displayed image's letterbox. The default
`keybinds.ini` `[guncon]` actions are trigger = Mouse1, A = Mouse3 or A,
B = Mouse2 or D, no_light = Mouse4, and offscreen_shot = W. Both bindings of
each action persist. Outside the image, during a host menu, or without focus,
the guest sees no light. Offscreen shot keeps the trigger pressed for reload.
Native pointer input is disabled during netplay.

Use `p1_mode = "negcon"` (launcher: Type **NeGcon**; the title lists
`"negcon"`) with a keyboard or gamepad Input for a neGcon. Twist
uses the left stick or its keyboard bindings. I/II use the right/left triggers
or Cross/Square; L uses L1. Existing title locks and controller mod policies
keep precedence. `game.toml`'s mode vocabulary is unchanged.

The paired launcher advertises these choices only when the runtime explicitly
provides their capabilities and the title lists the device. In its controller card, **Type** is the emulated
device (Auto (DualShock), DualShock (Analog), NeGcon, PS1 Mouse, GunCon) and **Input** is the
physical device (None, Keyboard, a gamepad, or Mouse for the two pointer
devices). Stored values are unchanged, plus `pN_mode = "analog_hold"` for
DualShock (Analog). The mouse and GunCon work in either console port. A one-player Mouse title can keep a keyboard or
gamepad in the other port and swap the Mouse between ports. Existing public
automatic controller mode and NeGcon/JogCon protocol behavior are retained.

Validation covers native polling, ACK edges, unsupported commands, multitap
payloads, focus/menu/netplay guards, production host sampling, settings reload,
and binding persistence. It does not establish compatibility with every title
or replace game-specific play checks.
