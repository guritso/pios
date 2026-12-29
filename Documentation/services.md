# Run an application as a service

On PAN builds, `/bin/serviced` runs separately from the LCD and SSH shells. It supervises user-mode programs, not kernel drivers. Listing or starting a service does not give it a terminal or the requester's environment.

## Define and run a unit

Place a file named `/etc/services/my-worker.conf` on the card. This example assumes you already installed an executable named `my-worker`:

```ini
exec=/bin/my-worker
arg=--background
restart=on-failure
restart_ms=1000
cwd=/root
log=/var/log/my-worker.stdio.log
```

```sh
service --reload
service my-worker start
service my-worker status
service my-worker enable
```

`--reload` discovers definitions without restarting running services. `start`, `stop` and `restart` request a change **now**; use `status` or `service --status-all` to see the actual state and PID. `enable`/`disable` only create/remove the empty `/etc/services/NAME.enable` marker for the **next boot**. User units may be managed from an authenticated SSH shell; changing the native Bluetooth or SSH service itself requires a local console.

**Unit syntax:** `exec=` is required and absolute. Repeat `arg=` for literal arguments (up to 11 after the program name); no shell or glob expansion. Optional `cwd=` and log paths are absolute; `log=none` discards output. Use 1–15 lowercase letters/digits with `.`, `_`, `-` also allowed after the first character. Native service names are reserved. Defaults are no automatic restart, `/root` (fallback `/tmp`), and `/dev/null` for standard streams. The root supervisor supplies account defaults and `PIOS_SERVICE=NAME`.

**Restart:** `no`, `on-failure`, or `always`; the delay defaults to 1,000 ms and cannot be below 100 ms. Each unit has its own process group. A stop sends SIGTERM, then SIGKILL to remaining group members after up to three seconds. The supervisor waits for requests, children or deadlines rather than polling the card.

## Bounded logs

Use exactly `log=/var/log/NAME.log` or `log=/var/log/NAME.stdio.log` for automatic rotation. The latter separates captured stdout/stderr from an app's own `NAME.log`; do not give two writers the same FAT file. Active segments are capped at **32 KiB**, with one previous generation in `NAME.log.archive/previous.log` or `NAME.stdio.log.archive/previous.log`. An already oversized file can be preserved whole on its first rotation. Other explicit paths append **without this size policy**.

The rotation directory is owned and marked by the logger. Unowned files are not replaced. Collision, full storage or I/O error can produce a short write or failure rather than silently truncating old logs. The previous segment is readable while running; stop the service before opening the active FAT writer for inspection. Lifecycle events also go to `dmesg`.

[Unit parser/supervisor](../usr/service_user.h) · [managed log writer](../fs/service_log.inc) · `make check-services` (ARM lifecycle and rotation fixtures).
