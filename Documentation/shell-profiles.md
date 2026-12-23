# Shell startup files

The handset virtual consoles and interactive SSH login shells use the same
PiOS shell. Each login reads `/etc/profile`, then `$HOME/.profile`. An interactive
shell (including an interactive non-login shell) also reads the file named by
`ENV`, after expanding its environment-variable references. The usual root
home is `/root`. These directories map to the microSD card; absent startup
files are skipped. Existing files are never replaced by card provisioning.

For example, to configure the prompt and set variables for the current user,
create `/root/.profile`:

```sh
PROMPT_STATUS_COLOR=0
export ENV=$HOME/.shrc
```

The status color is enabled by default for logins. A zero setting or
`unset PROMPT_STATUS_COLOR` leaves the ordinary monochrome prompt. Legacy
non-login terminals remain plain unless explicitly configured. Variables
in sourced files are executed by the actual shell; `export` passes them to
child processes.

Only the `# Shell startup files

The handset virtual consoles and interactive SSH login shells use the same
PiOS shell. Each login reads `/etc/profile`, then `$HOME/.profile`. An interactive
shell (including an interactive non-login shell) also reads the file named by
`ENV`, after expanding its environment-variable references. The usual root
home is `/root`. These directories map to the microSD card; absent startup
files are skipped. Existing files are never replaced by card provisioning.

For example, to configure the prompt and set variables for the current user,
create `/root/.profile`:

```sh
PROMPT_STATUS_COLOR=0
export ENV=$HOME/.shrc
```

The status color is enabled by default for logins. A zero setting or
`unset PROMPT_STATUS_COLOR` leaves the ordinary monochrome prompt. Legacy
non-login terminals remain plain unless explicitly configured. Variables
in sourced files are executed by the actual shell; `export` passes them to
 marker turns red after an unsuccessful command; `echo $?`
prints its numeric exit status. A successful command restores the normal
marker, and commands that only change state do not print a generic `OK`.
Programs still report their own errors. Plain `ls` on a terminal displays
`..` if the directory is empty; pipelines and redirected output remain
empty so scripts do not mistake the marker for a directory entry.

An interactive non-login shell skips the login profiles. Ordinary `sh -c`,
shells reading scripts via a pipe, and SSH command requests do not implicitly
execute startup files or print the MOTD.

## Source files explicitly

```sh
. /root/.profile
. ./settings.sh
```

The POSIX dot builtin executes in the calling shell, so variables and working
directory changes persist. A name without a slash is searched in `PATH`;
use `./file` to explicitly select a file from the current directory. A
missing explicitly sourced file reports an error.

PiOS currently executes newline-delimited commands using its own shell
parser. Blank lines and comments (including comments after whitespace) are
accepted in source files. This is not a claim of complete POSIX shell language
support: multiline compound statements, functions, command substitution and
positional arguments to dot are not implemented. A malformed or oversized
source line is not silently truncated or partially executed; file read errors
and excessive nested source depth are reported. Source nesting is bounded to
four files to stay within the shell's small process stack. Input buffers use
one private page allocated only when a real source file is opened.

## Execute a script in its own process

```sh
sh ./settings.sh
./settings.sh
./settings.sh first second
```

Explicit `sh FILE` and the command shell's executable-format fallback
run a child shell rather than sourcing commands in the parent. The child
uses the normal inherited descriptors, working directory and exported
environment, and returns its last command's status (or `exit N`). It does not
load interactive startup files. The calling shell's local variables and
working directory remain unchanged. Script arguments support `$0` through
`$9` and `$#`; other positional expansions are not implemented.

Direct invocation first attempts the ordinary ELF loader; only a format
failure on a regular ASCII or UTF-8 text file is eligible for interpretation.
For a direct shebang, the supported interpreter is `/bin/sh` (no shebang
options). Explicit `sh FILE` uses the selected PiOS shell regardless of a
shebang comment. FAT has no Unix executable mode bit. This is userspace
shell fallback, not general kernel `execve` script support. The grammar
remains the newline-delimited subset described above.
