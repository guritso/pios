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
splitting, command substitution or globbing. PATH retains the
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
Ctrl+Z requests SIGTSTP. At the physical terminal, tap the left softkey
and then 9 to suspend a foreground terminal program. Red interrupts a
graphics owner; Fn+OK suspends it and selects tty1. Stopping a display owner gives
the local terminal the screen and keys back. Its device descriptors stay exclusive.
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

## Pipelines

```sh
echo one two | wc -w
ps | grep sh
cat /proc/tasks | head -n 4 | tail -2
cat | grep hello
```

In the last example, type lines and press Ctrl+D on an empty line to
finish. A pipeline launches external programs concurrently, gives them
one process group, closes unused descriptors on spawn and waits for all
members. A closed downstream reader triggers SIGPIPE. File redirection
overrides pipe endpoints. Builtins do not run in subshells. Up to eight
pipe objects are available system-wide, each with a 4096-byte buffer.
The shell line holds 111 ASCII characters. Quoted bars stay literal.

`grep` matches literal text, with optional `-F`. `head` and `tail` take
`-n N` or `-N`. `wc` accepts one of `-l`, `-w` and `-c`. Each filter
reads stdin or one file. The grep line and tail window each have 4096
bytes of storage. Exceeding that space reports E2BIG. `cat FILE` streams
unmodified bytes in a PTY or pipeline. The message API retains paged
text output for the small display.

## PTY transport and ABI

A private session can switch from command mode to a PTY. The bridge routes
the master by session generation. The slave is the ARM shell's console on
fds 0, 1 and 2. The public interface is the session transport. There is no
user-openable /dev/ptmx or devpts filesystem. The two ends communicate
with bounded queues and backpressure.

- `@pty RRRRCCCC` opens or resizes the session. Each dimension has four
  hexadecimal digits. A resize delivers SIGWINCH to the foreground group.
- `@io` plus up to 54 hex-encoded bytes writes input and reads output.
  A reply starts with + for open or - for EOF, then the accepted byte
  count in two hex digits and up to 102 hex-encoded output bytes. Retain
  unaccepted input and poll with no payload to drain. Do not replay an
  exchange after connection loss.
- Command mode still supports `@wait`, `@intr`, `@stop` and `@drain`.
  PTY sessions deliver signals through input bytes and share one stream
  for visible output from all jobs. Ctrl+C interrupts the foreground group,
  Ctrl+Z stops it and Ctrl+D delivers canonical EOF.
- On a local VT, use OK to send a canonical line. Tap the left softkey and
  then 3 for EOF. In raw mode the keypad emits bytes (arrows are ANSI escape
  sequences). Graphical programs keep their raw key-event device. See the
  [physical terminal keymap](keypad-console.md).

See [termios.h](../include/pios/termios.h) and [user.h](../usr/user.h).
The PiOS ABI implements TCGETS, TCSETS, TCSETSW, TCSETSF, TIOCGWINSZ,
TIOCSWINSZ and TIOCGPGRP. The discipline handles ICRNL, OPOST/ONLCR,
ICANON, ECHO, ISIG, erase, kill, EOF, interrupt, quit, suspension
and VMIN. Nonzero VTIME is rejected. Try `stty size`, `stty -echo` and
`stty sane`. Raw mode disables signal interpretation. With a raw shell,
send LF to submit `stty sane`. Interactive top and ping use ARM timer
waits. On a PTY, `top` draws changed rows in the alternate screen. The PTY
restores the main screen when the foreground owner stops or exits (`q`
or Ctrl+C for `top`), even
with pending output. `clear` also asks compatible clients to erase their
scrollback. The shell prompt shows the working directory followed by ` $`,
using `~` for the home directory. The legacy message API still provides
individual samples.

For comparison see [execve](https://man7.org/linux/man-pages/man2/execve.2.html),
[process groups](https://man7.org/linux/man-pages/man2/setpgid.2.html) and
[Linux input](https://docs.kernel.org/input/input.html).

The ARM shell accepts up to 511 input bytes per PTY or script line. It
rejects an entire line that exceeds this budget rather than executing its
prefix. Ctrl+U resets an overlong interactive line. The LCD keypad editor
and the legacy command-message clients retain their separate 111-byte
limit. The ABI still bounds each parsed launch to 12 arguments and 512
bytes of argument strings, including terminators.
