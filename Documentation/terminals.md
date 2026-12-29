# PiOS terminals over SSH

## Physical VITA

Load the PAN build using [the PAN setup guide](pan.md), connect the VITA to
a Bluetooth network gateway, and use ^net^ on the VITA to read its IP.
From a machine with a route to that address, run:

```sh
ssh root@VITA_IP
```

Verify the VITA host key before accepting it and enter the SD-provisioned
password. Each connection spawns an independent ARM shell. The legacy host
terminal client is not needed. You may install [the example OpenSSH host
entry](ssh-vita.conf) as an alias for the VITA's PAN address.
Use `exit` or Ctrl+D to close a session.

## Emulator

Install OpenSSH, OpenSSL, dosfstools, pkg-config and the libslirp
development files (package names vary by distribution). Start `make emulator`. The embedded terminal connects
automatically after DHCP, using the emulator's ephemeral credentials. Click
the LCD or terminal panel to change keyboard focus. `make emu-console` also
opens a separate OpenSSH session. OpenSSH uses a per-emulator configuration
that verifies the expected host key. The forwarded port listens only on
127.0.0.1; the default is 2222. To choose another port, pass
`SSH_PORT=2223` when starting the emulator.
The disposable virtual card survives an in-window restart but is discarded
on close. Password verification can take noticeably longer under ARM
emulation than on the real VITA.

The LCD window and keypad are independent of SSH. Closing the emulator
stops its loopback gateway. No physical device or host SSH server is needed.
Run `make check-emulator-ssh` for the LCD and SSH frontend smoke test.
Run `make check-pan` for ARM guest and OpenSSH integration tests, including
login, terminal I/O, network requests and package staging.

## Terminal behavior

The ARM kernel provides a PTY to the SSH server. `tty` reports `tty1` on the
LCD and `ptsN` over SSH. Foreground apps see Ctrl+C; `top` also exits on `q`.
Local TTYs and remote PTYs stream complete `cat`, `ls`, `ps`, `procs`,
`help` and `dmesg` output. `dmesg --all` remains an alias for all retained
records; overwritten historical records cannot be recovered. Legacy framed
command replies retain documented compact offset formats for compatibility. Read
[the session ABI](sessions.md) for supported modes and limits.
