# Bluetooth tethering and SSH on the VITA

On the physical VITA the default PAN image runs the Bluetooth controller
and PiOS networking code together on the Cortex-M4. The ARM9 still
owns BTstack's HCI and L2CAP path, its own TCP/IP stack, and SSH/SFTP.

| Function | Processor |
| --- | --- |
| Bluetooth controller and PANU control decisions | Cortex-M4 |
| PAN DHCP, DNS and selected TCP/UDP sockets | Cortex-M4, with ARM9 fallback for DHCP and DNS |
| BTstack host, SSH/SFTP and ordinary ARM TCP traffic | ARM9 |

See [CM4 integration and physical tests](experiments/cm4-atlas/net-live/README.md).
Use `bt cm4` to inspect the link generation, lease, fallback and errors.
`bt resolve HOST` uses a process-owned CM4 resolver. `bt tcp 8080`
requests the test HTTP header from the gateway; `bt udp 53` sends a
DNS question. The virtual NIC uses ARM9 networking.

SSH sessions and outbound network traffic share the same Bluetooth
link to a Network Access Point (NAP). No PiOS broker runs on the gateway.
Use this build locally for personal development. The pinned dependencies
and their upstream license files live under `build-pan-src/` after `make arm`.

## Prepare the device

1. Install the usual ARM build dependencies, Git and OpenSSL. Run
   `make -j4 arm`. This produces `build/pios.bin` independently of
   the normal USB queue. See tools/pan_deps.py for the pinned revisions.
2. Enable Bluetooth tethering on the phone that will provide internet.
   Leave its Bluetooth settings open to make it discoverable.
3. For a new card, run `python3 tools/pan_card.py MOUNTPOINT` on Linux
   and enter a unique root password. This preserves an existing identity. On
   a [promoted card](system-layout.md) the P-256 DER host key is
   `/etc/ssh/host.der` and the salted password verifier is
   `/etc/ssh/password.ver`; unmarked cards keep their original flat paths.
   An optional Classic Bluetooth address preselects a gateway. Existing
   credentials are preserved. Unmount cleanly and insert the card.
4. Ensure the USB watcher is stopped before loading manually. With the
   phone disconnected run `make boot`. Follow the loader prompt.
   The USB loader supplies a fresh random seed and exits after provisioning.
   For a new gateway use the local commands below. Accept pairing on the
   tethering device when prompted.
5. Run `bt status`, `net` and `dmesg` locally. Once a DHCP address appears,
   run `ssh root@IP` from a device with a route to that address. Verify
   the host key before accepting it. The server listens on TCP port 22.
   The tethering device may isolate downstream peers. A computer on its
   Wi-Fi network needs routing and forwarding to the Bluetooth subnet.
   A Linux computer acting as the NAP can connect from its PAN interface.

## Select a gateway from tty1

Run `bt disconnect` to stop an existing connection or automatic retry.
This closes SSH. PiOS refuses discovery while connected and waits for
the controller to release the previous link after disconnect. If an idle
controller reports 0x0c, PiOS requests one retry in standard inquiry mode.
In this mode the device may appear only by address.
Run `bt scan`, wait for the completion message, then run `bt list`.
Use `bt scan stop` to cancel early. A scan normally takes about eight seconds.
After 11 seconds PiOS requests cancellation. Check `bt status` and `dmesg`
for controller rejection, missing HCI status or a completion timeout.
The list shows up to 24 discoverable Classic devices, including devices
without tethering. Names and RSSI depend on the discovery response.
Numbers apply only to the latest scan. For entry 1, run `bt pair 1`,
wait for `BT ready: bt connect`, then run `bt connect`. Alternatively
`bt connect 1` requests PAN directly and lets the link negotiate pairing.

### Saved Bluetooth devices

Use `bt paired` to list persisted peers by Bluetooth address. The star
marks the selected peer, including when disconnected. The P numbers
are local to this boot. Check the address after reboot. Scan numbers
are independent and change with each inquiry.

| Command on tty1 | Effect |
| --- | --- |
| `bt pair 1` | Pair scan result 1 without starting PAN |
| `bt connect 1` | Connect to scan result 1, pairing if needed |
| `bt connect P2` | Connect to saved peer P2 without scanning |
| `bt disconnect` | Pause automatic reconnection, retaining all bonds |
| `bt connect` | Resume the current target |
| `bt forget P2` | Remove only P2 locally |
| `bt forget` | Remove the selected peer locally |

Disconnect before switching or forgetting. Device management runs on
tty1. SSH can list saved peers. If a peer has lost its key, forget only
that device on both ends and pair it again. A 0x05 status alone does
not identify which side rejected authentication.

The ARM PAN manager indexes addresses in RAM. The microSD directory
`/etc/bluetooth` contains one binary file per address (12 lowercase hex
digits followed by `.key`). Each record is 6 address bytes in display
order, one link key type and 16 secret bytes. These are plaintext FAT
files. Do not publish them. Only the selected device's key is needed
in the BTstack cache. One PAN connection is supported at a time.

A valid legacy `/etc/nap.key` is moved on startup if the destination
does not exist. Previously overwritten bonds cannot be recovered.
The preferred gateway (`/etc/bluetooth/nap.mac`, or `/etc/nap.mac` on an
unmarked card) remembers the most recent peer to open a PAN channel.
Pairing alone does not change the boot target. Replacement writes use
a read-back check and a backup rename. Startup can recover a missing
destination from its backup. This cannot guarantee power-loss atomicity
on FAT. SSH credentials are independent.

## Manage services

The PAN build registers two cooperative services at boot. The PiOS
`service` applet requests actions through SYS_SERVICE. Run these on tty1.

| Command | Effect |
| --- | --- |
| `service --status-all` | Show registered services and their states |
| `service bluetooth status` | Show the HCI lifecycle state |
| `bt status` | Show link, discovery and DHCP information |
| `bt off` or `service bluetooth stop` | Stop HCI and disconnect the PAN link |
| `bt on` or `service bluetooth start` | Start HCI and resume the automatic connection policy |
| `service bluetooth restart` | Wait for HCI shutdown before starting again |
| `service sshd status` | Inspect the TCP listener, clients and errors |
| `sshd` or `service sshd start` | Request the built-in server on TCP port 22 |
| `service sshd stop` | Close SSH sessions and listener, keep network active |
| `service sshd restart` | Reload the SSH credentials from the microSD |

Actions are asynchronous. Check status after requesting a change.
The manager waits up to 15 seconds for a transition. Each boot requests
both services. Service state changes are volatile. `bt disconnect` pauses
automatic connection attempts while keeping discovery available. Use
`bt connect` to resume them. Stopping the only interface ends existing SSH
sessions. The SSH listener remains registered and can accept connections
once an address becomes reachable again.

The Bluetooth driver uses BTstack HCI power control. The SC6531E transport
has no board power switch callback. An inactive stack does not establish
that the Bluetooth core has lost electrical power. The built-in server
runs in the cooperative kernel loop and has no separate PID. `sshd`
requests startup and exits. Use an SSH client on the other machine.
PiOS has no outbound SSH client or systemd unit parser.

## OpenSSH client keys

The ARM server accepts plain Ed25519 and ECDSA P-256 user keys. The
existing P-256 host identity in /etc/host.der is independent of client
keys. Keep the private key on the client. Copy only the OpenSSH public
line into /root/.ssh/authorized_keys on the microSD using a trusted
interactive session. Neither firmware nor boot records carry user keys.
The server reads this file for each public-key authentication attempt.
Each line takes an algorithm, a base64 key and an optional comment.
Options and certificates are unsupported. Lines with options, embedded
NULs or more than 511 bytes are ignored. FAT does not enforce Unix modes.

The server reads /etc/ssh/sshd_config at startup. This example lists
the supported subset and defaults for existing cards.

```text
Port 22
PermitRootLogin yes
PubkeyAuthentication yes
PasswordAuthentication yes
AuthorizedKeysFile .ssh/authorized_keys
MaxAuthTries 6
```

Use a single file under /root/.ssh, specified relative to /root or
as an absolute path. Directives take one unquoted value. Unknown,
duplicate or invalid directives prevent startup. Only root can log in.
PermitRootLogin no or disabling both methods prevents startup.
Check dmesg from tty1 on failure. Apply config changes with
`service sshd restart` on tty1, which closes current sessions.

Test the public key with `ssh -o BatchMode=yes -o IdentitiesOnly=yes -i ~/.ssh/id_ed25519_vita root@IP`
before setting PermitRootLogin prohibit-password. That policy disables
password login for root even if PasswordAuthentication is yes.
The mode and port appear in `service sshd status`.

## Diagnose an interrupted SSH session

If ping continues, check `bt status`, `service sshd status`, `bt stats` and `dmesg`
on tty1 before restarting anything. Compare counters before and after
another login attempt. Accepted counts TCP connections before authentication.
Lost counts TCP errors, excluding orderly FIN. Busy counts buffer pressure.
Full counts queue refusals. TCP drops alone do not identify the cause.
If needed, `service sshd restart` closes all SSH sessions and recreates the
listener using the card credentials while leaving PAN and DHCP running.
Link changes and restarts require tty1. Read-only commands also work over SSH.
The PAN image does not include the legacy direct L2CAP command server; the
legacy `dmesg -b` incident snapshot is not available. Use `bt stats` and the
regular kernel log for PAN diagnostics.

Try these commands inside the PiOS shell.

```sh
pwd
net
ping
```

Press Ctrl+C and run `get http://example.com/`. HTTP returns a printable
preview of up to 96 bytes. The PAN implementation supports explicit HTTP
URLs, DNS and ping. For verified native TLS with `get https://...`, provision
the device clock and trusted CA certificates as described in [HTTPS](https.md).
General user sockets and port forwarding remain unsupported.
Login verification and key exchange run on the CPU and can delay other tasks.
Avoid exposing this development server to the public internet.

### Slow SD operations and CM4 takeover

On 57c76ed a 215 ms disk operation preceded `ARM DHCP`, five TCP
aborts and lease reacquisition 6.7 s later. There was no HCI disconnect;
`bt cm4` still reported link 1, fallback 1 and timeout 1. The old code
rejected a reply before reading its ID at age 100 ms. The incident log
did not capture the ID, so it cannot establish when the CM4 replied.

ARM9 now checks the guards, publication ID and result before accepting a
reply, regardless of poll delay. Only an unpublished stack request times
out at 500 ms. A timed-out slot is fenced, not recycled. `bt cm4` counts
accepted replies observed after at least 100 ms as `delayed`; `peak_ms`
is the largest observed poll age for successful stack, UDP and ICMP RPCs.
These include ARM9 scheduling delay, not just CM4 execution time.

On a stack fault the ARM DHCP client can keep the mirrored address for
up to 15 seconds from the last eligible CM4 sample, on the same channel.
The CM4 returns eligibility in the consumed size word of opcode 0x25:
an infinite lease or more than two coarse timer ticks remaining. A NAK,
a replacement address, grace expiry or channel closure can still end TCP
sessions. Only ARM9 TCP sessions can survive takeover; CM4 sockets do not
migrate. DNS and DHCP then use ARM9 until a fresh CM4 setup is possible.

An HCI `0x08` takes down the Bluetooth link itself. The DHCP takeover
fix does not prevent that failure and cannot preserve SSH across a lost
link. See the [physical regression](experiments/cm4-atlas/net-live/README.md#delayed-mailbox-polling-during-sftp).

### Remote commands

Replace the address below with the one reported by `bt status`.

```sh
ssh root@10.42.77.207 'uname'
printf 'hello\n' | ssh -T root@10.42.77.207 'cat | cat'
ssh root@10.42.77.207 'exit 37'
echo "$?"
ssh -tt root@10.42.77.207 'top'
```

An authenticated SSH exec request runs PiOS `sh -c` in /root. Use one
PiOS command line (up to 505 bytes, no NUL, CR or LF). The PiOS shell
supports pipelines and redirection. Without a PTY, stdin, stdout and
stderr use separate pipes. Closing stdin lets the command finish writing.
With `-tt` the terminal combines both output streams and handles Ctrl+C.
Use SFTP for file transfers.

### Package downloads

With a configured repository and SD-backed `/tmp`, PAN streams package
bodies to the existing temporary installer file in bounded slices. The
previous executable remains installed until the download is complete and
the existing verification and publication succeed. The signed index is
still buffered, as are packages when `/tmp` is in RAM. Final SD package
verification rereads the temporary file synchronously. The 128 KiB limit
is for the legacy catalog, not a PAN package-size guarantee.

### File transfer over SSH

Use the same address, port, host key and root login as the terminal:

    sftp root@VITA
    sftp> ls /sd
    sftp> get /sd/example.bin
    sftp> put local.bin /sd/unique-name.bin

Modern OpenSSH `scp` works directly (do not use legacy `scp -O`).
The server speaks SFTP v3 through the existing wolfSSH listener; it does
not start a second service or run shell commands. The starting directory
is `/sd`. Read regular files, browse directories, resume downloads, and
upload to new names. Uploading requires an existing writable directory.
Existing files cannot be overwritten. Deletion, rename, directory creation,
permission changes and sparse extension are outside this initial profile.
File offsets follow the PiOS VFS signed 32-bit range (up to 2 GiB minus one).
An interrupted upload may leave a partial new file; retry with a fresh name
and use the local file manager to remove the partial file if necessary.
System/private paths, hidden/system FAT entries, temporary files and swap
(including an inactive root swap file) are not exported. Known root entries
from historical Rin versions contain private messages, counters or service
state/logs and are also excluded. This transfer policy does not change the
ordinary authenticated administrator terminal. Each session transfers in bounded chunks through the
ordinary PiOS file descriptor API and releases its handles on disconnect.

Private homes are intentionally not visible through SFTP/SCP, including the
raw /sd/root and /sd/home spellings. To take a screenshot or export an existing one
without moving private data into a public directory, use the bounded PNG export
over an authenticated SSH terminal:

    python3 tools/screenshot_fetch.py root@VITA
    python3 tools/screenshot_fetch.py root@VITA /root/Pictures/Screenshots/shot-00003e80-000.png

Substitute the saved name printed by the app. The web controller uses this same
terminal protocol; the SFTP allowlist is unchanged. Public legacy screenshots
under /sd/pictures/screenshot can still be copied directly with SCP.
For physical and emulated results and measured resource costs, see the
[December 19 development notes](experiments/2026-12-19.md#ssh-and-file-transfer).

### HTTP throughput

Run `speedtest http://HOST/FILE` with the speedtest package (1.2.0 or later)
and a PAN image that supports live status. On an interactive terminal,
the app shows bytes received and average throughput during the download,
plus a percentage when the server supplies a size. Redirected output
contains only the final measurement. This measures the HTTP response body,
not a package installation; the app does not save the file.

## SSH through a tethering Android phone

Connect the VITA to the phone's Bluetooth tethering service. On a trusted
workstation with one authorized ADB target (USB or wireless), run
`tools/vita-adb-ssh` or `tools/vita-adb-ssh 'bt status'`. This uses
Android's bt-pan neighbor table and toybox nc as the OpenSSH transport.
The Android device must allow local connections to tethered clients.
No listening port or public route is created. The VITA still verifies the
client key. The client must already know the VITA host key under its
direct PAN alias. Set `VITA_BT_ADDRESS` to the handset Bluetooth address and
`VITA_HOST_ALIAS` to its existing known-hosts name. Set `VITA_IDENTITY`
if the key is not at `~/.ssh/id_ed25519_vita`.
Disable wireless debugging when finished if it is no longer needed.

## Validation

Install libslirp, pkg-config and OpenSSH for `make check-pan`. The test builds
a separate ARM image with a virtual Ethernet interface. A Linux OpenSSH
client connects through libslirp port forwarding to the emulated ARM SSH
server. The test uses a temporary FAT image, obtains a DHCP lease, logs in,
checks /root, pings the gateway, sends Ctrl+C and fetches a chunked HTTP
response. It also stops, starts and restarts the listener before login, kills OpenSSH during
a download and reconnects without a reboot. Use `PIOS_SILENT_DROP=1 make check-pan`
to discard the old SSH flow including FIN and RST packets. The host queue test uses
a stub BNEP sender. Run `uv run --with unicorn python tests/pan_pairing.py build-pan`
for injected controller events on the production ARM image.
Use `PIOS_LIVE_TEST=1 make check-pan` to also fetch example.com.
The radio transport, pairing, Android routing and physical performance
require a device test. The virtual network does not exercise those layers.

For the running USB watcher, use `make queue-usb` instead of manual boot.
The loader checks a SHA-256-specific .direct marker before opening Bluetooth.
Prepare the microSD before connecting the phone. Without etc/nap.mac the radio
waits for manual selection on tty1.

## USB first boot

A queued direct image can have a private sibling file named after the image
SHA-256 digest with suffix `.pan`. Use `tools.pan_card.setup_record` with six
address bytes in display order and a password. The loader includes this
179-byte record in the CRC-checked live.bin and removes the sidecar after
USB confirms startup. The ARM kernel checks the FAT before creating /etc,
/root, nap.mac, host.der and ssh.pwd. Existing files must match exactly.
The USB startup message does not confirm a DHCP lease. Check `net` on tty1.

### Measuring PAN under display and SSH load

Run `speedtest http://192.168.18.222:8080/speedtest-1m.bin` against a
1 MiB file on the NAP host (adjust the address for your network). Repeat
with `DISPLAY=:0 torus` in a second terminal. Record the number of other
SSH sessions and whether they run `top`. Compare `bt stats` before and after.
TX full counts failed enqueue attempts, including retries. RX peak counts
occupied software slots since boot. Neither is a packet loss measurement.
Sample `ss -tin` on the sender for TCP retransmissions and RTT.

The controller exposes one shared receive slot. The ARM timer and LCD
transfer checkpoints copy ready fragments into an eight-slot FIFO. Only
the network task parses H4 and invokes the stack. A full FIFO leaves the
controller slot pending. The drain budget is eight fragments or two ms,
checked between fragments. SSH reads PTY bytes directly. The legacy
hexadecimal encoding stays at the bridge boundary. The TCP receive
window in this revision was 16 MSS, down from 65535 bytes, which can limit throughput on
paths with a high bandwidth-delay product.

Physical VITA IV, second revision (USB image SHA-256 prefix aac63838ce3a).
Each row is one HTTP 200 transfer of 1048576 bytes. Extra SSH sessions
exclude the benchmark and the foreground workload.

| Additional load | KiB/s | ms | TCP drop delta |
|---|---:|---:|---:|
| None | 81.2 | 12599 | 0 |
| bench stress forever | 74.0 | 13821 | 0 |
| torus | 22.2 | 45999 | 4 |
| Four SSH sessions including top | 71.3 | 14357 | 0 |
| Four SSH sessions including top and a separate torus | 16.8 | 60612 | 5 |

RX peak reached eight during torus. The host observed at least 74666
retransmitted bytes with torus alone and 102200 with the extra sessions.
CPU stress alone did not reproduce the graphics slowdown. These tests
cannot separate display PIO, graphics syscalls and scheduler latency.

### Separating rendering, framebuffer writes and LCD output

On the VITA, stopping only the LCD task does not prevent userspace from
rendering or writing to fb0. The scheduler now returns to board tasks on
a physical user yield and checks the elapsed slice after long system calls.
The landscape RGB565 writer rotates eight source rows at a time. PAN also
drains pending work on the scheduler stack before user dispatch.

Image f6787130f1e2, same local HTTP body, individual measurements:

| Workload | KiB/s | LCD task time delta (ms) |
|---|---:|---:|
| Download only | 80.7 | 171 |
| bench stress forever | 74.6 | 221 |
| torus | 20.2 | 23334 |
| torus with LCD task stopped | 19.2 | 0 |
| Temporary torus build skipping fb0 writes | 24.9 | 175 |
| Temporary build clearing and submitting without drawing the mesh | 20.9 | 21035 |

The elapsed counters cover the interval between two SSH stats calls,
including login and shutdown of individual SSH commands. User dispatch
includes SVC and context switching. LCD time includes framebuffer comparison
and composition. The two modified render loops were temporary controls
and do not replace the packaged application. No single run identifies the
origin of the historical throughput difference.

### Replaying the 127.5 KiB/s measurement (2026-12-19, UTC−03)

The reported 1 MiB download took 8030 ms. The message arrived at 11:44:21.
The USB queue marker for build-scan.XqccnH dates to 11:23:15. Boot was
confirmed at 11:24:21. The next image (8cf469ad6c3f) was queued at
11:27:15 with no subsequent boot before the report. The old and replay
boot logs both show a 524508-byte malloc heap. The loader did not log a
digest at the original boot, so this is a chronological identification.

| ARM artifact | SHA-256 | TCP window (bytes) | Timer 0 load |
|---|---|---:|---:|
| build-scan.XqccnH | c9fcf570c075ec05f1c9c512b7eac939b1e7ea821c3552cd0655f23360e2c2f9 | 65535 | 131 |
| build-irq.0E5EHT | d2473d5231ea5f162f566a1a9a27887890edffc189f85d670e402267f8fa6444 | 23360 | 8 |

The LLVM objects for both images show a 1460-byte TCP MSS. The older
PAN loop polled SSH directly. The newer image separates service polling,
queues RX fragments and handles controller ACL completions.
The intermediate build 2fdef37e2713 still used 65535 bytes and measured
80.6 KiB/s in a separate noninteractive test.

Replay used a single interactive SSH terminal without top or graphics,
three consecutive requests per boot and the same installed speedtest.
The Arch HTTP server process started at 03:06 and the file modification
time was 04:08. The replay file SHA-256 was
b682cd92ff18771971caba3f190e3983e63cc2dd3f2804307a73f2099a2d2d57.

| Image | Run 1 | Run 2 | Run 3 | Median (KiB/s) | TX full delta | TCP drop delta |
|---|---:|---:|---:|---:|---:|---:|
| scan | 56.1 | 55.8 | 53.7 | 55.8 | 202 | 3 |
| irq | 34.1 | 48.0 | 32.3 | 34.1 | 1 | 0 |

The old build did not recover the original rate. These were sequential
boots with a fresh radio connection each time. The 38.9% median difference
cannot be attributed to a particular code change. The original session
load, RF conditions and exact speedtest executable hash are unknown.

An additional current-image download redirected to a temporary RAM file
(no progress output) measured 28.5 KiB/s. In 18 sender samples, Linux
reported snd_wnd 23360, median smoothed RTT 805 ms, minimum observed RTT
on the connection 23 ms, and cumulative rwnd_limited 95.6–98.4% of busy
time. 23360 bytes per 805 ms predicts 28.3 KiB/s. No TCP drop or new
TX full event appeared on the phone during this run. This is evidence
of sender backpressure at the measured RTT. Increasing the receive window
may also increase queueing delay. Establish causality by testing identical
builds that vary only TCP_WND with matched radio conditions.

Restoring progress output in the same session yielded 27.0 KiB/s. All
eight requests completed with HTTP 200 and 1048576 bytes each. The current
image booted again at 21:16:38 before the next window test.

### TCP window comparison with the Arch radio on 5 GHz

On 2026-12-19 the baseline rebuilt byte-for-byte as d2473d5231ea.
Only TCP_WND changed in the subsequent build ceee9229b4f0, booted at
21:23:25. Both runs used one interactive SSH session with progress,
no top or graphics, and three HTTP 200 downloads of the same local
1 MiB file over Bluetooth PAN. NetworkManager reported 5240 MHz throughout.
Linux ss confirmed both advertised windows during bulk transfer.

| TCP_WND (bytes) | Run 1 | Run 2 | Run 3 | Median (KiB/s) | TX full delta | TCP drop delta |
|---|---:|---:|---:|---:|---:|---:|
| 23360 | 95.4 | 96.6 | 80.5 | 95.4 | 0 | 0 |
| 65535 | 174.5 | 173.1 | 173.0 | 173.1 | 122 | 0 |

The 65535-byte default is restored. The median gain was 81.4%.
The fresh Bluetooth connection after reboot and changes in radio traffic
are possible confounders. This measures local PAN throughput. No Wi-Fi
hop was needed to serve the file. TX full counts enqueue failures,
including retries. Retest SSH latency under simultaneous traffic.

### PAN diagnostics under display load

Use one SSH session for `DISPLAY=:0 torus` and another for `procs`,
`bt stats` and repeated `speedtest URL` commands. Check the game PID and
advancing ticks at both ends of the run. Capture screenshots separately.
After reconnecting, use `dmesg --all` to correlate the HCI disconnect
status, handle and reason with loss of the lease and SSH hangups.

The `merge` counter tracks replacement of queued cumulative TCP ACKs.
The bulk queue retains an earlier ACK and can replace its tail when
the ACK advances again on the same flow with an unchanged window.
This optimization excludes TCP options and duplicate ACKs.

### SC6531E mailbox interrupts

The stock host descriptor at 0x042b380c associates IRQ29 with receive
and IRQ30 with transmit completion. The handlers acknowledge doorbell
bits 14 and 15. During IRQ-masked kernel work the same pending lines
are serviced at I/O checkpoints. Only the network task calls BTstack.
An RX slot held for queue space is released via bit 12 after copying.

Only IRQ30 retires the current H4 transmission. HCI Number Of Completed
Packets updates controller credits independently. `bt stats` counts
IRQ30 observations and completions observed after at least 15 ms
(`late`). The old `timer` fallback is gone. TX counts BNEP frames, which
can require multiple H4 transfers. Compare counters within the same layer.

A two-second outstanding submission triggers a diagnostic. A nonempty
BNEP queue with no dequeue triggers snapshots at two and thirty seconds.
They do not force a disconnect. Inspect `dmesg --all` for mailbox sizes,
IRQ counts, uptime timestamps in milliseconds, ACL credits and analog
register settings. BTPA and LED readbacks show configuration only.
For a page timeout (0x04), the 20-second retry interval includes time
spent paging. Authentication failures retain their previous delay.

### Read-only radio and register diagnostics

The ARM PAN driver schedules four read-only HCI commands after BNEP
opens. Run `bt radio` to see the latest complete sample and request 36
samples, spaced five seconds after the previous set finishes. A new
request renews that measurement window. Check sample age and
`dmesg --all` for radio and supervision events. Failed reads show
controller status or timeout. The diagnostic never writes a timeout
or resets a failure counter. Reads consume HCI command bandwidth.
Keep the sampling policy the same in all trials.

- `slots` is the local BR/EDR supervision value in units of 0.625 ms.
- `rssi` is the signed BR/EDR relative reading, not absolute dBm.
- `quality` is a controller-defined link quality byte.
- `failed` is the controller's failed contact counter. Compare only
  within one link. A controller may reject this optional command.

See [Bluetooth Core Vol 4 Part E](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/Core-61/out/en/host-controller-interface/host-controller-interface-functional-specification.html).
On Linux with BlueZ development headers, run the following with the
handset's Bluetooth address in `VITA_BT_ADDRESS` during the same connection.

```sh
cc -Wall -O2 tools/pan_radio.c -lbluetooth -o build/pan-radio
build/pan-radio "$VITA_BT_ADDRESS"
```

The Arch helper queries the local controller. Keep an independent
timestamped trace of both endpoints. Linux may restrict HCI commands.
Use the current adapter index for btmon. Do not log pairing secrets.

On builds that provide `bt hwregs`, it reads fixed addresses on hardware.
SMC is relative to 0x20000000, AHB to 0x20500000. Clock offsets 4c,
2c and 30 are relative to 0x8b000000, 0x8d200000 and 0x8d200000
respectively. APB a8, PA and LED are configuration readbacks, not
measurements of RF behavior.

See [PAN validation notes](pan-validation.md) for the dated physical
results, prior build IDs and limits of the measurements.

### TCP delay socket option

The CM4 client RPC supports per-connected-TCP-socket Nagle control. Operation
8 sets option 0 (TCP delay) using a Boolean in word 3, and operation 9 reads
the same option. Zero disables Nagle (TCP_NODELAY behavior); one enables it.
A completed successful request returns state 2 and the actual option value
in word 2. Invalid values/options, UDP and disconnected sockets are rejected;
the normal socket ownership and asynchronous completion rules still apply.
TCP window, MSS and send-buffer sizes are unchanged. Run
`bash tests/cm4_socket_options.sh` with PAN dependencies available to test the
real worker against the lwIP TCP PCB implementation.

## Optional paired PAN fallback

From a local terminal use `bt fallback on` or `bt fallback off`. The
equivalent switch is System → Connections → Bluetooth → Auto fallback.
`bt fallback` reads the applied policy, including over SSH. Changes are
queued. Wait for the reported state before shutting down. The default is
off. The PAN task saves one ASCII digit in /etc/nap.auto using staged
replacement and readback.

With two or more valid indexed bonds, a failed primary PAN connection
schedules the next saved peer in bond list order after the existing
retry delay. An initial DHCP wait of 60 seconds without a lease also
qualifies. There is no internet probe. An established lease or an active
audio link is not interrupted to search for a faster gateway. The manager
loads each alternate's existing key and declines PIN and confirmation
requests for automatic alternatives. Explicit disconnect pauses retries.

An automatic connection leaves /etc/nap.mac unchanged. After exhausting
alternatives, losing an established alternate, or rebooting, the manager
returns to the preferred peer. A successful explicit connection can change
that preference. Switches between networks do not migrate SSH sessions.
