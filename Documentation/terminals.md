# Open a PiOS terminal

## On the handset

The LCD is a local virtual terminal. For a separate shell from a computer, join a Bluetooth network using [PAN setup](pan.md), run `net` on the handset, and replace `VITA_IP` below with its reachable address:

```sh
ssh root@VITA_IP
```

Verify the SSH host key before trusting it. Use the password or public key provisioned for that handset, as allowed by its configuration. An [example OpenSSH host entry](ssh-vita.conf) is available; replace its placeholder hostname. `tty` distinguishes local `tty1`–`tty4` from remote `ptsN`. Use `exit` or Ctrl+D at an empty prompt to disconnect. Each connection runs its own ARM shell; no legacy bridge client is needed.

## In the emulator

From the checkout start `make emulator`. The built-in terminal connects to the ARM guest over loopback after DHCP. Click the LCD or terminal to choose keyboard focus. With the emulator running, `make emu-console` opens a separate OpenSSH login. The default local forwarding port is 2222; choose another at startup with `make emulator SSH_PORT=2223`.

The emulator creates temporary credentials and runs its own local gateway, not the host's SSH server. The disposable card survives an in-window restart but is discarded on close. The PAN emulator needs OpenSSH, OpenSSL, dosfstools, pkg-config and libslirp development files in addition to the [build requirements](../README.md). No physical handset is needed.

For jobs, pipes and termios see [using the shell](sessions.md); for the handset controls see [keypad](keypad-console.md). The ARM/SSH frontend is covered by `make check-emulator-ssh`. The larger `make check-pan` integration suite also needs external app fixtures.
