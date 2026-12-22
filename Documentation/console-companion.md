# Vita console companion for Arch

Run the companion on the PC when the phone's **SOS+0** screenshot or **SOS+5**
media-remote shortcuts should affect that PC. It uses the existing Bluetooth
PAN and OpenSSH connection. Nothing runs or listens on the PC by default.

## Start

1. Connect the PiOS build that exposes `/proc/console-actions`. Use the same
   Arch login and SSH destination/identity that you already use for the Vita.
   Verify the Vita's host key before first use and enroll it in your OpenSSH
   known hosts. This helper rejects unknown or changed host keys and never
   prompts for a password. An unlocked SSH agent or the existing login key
   must work.
2. For screenshots, install the signed `screenshot` package on the Vita
   (`pkg -Sy` then `pkg -S screenshot`) and mount a writable SD card.
3. From the project checkout on the **Arch desktop**, run as your normal user:

~~~sh
python3 tools/console_companion.py vita
~~~

`vita` stands for your already configured OpenSSH host alias, not a new service.
Alternatively pass `root@VITA_IP` directly. To use a different local screenshot
directory or select a particular identity, for example:

~~~sh
python3 tools/console_companion.py -i ~/.ssh/id_ed25519_vita -o "$HOME/pictures/pios-screen" root@VITA_IP
~~~

`-F` selects an existing OpenSSH configuration, `-p` a port. Press **Ctrl+C**
to stop. If the host link drops, restart after it returns; old button presses
are not replayed.

## Shortcuts

- **Hold SOS and press 0**: the PC requests a real capture from the Vita's
  screenshot package. The device saves the file under `/sd/pictures/screenshot`;
  the PC downloads the PNG, verifies its size and CRC32, and saves a second
  copy in `~/Pictures/pios-screen` (or `-o`). Existing local files are never
  overwritten. A capture is made when the helper receives the event, not
  necessarily at the instant the key was pressed. An unavailable framebuffer,
  package or card yields an error instead of a substitute image.
- **Hold SOS and press 5**: the Vita toggles media remote mode. In that mode
  play/pause, previous/next and volume keys control the desktop. Media
  transport uses `playerctl`, or the first MPRIS player by service name via
  `busctl --user`. Volume uses `wpctl` on PipeWire's default output (5%
  steps, capped at 100%). A missing player or tool is reported on the PC.
  This is not mouse emulation or arbitrary PC command execution.

The PC polls the read-only action journal once a second over one SSH session.
Use `--interval SECONDS` to adjust (0.1 to 60). A screenshot uses a second
short-lived authenticated connection with the same host-key and identity
options. SSH forwarding is disabled. No new network service or privileged
helper is required. The first snapshot establishes a baseline; subsequent
snapshots contain at most 16 physical actions. If the PC misses an entire
window it discards the ambiguous backlog and resumes from the new head.

For isolated host-side validation, run `python3 -B tests/console_companion.py`.
It exercises baseline/replay, sequence wrap and overflow, fixed media commands,
and fetching a verified image through the actual CLI against a simulated peer.
