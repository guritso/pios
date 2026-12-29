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
