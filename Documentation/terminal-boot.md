# Boot console and message of the day

The physical console reports actual initialization and service results with
`[ OK ]` for completed operations, `[....]` for asynchronous starts or mounts,
and `[FAILED]` for real failures. Completed operation markers are green,
failed markers are red; the operation names remain normal text. This includes the driver and process
initialization, FAT mount policy and swap, registered services, the scheduler
and the real local login session. Boot status occupies its own screen without
a shell prompt. At the handoff the startup display is cleared; the terminal's
history begins with the prompt. Startup status is
never copied into shell scrollback. It does not replace the original diagnostic records in
`dmesg --all`, and do not claim that a service has started until its own
lifecycle reports that it is active. The normal display refresh path sends
frames; there is no additional startup polling, waiting or simulated progress.
Operations still pending at the local login continue normally without delaying
the prompt or injecting messages into a running terminal. Their genuine
completion remains available with service status and `dmesg --all`. ARM emulation reports events
from its own actual initialization, not physical hardware it does not have.

On a handset, kernel log timestamps measure elapsed milliseconds from the
real boot-console start. Existing scheduler timeouts and task deadlines retain
their original time origin.

Interactive SSH logins show the running kernel release, uptime, memory
and network details before the prompt. Optional text from `/etc/motd`
on the card follows the summary. An empty file suppresses the greeting.
Local consoles, nested shells, SSH commands and SFTP skip this output.
Bluetooth status changes go to the kernel log. Pairing prompts stay local.

## Root login directory

The handset VTs and authenticated SSH sessions start as `root` with
`HOME=/root`, `USER=root` and `LOGNAME=root`. The account directory is
backed by `/sd/root`. On a healthy writable card, login creates the directory
if missing. An existing directory and its contents are preserved. When the
home cannot be opened (for example, no card), the actual working directory
is `/tmp`, not a fictitious `/root`; the account's `HOME` is unchanged.

`cd` with no argument goes to the current value of `HOME`. Unquoted `~` and
`~/subdir` expand to that value. An unset `HOME` makes bare `cd` report an
error without changing directory. Successful changes are silent in the
physical terminal and SSH. The old framed command client retains its
compatibility acknowledgment.
