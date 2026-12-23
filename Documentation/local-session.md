# Local graphical login

The default PiOS boot target is the text console (`tty1`). For a graphical
login, configure the executable for the local seat, analogous to selecting
a graphical session in Linux. This is independent of the window manager:
the kernel does not need to know which compositor or application starts.

## Enable

Install the desired graphical session package first. For PiOS Desktop:

```sh
pkg -Sy
pkg -S desktop
pkg -S terminal
pkg -S files
mkdir /etc/pios
echo /bin/desktop --session > /etc/pios/session.conf
```

Create `/etc` first if it does not yet exist; if `/etc/pios` already exists,
skip `mkdir`. Both paths are backed by the SD card. On the next boot the
primary native login shell starts the configured executable as an ordinary
foreground child, after the normal startup profiles. The local login
already provides `DISPLAY=:0`; no extra daemon is needed. If you change the
file while the shell is running, it takes effect on the next login.
The selected session waits for the actual pending storage mount and package
registry restoration, if necessary; it is then launched once. A failed or
cancelled mount releases the wait and leaves the normal console available.

`session.conf` contains one absolute executable path and optional literal
arguments separated by whitespace. Blank lines and lines beginning with `#`
are ignored; a `#` at a word boundary begins a comment. There is no shell
expansion, quoting, piping, redirection or background launch. The entire file
is limited to 511 bytes, and more than one command line is rejected before
anything is launched. For example:

```text
# Select the local graphical session
/bin/desktop --session
```

This applies only to the primary native `tty1` login (not tty2–tty4, SSH,
graphical terminal PTYs, or scripts). Unlike putting a desktop command in
`/etc/profile`, it cannot inadvertently start a compositor for every shell.

While the primary login is selecting and starting a session, the actual
boot progress remains on the LCD. The first client framebuffer submission
replaces it directly; an open framebuffer alone does not clear the screen.
If the session fails, needs terminal input, or returns to the shell, the
native terminal appears with its MOTD and any genuine diagnostic output.
SOS recovery and the power menu remain available during the handoff.

## Recovery and disable

SOS+OK (or the existing Fn fallback) suspends the foreground graphics job and
returns to the same native shell. Use `jobs` then `fg %N` to resume it. To end
a suspended graphical session, terminate the listed process with `kill PID`
and resume it with `fg %N` so it handles the pending termination.

If the configured program is missing, invalid, or exits, the normal shell
prompt becomes usable and the session is not respawned by that shell. If the
SD card is absent, PiOS simply uses the text console.

To return to text-only boot:

```sh
rm /etc/pios/session.conf
```

An empty file also disables graphical login. This changes only the selected
local login target, not installed packages or any remote login.

## Verification

`make check-local-session` uses disposable SD images and the real ARM login,
shell, window server, and physical-key emulation, rather than a simulated
session parser.
