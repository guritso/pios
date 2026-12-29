# Use the VITA IV keypad as a desktop media remote

The [companion](../tools/console_companion.py) runs as your ordinary Linux desktop user and issues a fixed set of media commands. It polls PiOS over an **existing** PAN/SSH connection; no new daemon or network listener is installed on either machine.

1. Connect over [Bluetooth PAN](pan.md). Independently verify and enroll the VITA's SSH host key, and confirm your normal OpenSSH alias can log in without a password prompt.
2. In the checkout on the **desktop**, run `python3 tools/console_companion.py vita` (replace `vita` with that alias). `-F` selects an existing SSH config, `-p` a port and `-i` an existing identity. The helper requires a known host key and disables forwarding.
3. On the handset, hold Fn/SOS and tap **5**. OK or 5 toggles play/pause; 4/6 select previous/next; Up/Down adjust volume in 5% steps. Back or Fn+5 exits the mode. See [keypad controls](keypad-console.md) if the handset does not report the SOS chord. Ctrl+C stops the desktop process.

Track control uses `playerctl`, or the first available MPRIS player by service name with `busctl --user`. Volume uses `wpctl` on the default PipeWire sink, capped at 100%. No player/tool means no action and an error on the desktop.

`/proc/console-actions` is a read-only 16-entry journal of physical media actions, not a stream of typed text. The first poll sets a baseline; overwritten history is dropped rather than replayed. Default polling is one second (`--interval` accepts 0.1–60). Restart after connection loss. **Fn+0 is separate**: the local screenshot package stores a PNG on the handset; this companion neither requests it nor downloads it.

Run `python3 -B tests/console_companion.py` for the [isolated host test](../tests/console_companion.py): ordering, wrap/overflow, allowed actions and refusal to treat an older screenshot event as a transfer.
