# Process environments and terminals

The ARM shell passes an independent environment to each program.
The second env invocation omits MODE.

```sh
export THEME="dark blue"
echo "$THEME"
MODE=test env
env
unset THEME
echo '$THEME'
```

A bare assignment defines a shell variable. Assigning an already exported
name keeps it exported. Use `export NAME` to pass a local variable to future
children. Unquoted and double-quoted words expand `$NAME` and braced names.
Single quotes suppress expansion. The lexer does not implement field
splitting, command substitution, globbing or pipelines. PATH retains the
absolute-directory rule. The local shell exports DISPLAY=:0. Other shells
start with only PATH=/bin.

## User ABI

Use `_start(int argc, char **argv, char **envp)` and initialize the
[environment runtime](../usr/env.h) with `env_init(envp)`. Link usr/user_rt.c.
Use `getenv`, `setenv`, `unsetenv` and `environ` within the process.
Mutating calls return zero or a negative PiOS errno. Do not retain pointers
across mutations. The entire vector allows 16 entries and 384 bytes of
strings including terminators. The kernel checks user pointers and bounds
before loading or replacing a program.

`spawnve(path, argc, argv, environ)` creates a child. `execve(path, argv,
environ)` replaces the calling image. Syscalls 45 and 46 take path, argc,
argv, envp in r0 through r3. The new image receives argc, argv, envp in
r0 through r2. Legacy calls 12 and 14 supply an empty environment. The old
display flag syscall 44 is retired. Rebuild applications that used it.

## Foreground execution

Each top-level shell command starts a process group. Its descendants inherit
the PGID across spawn and exec. SYS_GETPGRP returns the calling PGID.
The tty tracks the active group for a foreground request. Ctrl+C sends
SIGINT to members of that group on the same tty. The shell waits for that group, including silent graphical programs.
Ctrl+Z requests SIGTSTP. On the phone hold Dial for 600 ms, release it
and press 9 to suspend or 2 to interrupt. Stopping a display owner gives
tty1 the screen and keys back. Its device descriptors stay exclusive.
Restoring the last frame requires a temporary 40 KiB allocation. If memory
is exhausted the next application frame redraws the display.

## Shell jobs and streams

Run each example in a fresh top-level ARM shell. The numbers in brackets
are local job numbers. The second number printed by the shell is the PID.

```sh
bench stress forever > /tmp/bench.log 2>&1 &
jobs
fg %1
```

Press Ctrl+Z, then try the following commands.

```sh
bg %1
kill %1
wait %1
```

`kill PID` targets one process. `kill %N` targets its group. A bare
`wait` waits for all tracked jobs. Ctrl+C during a background wait
interrupts the wait and leaves the job running. A terminal read from a
background group stops it with SIGTTIN. `jobs` collects completed entries
and falls back to the file-copy report when there are no shell jobs.
Use `/bin/jobs` for that report at any time.

```sh
echo first > /tmp/example
echo second >> /tmp/example
cat < /tmp/example
DISPLAY=:0 breakout --verbose 2> /tmp/game.log
nohup env DISPLAY=:0 breakout >/dev/null 2>&1 &
```

The shell applies redirections left to right. `2>&1` duplicates the current
stdout descriptor. `&` returns the prompt and keeps output connected unless
redirected. The display remains visible independently of stdout. Plain jobs
receive SIGHUP when the owning session closes. `disown %N` removes a job
from tracking and the shell's hangup list. `nohup` ignores SIGHUP across
exec and appends terminal output to nohup.out in the working directory.
After hangup the kernel detaches surviving console descriptors to /dev/null.
Reboot ends all processes.

This is a line-oriented protocol without a PTY. A pending foreground
command cannot receive additional interactive stdin lines from the client.
Use file redirection for stdin. Background launch applies to external
programs in the top-level shell. There are no subshells for asynchronous
builtins. The existing top and ping display loops still use their clients.

## Terminal transport

Standard output and standard error both initially target the same console.
Short replies remain inline. With a slow reader, writers block and resume
at the first unsent byte. The terminal drains text through foreground
polls and hex-encodes chunks containing NUL, the protocol separator or
non-ASCII bytes. The Arch client decodes these to stdout. The phone
displays unsupported glyphs as question marks. Terminal history is bounded.
A disconnected session does not retain a permanent transcript.

`@stop ID` requests suspension and `@drain` returns queued background
bytes as hex for the selected terminal. A full queue blocks the writer.
The phone and emulator drain it periodically. The temporary Python client
drains at the prompt and during foreground waits. GNU Readline also drains
while idle until the first key. Libedit lacks that idle callback. Redirect
high-volume background output to a file or /dev/null.

For comparison see [execve](https://man7.org/linux/man-pages/man2/execve.2.html),
[process groups](https://man7.org/linux/man-pages/man2/setpgid.2.html) and
[Linux input](https://docs.kernel.org/input/input.html).
