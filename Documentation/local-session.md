# Start a graphical session on tty1

Without a session file, PiOS starts the text console. To boot into a graphical desktop, install compatible signed apps and set **one executable** for the primary local login. SSH, other VTs, scripts and graphical terminal PTYs are not affected.

1. On a writable, healthy card with a configured repository, run `pkg -Sy`, then `pkg -S desktop`. Install `terminal` or `files` with `pkg -S` if you want those applications and your catalog provides them. These optional apps are not bundled in the kernel checkout.
2. Ensure `/etc/pios` exists (create `/etc` and then `/etc/pios` with `mkdir` if missing). Put the following line in **`/etc/pios/session.conf`**. To replace the chosen session from the resident shell, use `echo /bin/desktop --session > /etc/pios/session.conf`.

   ```text
   /bin/desktop --session
   ```

On the next tty1 login, after [profiles](shell-profiles.md), the resident shell waits for any pending package-store mount/restore and starts that command once in the foreground. It supplies `DISPLAY=:0`. Boot status remains visible until the first client frame, not merely a framebuffer open. Missing media, an invalid file, or a failed program leaves a usable text console. There is no respawn loop.

**File format:** at most 511 ASCII bytes; one absolute path and optional literal whitespace-separated arguments (12 words total). Blank/comment lines are ignored; `#` at a word boundary starts a comment. No quoting, expansion, pipes, redirects, or background execution.

**Return to text:** SOS+OK (or the [Fn fallback](keypad-console.md)) suspends the foreground graphics job. `jobs` shows its number; `fg %N` resumes it. Empty or remove `/etc/pios/session.conf` to disable it at subsequent logins. Neither action removes any package.

[ARM test](../tests/local_session.py): `make check-local-session` uses disposable card images and requires the compatible external Desktop and Terminal fixtures (`PIOS_APPS`).
