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
SIGINT to members of that group on the same tty. The initiating shell
remains available. No background job syntax, job suspension or PTYs yet.

Standard output and standard error both initially target the same console.
Short replies remain inline. With a slow reader, writers block and resume
at the first unsent byte. The terminal drains text through foreground
polls and hex-encodes chunks containing NUL, the protocol separator or
non-ASCII bytes. The Arch client decodes these to stdout. The phone
displays unsupported glyphs as question marks. Terminal history is bounded.
A disconnected session does not retain a permanent transcript.

For comparison see [execve](https://man7.org/linux/man-pages/man2/execve.2.html),
[process groups](https://man7.org/linux/man-pages/man2/setpgid.2.html) and
[Linux input](https://docs.kernel.org/input/input.html).
