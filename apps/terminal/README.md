# PiOS Terminal

An independent ARM application, using the PiOS framebuffer and shared bitmap
font. It runs the installed PiOS shell in a new real PTY. Commands execute
through the same shell and program interfaces as a native console or SSH;
nothing is interpreted by the graphical app. The kernel must support the owned
`/dev/ptmx` master and terminal input routing.

```sh
pkg -Sy
pkg -S terminal
terminal
```

Launch directly from the native console or from the Desktop's Terminal tile;
set `DISPLAY=:0` first if launching over SSH. Exiting the inner shell
(including via Ctrl+D) closes the emulator and returns to the launcher when
opened from Desktop. Existing TTY sessions remain independent. Desktop starts each graphical app in a separate process group.

The theme follows the desktop configuration in `/etc/pios/wm.conf` and
`$HOME/.config/pios/wm.conf`. The desktop passes its current light/dark
session appearance; for direct invocation use `terminal --light` or
`terminal --dark`. An optional `theme=light` or `theme=dark` in
`/etc/pios/terminal.conf`, then in `$HOME/.config/pios/terminal.conf`, overrides
the inherited theme.

Use multitap on 2–9, hold digits for their numbers, 0 for space, 1 for
punctuation, star to change case, and hash to switch text/navigation mode.
OK sends Enter, right softkey sends Backspace (hold: Ctrl+W), and left softkey
arms Ctrl for the next key. In direct mode green sends Tab and red sends Ctrl+C
to the foreground PTY group. Under the default window manager SOS+6 opens the
window switcher, green still sends Tab, and short red closes the focused
window; use Ctrl+2 for Ctrl+C. The keypad mapping is shared with the native
console; word navigation, erase and clear are interpreted by the real shell's
PTY editor.
Hold Red at the physical seat for the
system power menu. Navigation 2/4/6/8 sends arrow keys, 5 Enter, 1/7 Home/End,
3/9 scroll pages (or Page Up/Down to fullscreen terminal programs). Hold
Up/Down to scroll through history.

Rendering supports the ANSI operations used by the PiOS shell and
fullscreen tools such as top, with a bounded main-screen history. It
does not claim full xterm compatibility, Unicode fonts, a clipboard or
a multi-window compositor. The underlined multitap preedit is input-method
UI, not terminal output. Pressing another key commits it immediately;
reusing the same key starts a new character after 400 ms. The cursor moves
only according to actual PTY output; the renderer waits for output readiness
at a composition commit rather than drawing an intermediate stale frame.

Tests use the real ARM application and an isolated FAT image.
