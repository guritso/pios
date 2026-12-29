# Physical terminal keymap

The native console has four local virtual terminals (tty1–tty4). Each retains its own editor, history, scrollback, working directory and jobs. The keypad drives the visible one; SSH terminals are separate. Apps that read `/dev/input0` receive key events instead of shell text.

| Key | In a native terminal |
| --- | --- |
| 2–9 | Multitap letters. Wait 400 ms to start another letter on the same key; hold a digit to insert its number. |
| 1, 0 | 1 cycles shell punctuation (starting with dot, slash, hyphen and underscore). 0 inserts a space; hold for 0. |
| *, # | * toggles case; hold for the symbol picker. # switches text/navigation for this VT. |
| Up, Down, OK | Recall commands or scroll the current view. Hold an arrow for scrollback; OK exits scrollback or submits the line. |
| Left/right softkeys | Left is a one-shot Ctrl prefix (tap again to cancel). Right erases a character; hold to erase a word. |
| Green, red | Green completes at the cursor. Short red interrupts the foreground group or cancels the draft. Hold red for the local power menu; release then confirm with OK, or cancel with Back. A prolonged hold can trigger hardware power-off independently. |

In navigation mode, 2/4/6/8 = Up/Left/Right/Down, 5 = Enter, 1/7 = Home/End and 3/9 = Page Up/Down. The one-shot Ctrl prefix plus 2/3/9 means interrupt/EOF/suspend; 4/6 moves a word, * or Backspace erases a word, # clears to the cursor and 0 clears the screen. Raw terminal programs receive control bytes/ANSI sequences.

## SOS / Fn

Hold the modifier and tap the action. The kernel treats matrix code `0x2b` as SOS; the physical label is not independently established on all units. The reliable alternative is to **hold green for 550 ms, release, then tap**. In the emulator, focus the handset and hold F8.

| Fn + | Action |
| --- | --- |
| Up / Down | Raise/lower requested LCD brightness by 10. |
| OK | Escape to tty1. A stopped graphical job can be resumed with `fg` in its owning shell. |
| 1–4 | Select the corresponding local VT. |
| 0 | Launch the local shortcut (default `/bin/screenshot` if installed). The default package saves under `/root/Pictures/Screenshots/`; it needs writable storage, not a PC. |
| 5 | Enter/exit [desktop media remote mode](console-companion.md). |
| 6 | The optional Desktop's default window-switcher binding. Userspace handles this unreserved chord. |
| # | Lock/unlock physical keys. This is not authentication and does not lock SSH. |

At local login the shell registers Fn+0. Set `export PIOS_FN0=/bin/other-app` in a [local shell profile](shell-profiles.md) or set it to an empty string to disable the next login's binding. The driver launches a bound path, not an arbitrary shell command.

The [shared terminal map](../include/pios/keymap.h), [matrix scan](../drivers/input/keypad.h) and [console dispatcher](../drivers/console.c) separate hardware press/release, terminal translation and privileged gestures. The [matrix test](../tests/keypad_matrix.py) covers a missed release and simultaneous modifier/action; [chord tests](../tests/console_chords.py) use emulated keys.
