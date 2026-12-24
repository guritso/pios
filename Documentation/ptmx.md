# Userspace terminal masters

Opening `/dev/ptmx` with `O_RDWR` allocates a new private terminal. It does **not**
attach to an existing local or SSH session. Its slave uses the same line
discipline and job-control implementation as an SSH PTY: a process sees ordinary
terminal descriptors on stdin, stdout, and stderr, not a command RPC or pipes.
The ABI is in `include/pios/termios.h`.

1. Open the master. The opening process must already belong to an admitted TTY.
   Set its size with `TIOCSWINSZ` (nonzero rows/columns, optional pixel
   dimensions); read it back with `TIOCGWINSZ`.
2. `ioctl(master, PTM_START, NULL)` starts a real login `/bin/sh`, including
   normal login profiles. Alternatively pass a `struct ptm_exec` with an ELF
   path, argument vector/count, and environment. The program starts in its own
   process group on the new slave. The caller is its parent and receives its
   PID; starting a second program on the same master returns `EBUSY`.
3. Read bytes from the master for rendering. Write keyboard bytes to it. Reads
   and writes are nonblocking: consume positive partial counts, retry `EAGAIN`
   after making progress, and do not discard unwritten input. With ISIG set,
   VINTR (normally byte 3) goes to the **slave foreground group**, not the
   process displaying it or the outer console. In raw mode it remains data
   when the slave disables ISIG. Resize notifies the foreground with SIGWINCH.
4. `ioctl(master, PTM_WAIT, timeout_ms)` waits for output (`PTM_OUTPUT`),
   hangup (`PTM_HUP`), or keypad data (`PTM_INPUT`, only for the current
   exclusive input owner). A zero timeout just checks readiness. A timeout
   returns zero. The call does not read or consume events. Use it to sleep
   between renders, not to sample the framebuffer.
5. Drain unread output even when HUP is reported. The master then reads EOF
   (0) and writes return `EPIPE`. Call `wait` on the returned PID for the
   process exit status. Explicit close, owner exit, and exec of the owner
   hang up and clean up the private session. The master cannot be duplicated,
   inherited, opened by session number, or accessed through the network PTY
   interface. Per-terminal buffers live only while in use.

## Process groups, input and presentation are separate

`spawnve_flags(path, argc, argv, envp, SPAWN_NEW_PGROUP)` requests a new
process group atomically; the child's PID is its group ID. This does not move
the parent, change the controlling TTY, or reserve a framebuffer. A launcher
can therefore wait for its client without receiving signals sent to the
client's group. Existing spawn calls keep their previous semantics.

The generic `sys_waitpid(pid, &status, WAIT_NOHANG)` returns the PID and
PiOS exit status for a terminated child, zero while a matching child is
alive, or `ECHILD` if there are no matching children. PID -1 checks all
direct children; a positive PID selects one. Options zero blocks. As with
the old wait call, a controlling shell can also observe stopped jobs.
The existing two-argument `SYS_WAIT` ABI does not change.

`INPUTIO_ROUTING` on an owned `/dev/input0` allows a foreground client to
request raw `#` (`INPUT_ROUTE_HASH`) and/or control keys
(`INPUT_ROUTE_INTERRUPT`), including short red as a Ctrl+C event. The owner
decides whether to forward that to a PTY or interpret it as a window action.
The flags reset on close. System recovery chords and long red for power
remain reserved. Neither facility depends on an executable name.

The fullscreen renderer is a **user application**. On the single-owner
framebuffer backend a launcher yields the framebuffer/input to the child and
reacquires them when it exits. This is not compositing. A compositor can own
the display and route input/events to client surfaces instead, without changing
the shell, PTY, or process-group interface. A terminal is not a window manager.

Run `make check-ptmx` for the ARM userspace ABI, backpressure, signals and
cleanup tests; see `pios-repository/apps/terminal/README.md` for the graphical package.
