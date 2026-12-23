# pifetch

A read-only system summary for PiOS, packaged as an ordinary ARM application.

```sh
pkg -Sy
pkg -S pifetch
pifetch
```

On the small LCD, the compact ASCII pi sits above the readings. A terminal
reporting at least 52 columns gets a larger pi beside them. Data sent to a
pipe or file has no logo or terminal escapes. Use `--plain`, `--no-color`,
`--logo` or `--width 12..160` to override the presentation. The local LCD
uses plain text; compatible PTYs get cyan accents unless `NO_COLOR` is set
or `TERM=dumb`. No desktop, fonts or runtime packages are required.

The kernel banner identifies the guest rather than the host PC. RAM and swap
are reported as used / total KiB; inactive swap tiers are omitted. The SD
value is the mounted block device's capacity, not its free space; running
the app does not scan the FAT for free clusters. Packages is the count from
the installed-package listing, including built-ins, not the server catalog.
Link and IPv4 come from the active network status; a disconnected guest does
not acquire or invent an address. Battery voltage and estimated charge
(marked `~`) require a usable sample from the battery driver. Unknown fields
are omitted rather than populated with placeholder measurements.

Build from the repository root with `make -C apps/pifetch`. With a current
ARM kernel in `build/`, run `make -C apps/pifetch check` to launch the actual
package ELF on a disposable FAT card in the ARM emulator. The optional
`make -C apps/pifetch check-pty` uses the local fixture transport in
`build-legacy/` to verify that a real PTY supplies its width to the app,
including ANSI color on a normal PTY and plain output with NO_COLOR set.
