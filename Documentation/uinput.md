# Send input to the visible graphical session

`/dev/uinput` is a **PiOS** virtual keypad, not Linux's uinput ioctl ABI. It sends events through the existing graphical input route. It cannot unlock the physical keypad, target a hidden desktop, power on the handset, or act as a remote control for a bare text console.

## With the optional keytap app

From a machine with an authenticated SSH connection to the VITA (replace `VITA_IP`):

```sh
ssh root@VITA_IP keytap right
ssh root@VITA_IP keytap ok
ssh root@VITA_IP 'keytap seq --delay 150 right right ok'
ssh root@VITA_IP 'keytap text "echo hello"'
ssh root@VITA_IP keytap ok
```

The last two calls illustrate a distinction: `text` inserts printable ASCII into a **focused client that opted in** (for example Terminal); it does not send Enter. `ok` submits separately if that is the client's binding. `type` adds a per-character delay. `text --stdin` and `text --file PATH` stream larger inputs; control bytes, including newlines, are not accepted as text. SSH stdin and a file on the handset are different inputs. A focus change stops the stream instead of typing into a different app.

`seq` validates named keys up front; delays are milliseconds between taps, not a guarantee that the app has finished a transition. `red` and `fn+KEY` use the short-key/chord paths. A remote `fn+#` can **lock** the seat; only the physical controls can unlock it. `--wake` explicitly requests backlight activity; ordinary injection does not reset display idle by default. Which CLI forms are available depends on the separately installed keytap package.

## Native interface

An admitted privileged terminal opens the device write-only. Detached processes cannot acquire it, and its descriptor cannot be duplicated or inherited across exec. One native-endian `uint16_t` logical key queues a short press/release; a successful return of two bytes acknowledges the input request, **not** rendering or handling by the client. No arbitrary held key or long-power gesture is available. A physical gesture, lock or modal takes priority.

For text, the client opts into `INPUT_ROUTE_TEXT`. Capture the focus token via `UINPUTIO_TEXT_TARGET`, then send a `struct uinput_text` with `UINPUTIO_TEXT`. The focused client consumes `INPUT_TEXT` events. `EAGAIN` denotes backpressure, `ENODEV` no eligible target, and a physical gesture/modal may return `EBUSY`; do not blindly replay text after a target change.

[ABI](../include/pios/input.h) · [ARM input tests](../tests/uinput_arm.py) · [physical keymap](keypad-console.md). `make check-uinput` requires compatible keytap, Desktop and Terminal fixtures from the external apps checkout.
