# ARM terminal sessions

On Arch, open `vita` in two terminal tabs. In one run `cd /` followed by
`top`; in the other run `pwd` (initially `/tmp`), then `pkg list`. The first
monitor keeps refreshing. `tty` identifies the private terminal; `procs`
shows a real ARM-mode shell PID and its child PID(s). For the simulated phone
use `vita --emu`. These are PiOS processes, not processes simulated by the
Arch client. The display's `tty1` and the legacy shared terminal `remote` are
independent of private tabs (`pts1`, `pts2`, and so on).

Every invocation opens its own Unix seqpacket connection (same-UID check;
physical bridge socket mode 0600). The broker associates that fd with the
root shell PID returned by the authenticated ARM endpoint. Ordinary clients
cannot supply an arbitrary route or privileged bridge command. On the wire a
route wraps one original command of up to 111 printable ASCII characters.
Working directory, shell PATH, console buffers, CPU sample and foreground
ticket are per terminal. Storage, devices and kernel resources are shared.
At connection time the Arch bridge negotiates the terminal request window
with `@window`. On this image it sends up to four authenticated packets
before waiting for a reply. Each reply releases a slot. Older images
fall back to one request. The ARM inbox is FIFO. It runs one request per
scheduler pass and retains a blocked reply without repeating the command.
The bridge checks each sequence number and authentication tag in send
order before routing replies. A broken exchange closes the link without
replaying commands. Local clients still have one outstanding request per
socket. With `pipeline-v1`, the window also carries clock synchronization,
gateway polls and completions, and package traffic. The gateway uses
`@next` to claim fresh tickets in FIFO order. Up to four workers can
complete them independently. Every result is tied to its original ticket.
Older peers use sequential gateway polling and hexadecimal package frames.

The Arch `top` view labels the heap and physical page allocator combined
as managed RAM. Used bytes include allocator overhead and occupied pages.
The image, memory outside the two arenas and Bluetooth reservations are
excluded. The kernel rounds down total and free bytes to KiB before
subtracting. The client rounds MiB to two decimal places.

- `exit`, Ctrl+D and one-shot completion close the socket and reap the entire
  terminal, including descendants, open descriptors, held pages and tickets.
  An abrupt client exit is detected by socket EOF even when the tab was idle.
- Loss of the radio link drops private terminals on the Vita. The next
  authenticated bridge also resets them. The emulator closes client fds when
  its guest resets. Reopening a slot starts a new shell; stale PIDs cannot
  address it in the same boot.
- Private terminals, processes and request entries are allocated on demand.
  If RAM cannot fit an extra shell, the request returns `ENOMEM`; closing
  a tab returns its memory. The Arch broker is bounded by OS descriptors,
  not a configured tab count.
- Older one-command clients can still use the shared `remote` tty. If an older bridge or ARM image does not recognize
  the private-terminal probe, `vita` warns and uses that legacy mode.
  `vita --require-private` refuses that fallback; `vita --shared` requests
  the old pane explicitly. Use `--emu` before either switch.
- Run `make check` for ARM regressions with real Unix client processes. The
  tests use a temporary socket and the emulated phone, not the physical Vita.

On the Vita, `top` shows live CPU use, page usage, processes, and kernel
tasks. Use Up/Down to scroll without interrupting the sampling. The Arch
client and emulator preview also scroll their fullscreen views. Query
`procs 0` and follow each `[offset N]` continuation to read the process table
beyond a single command reply.


An interactive `vita` waits for the Vita to connect and waits again if
the connection drops. It opens a fresh guest shell when the link returns
and never replays a command from the old connection. Ctrl+C cancels the
wait. One-shot commands such as `vita --once uname` still report an
unavailable connection and exit.
