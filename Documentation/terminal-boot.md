# From boot messages to a shell

Boot status and terminal history are separate. On the LCD, `[ OK ]` means an operation completed, `[....]` means it started or is pending, and `[FAILED]` reports an error. A pending service need not delay login. After the handoff, use `dmesg --all` to read retained kernel events, or `service --status-all` on the PAN build to see current state. The boot screen is not copied into shell scrollback.

The primary VT opens the resident shell, or starts [the configured graphical session](local-session.md). Local VTs and authenticated root SSH sessions use `USER=root`, `LOGNAME=root` and `HOME=/root`. On a writable card a missing root home can be created. If that home is unavailable, the login starts in `/tmp`; `HOME` stays `/root`. Use `pwd` to check where you are.

Only an **interactive remote login** prints the system greeting (release, uptime, memory and network summary). If present, nonempty `/etc/motd` adds text after it; an empty file suppresses the greeting. Local consoles, nested shells, SSH exec and SFTP do not print it. Configure interactive behavior in [shell profiles](shell-profiles.md); for a previous NOR boot's diagnostics see [crash reporting](crash.md).
