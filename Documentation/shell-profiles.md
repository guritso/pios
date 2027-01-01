# Profiles and scripts in /bin/sh

Interactive login shells read `/etc/profile`, then `$HOME/.profile`, then the file named by `ENV` if set. Interactive non-login shells read only `ENV`. Missing optional files are skipped. A non-interactive `sh -c`, script, piped shell or SSH command does not read these profiles or print a login greeting.

For the root login, this `/root/.profile` keeps the prompt monochrome and selects an interactive startup file:

```sh
PROMPT_STATUS_COLOR=0
export ENV=$HOME/.shrc
```

With status color enabled (the login default), only the `$` changes to red after a failed command. `echo $?` prints the status. For a graphical session on the handset, use [the tty1 session file](local-session.md) instead of launching a desktop from a shared profile.

## Source or execute?

| Command | Where it runs |
| --- | --- |
| `. ./settings.sh` | In the current shell. Assignments and `cd` remain effective. Dot accepts one file; a name without a slash is searched in `PATH`. |
| `sh ./settings.sh first second` | In a child shell with the inherited directory, open streams and exported environment. The result is the last command's status or an explicit `exit N`. |
| `./settings.sh` | The shell tries the normal ELF loader first. A regular ASCII/UTF-8 text file can then be interpreted by `/bin/sh`. A direct shebang, if present, must specify exactly `/bin/sh` with no options. This is shell fallback, not kernel script execution. |

The resident parser reads one command line at a time. Blank lines and comments at word boundaries are allowed in scripts. Script arguments support `$0` through `$9` and `$#`; dot does not take positional arguments. Files can be nested four deep. An overlong line or file read error is reported rather than silently executing a truncated line. See [shell features and limits](sessions.md) and [the ARM profile tests](../tests/shell_profiles.py).

## Command history

Up and Down recall interactive commands after reopening Terminal, starting
a new SSH PTY or opening a local VT. The shell loads a snapshot at startup.
Each session keeps its own cursor, draft and recent commands. New sessions
see lines submitted by all shells belonging to the same UID. The default
file is `/root/.sh_history` for root or `/home/<uid>/.sh_history` for other
users. Changing HOME does not redirect history writes.

A command identical to the last saved one is not saved again. Start a
line with a space to exclude it from recall and persistence. Avoid
typing secrets on command lines. History is plain text on the card. Scripts,
profiles, redirected input and SSH exec requests do not save their contents.
An explicit interactive invocation of a script can still appear in history.

A submitted line is saved before execution, so closing Terminal does not
require a logout hook. The shell holds FatFs's exclusive writer lock only
during the update and never flushes a whole stale session. The on-disk file
is capped at 32 KiB and periodically compacted in place to a recent tail.
Power loss during an update can lose history. A missing card, inaccessible
file, prolonged contention or storage failure leaves in-memory editing
available. The driver never evaluates imported history as shell input.

PTY recall holds up to 16 commands within 1792 bytes. The physical editor
holds 16 commands of at most 111 bytes each. A command that cannot fit the
editor, a non-printable record, or an unterminated final line is skipped.
