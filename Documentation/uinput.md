# Virtual keypad

PiOS exposes `/dev/uinput` as a small native virtual keypad ABI (not the
Linux uinput ioctl ABI). An admitted terminal session can open it write-only;
PiOS currently has a single privileged account, so the same authenticated
terminal capability used for framebuffer access is required. Detached tasks
cannot acquire it. Descriptors close on exec and cannot be duplicated.

Write one native-endian `uint16_t` logical key (`pios/keys.h`, digits, `*`,
`#`) to queue a short press/release pair to the currently visible graphical
input owner. An existing compositor receives them through ordinary input
routing. No app-specific kernel commands, direct changes to selection state,
arbitrary press-only events or power injection are exposed. Short Red and atomic Fn chords dispatch the native console actions from the outer seat loop; neither can bypass physical lock. The physical
lock, power dialog, PC media modal and held physical keys take precedence.
`ENODEV` indicates no visible graphical owner; `EAGAIN` means insufficient
queue space, and `EBUSY` means a physical gesture/modal is active. A failed
write delivers no tap. A successful write reports two bytes, not confirmation
that the application handled the event. Physical screenshot verification can
be used to observe the result. Key taps do not target a background desktop
or alter the native shell when no graphical owner is present.

The optional `keytap` userspace package offers named keys, for example:

```
ssh root@VITA keytap right
ssh root@VITA keytap ok
ssh root@VITA keytap red
ssh root@VITA keytap fn+0
ssh root@VITA keytap --wake
ssh root@VITA keytap --wake right
ssh root@VITA 'keytap seq --delay 150 right right ok down down'
ssh root@VITA 'keytap seq --delay 150 "right right ok down down"'
ssh root@VITA 'keytap type "echo hello"'
ssh root@VITA 'keytap text "echo hello"'
ssh root@VITA 'keytap text --stdin' < local.txt
ssh root@VITA 'keytap text --file /sd/local.txt'
```

Apps receive normal key events, and the compositor remains responsible for
focus and shortcuts. There is no new network service or unauthenticated input
endpoint. The package does not make remote hardware power controls available.

`keytap seq` validates every named key before sending any and runs the
sequence from a single remote command. `--delay MS` sets the delay between
taps (default 100 ms; zero sends immediately with backpressure). Choose a
long enough delay for app transitions; successful taps acknowledge input
queueing, not the completion of the resulting UI action. A physical lock
or other refused tap stops the remaining sequence and reports how many taps were sent.
Quote many keys as one space-separated argument to avoid the shell's
argument-count ceiling; the same timing and up-front validation apply.

`type` delivers real printable ASCII text events with a 35 ms inter-character
delay. `text` delivers the same events as fast as the opted-in text consumer
can accept them. Neither sends Enter or control bytes. For example, the
graphical Terminal inserts them into its real PTY; graphical Nano inserts
them into its text buffer. Send `keytap ok` separately to submit or add a
newline. Text cannot target the launcher or a game that has not opted in.
For long inputs use `--file` or `--stdin`, streamed without a whole-file
buffer or command-line length limit. Both accept printable ASCII only;
encountering a control/non-ASCII byte stops the stream at the current chunk.
Application-side editing limits still apply.

Apps request `INPUT_ROUTE_TEXT` in `INPUTIO_ROUTING` and consume `INPUT_TEXT`
events, whose key field stores the character. The compositor's current
focused client is the destination; no app name is hard-coded in the kernel.
Use `UINPUTIO_TEXT_TARGET` to capture a `struct uinput_target` and
`UINPUTIO_TEXT` with `struct uinput_text` for each character. A changed focus
generation, loss of the destination, physical lock, or modal stops typing;
EAGAIN indicates backpressure. No clipboard or simulated multitap is used.
Version 1.1.0 of keytap and supporting applications require the updated kernel.

Version 1.3.0 adds `red` and `fn+KEY` (SOS plus one logical key). The
short Red and Fn paths share native seat actions; no long power key,
power confirmation or unlocking via remote input is provided. The current
visible graphical owner must still be available. `fn+#` can lock the
seat, after which the physical keypad must unlock it.

`--wake` is opt-in: call alone to wake the backlight and reset inactivity,
or prepend to tap, sequence or text to reset after each accepted event.
Default and `--no-wake` leave inactivity unchanged; no policy or stored
brightness is modified.
