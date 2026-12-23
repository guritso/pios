# Screenshot for PiOS

Install the `screenshot` package, then run:

    screenshot

PiOS prints the exact saved path, for example
`/sd/pictures/screenshot/shot-00003e80-000.png`. The app creates the two
directories if missing and never replaces an existing file. It writes a
temporary `.part` file and only gives it the final PNG name after a successful
flush; a failing card may retain the temporary file. The image is a
standard 160×128 lossless PNG. It includes the last submitted game frame and
any composited performance HUD. Run it from an SSH shell while a game owns the
screen; screenshot does not open, take over, or pause the game's framebuffer.
A writable, mounted microSD is required. An old kernel reports the missing
capture ABI without creating a file.

On a PiOS build with the local shortcut, hold **SOS** and tap **0**. The
console runs this same package in the background. The active game or terminal
keeps its input and focus. A held key does not repeat, and an ongoing capture
is not duplicated. No PC, companion, Bluetooth, or SSH is needed. The PNG
stays on the card unless you explicitly copy it. If the package is absent,
the shortcut reports that locally; it never attempts a network install.

Version 1.1 adds a 120 ms backlight pulse after a PNG has been successfully
saved. It works over any foreground application without changing the frame,
competing with the HUD, taking input focus, or waking a dimmed/blank screen.
The driver restores the current configured brightness even after the process
exits. Kernels without the optional light-pulse API still save the PNG.

## Copy over SSH

With an SFTP-enabled PiOS kernel, use the path printed by the app. In an
Arch terminal, modern OpenSSH `scp` copies the PNG directly:

    scp root@VITA:/sd/pictures/screenshot/shot-00003e80-000.png .

For a file picker or an interactive session, connect to `sftp://root@VITA`
and open `/sd/pictures/screenshot`. Capturing a frame is still a separate
operation; copying an existing screenshot does not take a new one.

On kernels without the SFTP subsystem, from the PiOS checkout:

    python3 tools/screenshot_fetch.py root@VITA

This takes a new screenshot and saves a PNG locally. Pass the path printed by
PiOS as a second argument to download one that already exists:

    python3 tools/screenshot_fetch.py root@VITA /sd/pictures/screenshot/shot-00003e80-000.png

Use `-p PORT`, `-o FILE`, or `-F CONFIG` if needed. OpenSSH retains its own
authentication and host verification. The helper uses a PTY shell rather
than an exec, SCP, or SFTP request. Existing local output is never overwritten.

For protocol use, `screenshot --base64 PATH` emits a
`PIOS-PNG BEGIN <size>` line, Base64 body, and
`PIOS-PNG END <crc32>` line. The helper validates both length and CRC32 before
writing. Saved-shot export also works on older builds that can read the card.

## Build and validate

`make -C apps/screenshot` builds the installable `build/screenshot.elf`. The
capture feature uses `SYS_DISPLAY_CAPTURE` from the corresponding kernel,
returning the last completed LCD submission as top-down logical RGB565. Only a
process in an attached PiOS shell session can request this read-only snapshot.

After building the PAN test kernel (`make pan-test-build`) and the Breakout
and HUD packages, `make -C apps/screenshot check` exercises the exact app
in the ARM guest, including an OpenSSH export of a live game with HUD.
