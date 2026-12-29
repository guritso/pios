# Create a userspace PTY

A privileged process in an admitted terminal session can open `/dev/ptmx` with `O_RDWR` to allocate a **new private terminal**. It cannot attach to somebody else's shell, select a slave by number or connect to a network PTY. A graphical Terminal uses this ABI rather than treating output as a sequence of command replies.

1. Open the master. Set nonzero rows/columns with `TIOCSWINSZ`; read them back with `TIOCGWINSZ`.
2. Call `ioctl(master, PTM_START, NULL)` for a login `/bin/sh`, or pass `struct ptm_exec` with a program, argv and environment. The return value is the child PID. The child has its own process group and ordinary tty descriptors 0/1/2 on the slave. A second start on this master returns `EBUSY`.
3. Read output and write keystrokes on the master. Both directions are nonblocking. Preserve unaccepted bytes on a partial write or `EAGAIN`; do not busy-loop. With ISIG, Ctrl+C signals the **slave foreground group**, not the renderer. Resize notifies it with SIGWINCH.
4. `PTM_WAIT` accepts a timeout in milliseconds (zero polls). Returned bits are `PTM_OUTPUT`, `PTM_HUP` and, for the exclusive input owner, `PTM_INPUT`. Zero means timed out/no events. Waiting does not consume data.
5. On HUP drain remaining bytes, then read EOF; writes return `EPIPE`. Wait for the PID to collect its exit status. Explicit close, owner exit or owner exec hangs up the session. The exclusive master cannot be duplicated or passed on to a child.

The public declarations live in [termios.h](../include/pios/termios.h); [the ARM client fixture](../tests/ptmx_client.c) includes complete read/write loops. `spawnve_flags(..., SPAWN_NEW_PGROUP)` is available for launching a separate group; it does not transfer the controlling tty or framebuffer. Input routing and screen presentation are separate [display-server](display-server.md) responsibilities.

`make check-ptmx` checks the guest ABI, backpressure, interrupt routing, exit and cleanup under ARM emulation. See also [shell sessions](sessions.md) and [connecting over SSH](terminals.md).
