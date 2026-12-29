# Using the resident shell

Each local virtual terminal, interactive SSH login and graphical terminal PTY has its own shell, working directory, environment and foreground process group. See [connect over SSH](terminals.md), [physical keys](keypad-console.md) and [startup files](shell-profiles.md).

## Commands and variables

Login `PATH` is `/usr/bin:/bin`; those paths expose the same registered executables. A plain name does not search the current directory. Use `./app`, `/sd/app.elf`, or set a colon-separated `PATH` of absolute directories. `run NAME [ARG...]` is the compatibility command: it tries the working directory, then `/bin`, and prints the child's exit status. `help` lists builtins and registered commands, not every directory on `PATH`.

```sh
export THEME="dark blue"
echo "$THEME"
MODE=test env
unset THEME
```

A bare assignment is local unless the variable was already exported. A prefix assignment applies to the following command only. Single quotes preserve literals; double quotes allow expansion. `$NAME`, `${NAME}`, `$?` and an initial unquoted `~` are supported. The resident parser does not implement globbing, command substitution, shell functions or general POSIX compound commands. `cd` without an argument uses `HOME`.

## Pipes, redirection and jobs

```sh
echo one two | wc -w
ps | grep sh
echo first > /tmp/example
echo second >> /tmp/example
cat < /tmp/example
```

External pipeline stages run concurrently in one process group; writing after the downstream reader closes signals the writer with SIGPIPE. Redirections are applied left-to-right, after pipe endpoints: `>file 2>&1` sends both streams to the file. Builtins are not run in pipeline subshells. Up to eight pipes of 4 KiB each are available system-wide. The packed NOR build needs the optional signed `coreutils` for `head` and `tail`.

For example, with the optional `bench` app installed:

```sh
bench stress forever > /tmp/bench.log 2>&1 &
jobs
fg %1
```

Use the job number actually printed. Ctrl+C interrupts the foreground group; Ctrl+Z suspends it, `bg %1` continues it in the background and `fg %1` brings it back. `kill PID` targets one process, `kill %1` its group, and `wait %1` waits for that job. A terminal read by a background group stops it with SIGTTIN. `/bin/jobs` is the separate file-copy report. Jobs normally receive SIGHUP on disconnect; `disown %1` stops tracking one, and `nohup` can launch a process that ignores SIGHUP. Disconnect is not persistence across reboots.

## Input and ABI limits

- A PTY or script line accepts 511 input bytes. An overlong line is rejected, not executed in part; Ctrl+U resets an overlong interactive line. The LCD editor and legacy framed command interface have a separate 111-byte limit. The parser bounds each stage to 12 words (including the command) and 512 decoded bytes including terminators.
- In a terminal, Ctrl+D on an empty canonical line supplies EOF. Try `stty size`, `stty -echo` or `stty sane`. With ISIG disabled, Ctrl+C is data; with input translation off use LF to submit a recovery command. Nonzero VTIME is not supported. See [termios.h](../include/pios/termios.h).
- Userspace apps can create a [private PTY master](ptmx.md). The legacy bridge also offers session-framed I/O via `@pty` and `@io`; these are host protocol messages, not shell commands. An SSH terminal does not use the legacy protocol. For the program-entry ABI see [applications](apps.md).
