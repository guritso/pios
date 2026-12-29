# Keypad illumination

`light` reports the **requested LCD** brightness; `light 45` changes only that backlight. The keypad LEDs have a separate control:

```sh
light keys status
light keys on
light keys 3
light keys off
```

`on` selects the board's stock level 6. Explicit levels 1–6 correspond to nominal total sink currents of 0.9–5.4 mA in 0.9 mA steps; 0 is off. These are electrical settings, not measured current or brightness. A command can be issued over SSH without taking input focus from a game.

System 3.3.2 uses LIGHT_KEYPAD_LEVEL_GET and LIGHT_KEYPAD_LEVEL_SET on
PiOS 1.0.1. The slider reads the saved preference, even while the LEDs
are off. Zero disables automatic lighting. The level is stored as one
digit followed by a newline in /etc/pios/keylight.conf using the guarded
policy writer. A missing or invalid preference defaults to 6. Without
a writable card, a changed preference returns a storage error.

A physical key enables the preferred level until five seconds after the last release. Adjusting the slider previews the level with the same timeout. A held key extends the interval. Remote input does not start it; the timeout does not turn off a manually enabled light. This control is independent of [LCD inactivity](display-idle.md).

[`SYS_LIGHT` operations](../include/pios/light.h) use `LIGHT_KEYPAD_READ` for the actual enable/current fields and `LIGHT_KEYPAD_WRITE` for levels 0–6. The [driver](../drivers/input/keylight.c) modifies only those fields in KPLED_CTRL (ADI offset `0x540`), verifies readback and returns an error on uncertain access. The tested VITA IV visibly lit at level 6 and read back off when disabled. The [ARM register fixture](../tests/keylight_arm.py) defines level and bus-error cases. The fixture models charger reads separately and tests persistence on a disposable FAT image.
