# ARM terminal sessions

## Direct Bluetooth login

This development mode accepts one incoming Bluetooth Classic L2CAP connection
on PSM 0x1003. Linux uses a native BlueZ socket. Python loads the RAM image over
USB and exits. The phone runs the shell, PTY and command processes.

1. Install BlueZ development headers and libsodium, then run `make install-vita`.
2. With the microSD mounted on Linux, run `vita --init-card MOUNTPOINT`. Enter
   the password twice. This creates the root home and an exclusive
   `etc/vita.key` file. To rotate the password, move that file off the card
   first. Unmount the card cleanly and insert it in the phone.
3. Use `make boot-direct` with exclusive USB access. Stop the USB watcher
   before this manual boot if enabled. The standard watcher selects bridge mode.
4. On the phone run `bt status`. Enter `vita --bt ADDRESS` on Linux, replacing
   ADDRESS with the printed controller address. For a single command, use
   `vita --bt ADDRESS --once pwd`. Enter the password before connecting.
   A missing card, home directory or invalid key record disables login.
5. The direct shell starts in `/root` (backed by `/sd/root`). The local
   console keeps its own cwd and display. Direct login grants full system
   access. The shell environment sets HOME, USER and LOGNAME. There is no
   multiuser permission model.

The 52-byte VBT2 record contains a 16-byte salt and a 32-byte Argon2id
derived secret (two passes, 64 MiB on Linux). Treat the record as equivalent
to the password. A 32-byte client challenge and a server response containing
the salt, USB boot randomness and connection counter feed keyed BLAKE2b.
The resulting key is used with the existing XChaCha20-Poly1305 packet layer.
This experimental protocol permits offline password guessing from captured
traffic and lacks forward secrecy. Use a unique development password.
The client synchronizes FAT time after login.

Direct mode has no internet gateway. PANU/BNEP, DHCP, TCP/IP and an SSH server
on the VITA remain outstanding. The optional Arch SSH configuration below
terminates on Linux. Run `make check-direct` for the FAT and ARM login tests.

## Bridge sessions

On Arch, open `vita` in two terminal tabs. In one run `cd /` followed by
`top`; in the other run `pwd` (initially `/tmp`), then `pkg -Q`. The first
monitor keeps refreshing. `tty` identifies the private terminal; `procs`
shows a real ARM-mode shell PID and its child PID(s). For the simulated phone
use `vita --emu`. These are PiOS processes, not processes simulated by the
Arch client. The display's `tty1` and the legacy shared terminal `remote` are
independent of private tabs (`pts1`, `pts2`, and so on).

Every invocation opens its own Unix seqpacket connection (same-UID check;
physical bridge socket mode 0600). The broker associates that fd with the
root shell PID returned by the authenticated ARM endpoint. Ordinary clients
cannot supply an arbitrary route or privileged bridge command. A route carries up to 111 printable ASCII characters per packet. PTY
data is hex-encoded and includes arbitrary control bytes and NULs.
Working directory, shell PATH, console buffers, CPU sample and foreground
ticket are per terminal. Storage, devices and kernel resources are shared.
The bridge probes `@window`, `@features` and `@burst` after authentication.
The original window is four requests. The new ARM inbox accepts 32.
The bridge starts with 16 in flight, limited by both the advertised
window and the negotiated L2CAP MTU for outbound data. Older images
continue to use their original one- or four-packet exchanges. Each local
client has one pending request at a time. Responses carry the request
sequence and an authentication tag. An invalid exchange closes the link
without replaying commands. Gateway polls, clock sync and package chunks
can share the window. Up to four gateway workers run concurrently.

## Interactive client

The Linux program [vita.c](../tools/vita.c) connects to the same-user
bridge socket and sends keystrokes and resize events. After the PTY is
attached it only moves bytes. The ARM shell edits commands and launches
process groups. The ARM applets run the monitor and network probe loops.
The bridge and emulator still use Python. The old console.py remains a
legacy diagnostic client. The native client can use command mode on an
older bridge or image and reports that downgrade before reading input.
A lost connection ends the client. Run vita again to open a fresh session.

`exit`, Ctrl+D on an empty prompt or closing the socket releases the
session. SIGHUP and descriptor detachment follow the [shell job
rules](sessions.md). Private terminals allocate their buffers on demand.
Use `vita --once uname` for scripts and `vita --emu` for an interactive
emulated device. The native client requires a bridge supporting private
sessions.

The monitor takes a new CPU sample each second. It keeps 128 previous
PID samples indexed by PID modulo 128. Collisions and initial samples show
a dash. The view ranks up to 32 processes according to terminal height.
`ps` streams the complete process list. Managed RAM covers the heap and
page allocator. Memory outside those arenas is excluded. CPU timing
requires the physical board.

## OpenSSH through an existing Arch account

On the bridge host run `make install-vita`. If SSH access to that account
already works, connect from a second Linux machine as follows.

```sh
ssh -t guritso@arch-host 'exec ~/.local/bin/vita'
```

To use `ssh vita`, copy the [example host entry](ssh-vita.conf) into the
connecting computer's ~/.ssh/config and replace the example hostname
and username. Check the effective configuration with `ssh -G vita`.

OpenSSH terminates at the Arch host and uses its existing account and
authorization. The client then uses the local bridge and authenticated
Bluetooth channel. No SSH listener, authentication keys or new TCP ports
are added on the phone. This is an interactive terminal path only. SCP,
SFTP and SSH port forwarding to PiOS are not implemented.

A future device-side SSH service belongs in a separately installed ARM
package. It requires a usable byte transport, secure host key generation
and storage, authentication and a user API for creating PTYs. A Linux ELF
file size alone tells us neither the required PiOS ABI nor peak RAM
per connection.

Run `make check` for private session lifecycle tests and the end-to-end
native PTY test in tests/pty_stream.py.
