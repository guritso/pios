# PiOS Desktop 2.4.1

An independent user-space graphical shell for the Vita's 160×128 RGB565
display. It has a paginated launcher grid without button-hint banners,
light/dark themes, high-contrast 24 px icons, a compact battery/RTC status bar and a settings
view. This release requires the generic window-server ABI (`/dev/wm0`).
The desktop is the user-space compositor and retains ownership of the
physical framebuffer and keyboard throughout its session. Each graphical
client runs in its own process group and renders into a separate virtual
surface. The desktop composites the selected surface fullscreen and only
forwards game input to the focused client. Other clients can keep running
while the launcher or window switcher is visible. There is no separate
full-screen framebuffer reservation for apps that have not opened one.
The first window policy is fullscreen selection with a paginated running
apps view, tailored to the 160×128 screen and keypad. It is not yet a tiled
or overlapping, resizable-window desktop. The server ABI is independent
of that policy and does not require a specific game or application name.

The launcher uses a flat background, consistently outlined cards, a distinct focus marker, centred partial rows, and a page indicator when needed. The settings and switcher use the same palette and compact cards. No system shortcuts or window management behavior changed.

## Install and run

```sh
pkg -Sy
pkg -S desktop
pkg -S terminal
pkg -S files
pkg -S system
pkg -S monitor
desktop
```

Run from a local physical terminal with `DISPLAY=:0`. The compositor needs
the local seat; remote terminals do not acquire a second physical server.
The default `desktop` (also `desktop --session`) ignores Back and short Red
on Home. The Terminal tile launches the independently installed `terminal`
package and its own shell. Files launches the independently installed `files`
package. System and Monitor are separately installed graphical packages for
device settings and resource information. The Desktop tile manages its own
appearance and WM bindings. Uninstalled applications are hidden. The BT
indicator reflects actual PAN lease availability, not radio signal strength.
The battery icon fills in four bars while a present battery has a ready,
non-faulted external supply; the animation is not a charge-level estimate.
Unplugged, it displays the measured voltage-based percentage when available,
or a small question mark contained within the icon. The battery driver does
not yet expose a verified end-of-charge condition; CV_LOW alone is not full.
The animation is paused while a fullscreen client is visible.
SOS+OK switches to physical tty1 without killing
the desktop; use `fg` in the shell that launched it to resume. For a
temporary session in which pressing Back or short Red on Home should quit, run
`desktop --transient`. No boot configuration is changed by installation.
To deliberately end an already running default session, use SOS+OK, run
`jobs` in its original shell, find the stopped desktop, then `kill PID`
and `fg %N` using that entry's PID and job number. The pending termination
runs as the stopped job is resumed; the physical shell remains available.
The desktop accesses the display exclusively and inherits the physical console
shortcuts for power, brightness, screenshots and virtual terminal switching.
The Files package handles directory navigation and explicit file actions.
For optional graphical boot, see [Local graphical login](../../Documentation/local-session.md).

## Additional launcher entries

Put a file named after an installed graphical package in `/etc/pios/launcher`.
Its contents are the display label, up to eight characters. For example,
after installing a graphical `viewer` package:

```sh
mkdir /etc/pios/launcher
echo Viewer > /etc/pios/launcher/viewer
```

The home grid streams entries and pages them instead of assuming every `/bin`
command has a graphical interface. No kernel or Desktop rebuild is needed.

## Bindings

Physical Up/Down and keypad 2/4/6/8 navigate focus, OK/5 opens,
left softkey returns Home, right softkey returns from subviews. SOS+6 opens
the Running apps list without closing the client; Up/Down selects,
OK focuses the selected window, and the left softkey returns to Home to
launch more applications. A short Red closes only the current graphical
client's process group (or the selected client in the list) and returns to
Home, as does a client exiting by itself. The Running apps list opens only
when deliberately requested. Green retains its normal launcher or client action.
Game input other than the window-switching chord and Red remains owned by
the focused client; system Fn and long Red chords retain their existing
behavior. In a graphical terminal inside Desktop, Green sends Tab
and short Red closes the terminal window. Ctrl+2 (left softkey, then 2)
still sends Ctrl+C to the terminal's shell or foreground command.
The desktop reads `/etc/pios/wm.conf`, followed by
`$HOME/.config/pios/wm.conf` if present. No configuration files are required.
Each line is either `theme=light`, `theme=dark`, or
`bind <key> <action>`. See `wm.conf.example` for supported names.
Actions are left, right, up, down, open, back, menu, next, windows. A
`sos+` prefix selects an unreserved physical modifier chord, e.g. `bind sos+6 windows`.
Other numeric key
codes are decimal. A single digit denotes the actual number on the keypad.
The settings view saves appearance in `$HOME/.config/pios/appearance` if
storage is writable, without rewriting key bindings. System-reserved chords
are not overridden by this app.

## Test

`make -C apps/desktop check` exercises actual ARM rendering, configuration,
directory browsing, themes, navigation, and cleanup on a disposable card.
The test restores a signed synthetic repository on a disposable microSD
using the actual Files and Breakout application binaries, launches two
independent graphical clients, switches focus, and checks that closing one
does not close the compositor or the other client. The test captures PNGs
of the real rendered framebuffer under `build/`. The test runs an actual
shell command inside a third, graphical Terminal window and checks its
exact file contents on the disposable card. It also checks that short Red
on Home cannot accidentally end a normal session.
