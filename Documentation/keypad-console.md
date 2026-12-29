# Physical terminal keymap

PiOS has one physical display and four local virtual terminals. The optional graphical desktop can run on one VT. Each VT retains its command line, history, scrollback, working directory, foreground group and background jobs. Additional consoles are allocated when selected. Bluetooth/SSH sessions are separate; disconnecting a host does not reset the local VTs.

| Key | Terminal action |
| --- | --- |
| Left softkey | One-shot Ctrl prefix. Tap it twice to cancel. |
| Right softkey | Backspace; hold to erase the previous word. |
| Up / Down | Previous / next command (or scroll inside a fullscreen view). Hold to scroll the screen. OK leaves scrollback. |
| OK | Submit the line or confirm. |
| Green | Tab completion at the cursor; hold for fallback Fn. |
| Red | Interrupt the foreground group (or cancel the draft). Hold to open the power menu; release and press OK to confirm, or press Back to cancel. Hardware may power off independently on a prolonged hold. |
| 1 | Cycle through `.`, `/`, `-`, `_`, `\|`, `~`, then other shell punctuation. |
| 2–9 | Multitap letters; wait 400 ms to start another letter on the same key. Hold any digit to insert its number. |
| 0 | Space; hold for 0. |
| * | Toggle case; hold to open the symbol picker. Choose with Up/Down or 4/6, OK/5 inserts and Back cancels. |
| # | Switch text/navigation for this VT. |

In navigation mode **2/4/6/8** are Up/Left/Right/Down, **5** is Enter, **1/7** are Home/End, **3/9** are Page Up/Down. Home/End address the command line in the editor or the view when reading output. A raw terminal program receives ANSI navigation sequences and individual text bytes; multitap text is committed once a letter is resolved. Games reading `/dev/input0` receive physical key events rather than text/navigation translations.

Ctrl with Up/Down moves to the start/end; 4/6 moves by word; * or Backspace erases one word; # erases to the cursor; 0 clears the screen; 2 interrupts, 3 sends EOF, and 9 suspends. The full emulator keyboard can send control bytes directly.

## SOS / Fn

Hold SOS (matrix code `0x2b`, physical label not yet independently confirmed) and tap a second key. On units which do not expose that code or do not report chords, hold green for 550 ms, release, then tap the action key. In the desktop emulator hold F8 with the phone focused or use the green-key fallback with the mouse.

| Fn with | Action |
| --- | --- |
| Up / Down | Raise / lower local LCD brightness in steps of 10. |
| OK | Return to tty1. A graphics owner is stopped, not killed; use `fg` in the owning shell to resume. |
| 1–4 | Switch to tty1–tty4. These are actual local consoles, not remote SSH tabs or tmux. |
| 0 | Run the installed `screenshot` package locally. It saves one PNG under `/root/Pictures/Screenshots/`, without interrupting the active app or sending the file anywhere. |
| 5 | Switch to PC media controls. OK/5 plays or pauses, 4/6 selects previous/next, Up/Down changes volume. Back or Fn+5 exits. |
| 6 | Default window switcher binding when Desktop owns the graphical seat. The compositor receives the unreserved Fn chord; no application name is embedded in the driver. |
| # | Lock/unlock the physical keypad. |

Only the PC media controls require the opt-in [desktop companion](console-companion.md) over the existing authenticated SSH connection. SOS+0 needs the local package and a writable microSD, not a Bluetooth connection or PC. Holding 0 does not take additional shots. The keypad lock is an input guard, not authentication and not a lock on SSH.

At login the local userspace shell registers SOS+0 after sourcing its profiles.
The default target is `/bin/screenshot`; set `export PIOS_FN0=/bin/other-app`
in a local profile to select another installed package, or `export PIOS_FN0=''`
to disable it on the next login. The physical driver never interprets a shell
command or transmits the result. SSH sessions, graphical clients and child
shells cannot change the registered binding.

The local LCD shows the working-directory prompt, real command output and the caret. Bluetooth/debug telemetry is available through commands instead of a persistent banner. See [boot console and MOTD](terminal-boot.md).

The physical TTY and graphical PTY frontend derive their keypad layout,
multitap, symbol, navigation and Ctrl mappings from `pios/keymap.h`.
On the SC6531E, the driver reconciles the debounced pressed-key matrix
(`KPD_KEY_STATUS`, section 6.6.5.2.11) with its previous sample. A cleared
or reassigned hardware slot releases its previously pressed key, even
if the release interrupt is missed. The emulator also supplies press
and release events to the same terminal translation.
If SOS and an action key are newly pressed in the same sample, the modifier
is delivered first regardless of matrix position. Local shortcut dispatch
records the target or its rejection in the kernel log, not ordinary keystrokes.
Applications receive raw key events from their own input descriptor.
The desktop reserves SOS+6 (configurable) for switching windows and forwards
the ordinary green key, including Tab in the graphical terminal. The shell's
PTY line editor also handles the common word navigation, word erase and
clear-screen control keys; SSH uses the same editor.
