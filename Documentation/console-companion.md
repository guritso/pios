# Vita console companion for the Linux desktop

Run the companion on the PC when the phone's **SOS+5** media-remote
shortcuts should affect that PC. It uses the existing Bluetooth
PAN and OpenSSH connection. Nothing runs or listens on the PC by default.

## Start

1. Connect the PiOS build that exposes `/proc/console-actions`. Use the same
   desktop login and SSH destination/identity that you already use for the Vita.
   Verify the Vita's host key before first use and enroll it in your OpenSSH
   known hosts. This helper rejects unknown or changed host keys and never
   prompts for a password. An unlocked SSH agent or the existing login key
   must work.
2. From the project checkout on the **Linux desktop**, run as your normal user:

~~~sh
python3 tools/console_companion.py vita
~~~

`vita` stands for your already configured OpenSSH host alias, not a new service.
Alternatively pass `root@VITA_IP` directly. To select a particular identity:

~~~sh
python3 tools/console_companion.py -i ~/.ssh/id_ed25519_vita root@VITA_IP
~~~

`-F` selects an existing OpenSSH configuration, `-p` a port. Press **Ctrl+C**
to stop. If the host link drops, restart after it returns; old button presses
are not replayed.

## Shortcuts

- **Hold SOS and press 0**: handled entirely on the Vita by the installed
  `screenshot` package (source: `pios-repository/apps/screenshot`). The PNG stays on the
  microSD. No capture or download is requested by the companion, including
  if an older PiOS sends a legacy `shot` event.
- **Hold SOS and press 5**: the Vita toggles media remote mode. In that mode
  play/pause, previous/next and volume keys control the desktop. Media
  transport uses `playerctl`, or the first MPRIS player by service name via
  `busctl --user`. Volume uses `wpctl` on PipeWire's default output (5%
  steps, capped at 100%). A missing player or tool is reported on the PC.
  This is not mouse emulation or arbitrary PC command execution.

The PC polls the read-only action journal once a second over one SSH session.
Use `--interval SECONDS` to adjust (0.1 to 60). SSH forwarding is disabled.
No new network service or privileged
helper is required. The first snapshot establishes a baseline; subsequent
snapshots contain at most 16 physical actions. If the PC misses an entire
window it discards the ambiguous backlog and resumes from the new head.

For isolated host-side validation, run `python3 -B tests/console_companion.py`.
It exercises baseline/replay, sequence wrap and overflow, fixed media commands,
and verifies that a simulated older peer cannot trigger an image transfer.
