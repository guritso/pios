# Application services

PiOS's native Bluetooth and SSH services retain their existing cooperative
kernel lifecycle. Applications use a separate **user-mode supervisor**,
`/bin/serviced`, started by init once, independently of any local or SSH
terminal. The kernel service registry only transports authenticated lifecycle
requests and exposes the published state. It does not parse service files or
run application policy.

## Define a service

Place a plain text unit at `/etc/services/NAME.conf` on the microSD. Use a
lowercase name of at most 15 characters (the current process-name ABI), with
letters, digits, and internal dots, underscores or dashes. Names reserved by
the native service registry cannot be reused.

Example `/etc/services/my-worker.conf`:

```ini
exec=/bin/my-worker
arg=--background
restart=on-failure
restart_ms=1000
cwd=/root
log=/sd/my-worker.log
```

Each `arg=` line is a literal argument; no command expansion, globbing, or
shell syntax is evaluated. The executable must be an absolute path. A service
may be any compatible installed package or executable on the SD card. By
default the working directory is /root (or /tmp with no home), PATH=/bin,
stdin/stdout/stderr are /dev/null, and restart=no. An explicit log path
appends the application's stdout and stderr to a file. The supervisor logs
lifecycle changes to dmesg regardless of that setting.

The restart policy can be `no`, `on-failure`, or `always`. The configurable
restart delay must be at least 100 ms to avoid a failing service consuming
the scheduler. Each service has its own process group; stop requests send
SIGTERM, wait up to three seconds, and then send SIGKILL to remaining group
members. A crash or explicit stop does not leave child processes behind.
Services do not hold a tty or own the foreground display.

## Manage it

```sh
service --reload
service --status-all
service my-worker start
service my-worker status
service my-worker restart
service my-worker stop
service my-worker enable
service my-worker disable
```

`enable` and `disable` persist the boot choice via an empty
`/etc/services/NAME.enable` marker. Enabling does not start the service now;
disabling does not stop an already-running service. Reboot starts enabled
units. The config and marker are ordinary SD files, not kernel build flags.

Requests are asynchronous; status reports the actual PID/state or failure.
Start/stop/restart for user services work from SSH or a local shell.
Bluetooth/SSHD mutation still requires a local console, as before. Apps
can create their own unit and request start without a reboot. A service
manager reload discovers new definitions without restarting running services.
There are no hard-coded application names or a fixed service-count table:
metadata is allocated on demand, and memory, executable ABI and existing
file-descriptor resources bound capacity.

The supervisor sleeps in the event wait while idle. It wakes for lifecycle
requests, child exits, or the nearest restart/stop deadline; it does not
periodically rescan the SD card.
