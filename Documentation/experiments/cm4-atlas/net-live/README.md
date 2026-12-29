# Integrated CM4 control and network recovery

`make arm` now produces the tested type of image without a lab snapshot.
The ordinary loader sends the original 17.47.4 controller bytes. The PAN
kernel validates both BLAKE2b-256 digests and installs the two hooks and
the worker in RAM before releasing the controller. Do not use a loader
that already patches the controller. No stock firmware is linked into
the image. The board code, not the stock loader's layout report, sets
the 304 KiB controller window.

```
BTstack: HCI, L2CAP, timers, channel lifetime and host filter mirror
  -> net/pan/control.inc: eight copied control jobs, one RPC in flight
  -> net/cm4/control.c: setup, UUIDs, responses, filters, unknown commands
  <- net/pan/bnep_apply.inc: L2CAP send or channel state event
  -> net/cm4/stack.c: ARP, ACD, DHCP, IPv4, DNS, TCP, UDP, ICMP
```

This is the outgoing PANU role. BTstack frames extension boundaries,
owns ACL credits and enforces negotiated filters. The CM4 makes the
control decisions for this path. The ARM9 continues to process SSH,
regular bulk transfers and unrelated data; no second HCI consumer.
The compact stack handles the selected BNEP frames and process clients
described in [the previous lab](../net-next/README.md). Gateway-only
test services 42426/42427 are TCP echo and a single DNS record.
`bt regs` changes diagnostic mode; `bt cm4` is read-only.

On channel teardown ARM9 invalidates queued frames, DNS callbacks,
client handles and channel jobs. An outstanding mailbox publication
must complete before reuse. A stuck slot remains fenced. Each fresh
setup gets a new generation. The CM4 restores initial data, clears
private BSS and the UDP application region, then reinitializes lwIP
and starts DHCP. A setup retry in the same generation preserves state.
A lost connection requires fresh process sockets and SSH sessions.
A DHCP acquisition timeout allows ARM9 fallback, visible in `bt cm4`.

## Verification

Run `make check-cm4 ROM=/path/to/cm4.rom.bin` from the checkout.
The visible dual-Unicorn run uses the private verified ROM, IRAM and
pSRAM inputs from the earlier replay. It exercises all four data
encodings, control success and denial, command handling, invalid filter
ranges and counts, stale generations, a second DHCP discover, ARP,
DNS, TCP retransmission, ICMP, variable UDP and ARM9 RX regression cases.
`make check-pan` uses a virtual NIC, not the physical radio.

For the physical Arch NAP setup in the preceding lab, run combined.py,
reconnect.py --disconnect, bulk.py, parallel.py and recovery.py. The
disconnect test checks the SSH host key and matches the neighbor MAC
to a connected device before dropping only that ACL. Reconnect timing
includes BlueZ, BNEP, DHCP, polling and host-side login.

### VITA IV, 2026-12-21

Image `289793d6a65d54e0b1ffcc2eb7351bc4dd2a469ff89fc0b0d465fb68c6a55744`,
CM4 text/data/BSS 28812/10/16725 bytes. Bluetooth ready in 248 ms.
Two deliberate Arch disconnects during one boot. `bt cm4` showed
link generations 1, 2 and 3, control completions 5, 10 and 15, lease 1,
fallback 0 on each. The first ping harness stopped on an unreachable
error; subsequent SSH verified generation 2. The corrected second run
received ping at 16.728 s and verified SSH at 18.032 s. DNS resolution,
TCP, UDP, ICMP and HTTP worked after rejoin. Four TCP streams echoed
16384 bytes byte-for-byte, followed by simultaneous process clients and
a negative DNS lookup with successful client reuse.

| Local 1 MiB HTTP transfer | B/s | Mb/s |
|---|---:|---:|
| Before disconnect | 228497 | 1.828 |
| Mixed TCP, UDP, DNS and ICMP | 186082 | 1.489 |
| Short TCP, UDP, DNS and ICMP | 178420 | 1.427 |
| After second rejoin | 231218 | 1.850 |
| Concurrent short workload and two process clients | 209967 | 1.680 |

Individual HTTP 200 runs, not radio capacity or a controlled A/B.
Loaded throughput varied and was lower than the isolated baseline.
Final `bt cm4`: rx 516, tx 354, control errors 0, loss 0, timeout 0.
The counters do not establish zero loss inside every protocol layer.
Shutdown was requested over SSH, PAN went down, the user USB service
was active and the queued image hash was unchanged.

Both `make check-cm4` and `make check-pan` passed. The first PAN run
timed out on SFTP with the Python clock. Building the existing native
clock as a check-pan prerequisite allowed the suite to finish with the
original timeout, including SFTP rejoin, SSH exec and package streaming.


### Delayed mailbox polling during SFTP

See [slow SD operations](../../../pan.md#slow-sd-operations-and-cm4-takeover).
The ARM SFTP regression injects a 215 ms poll delay with a valid response
while an SD handle is open, then withholds the next response for 500 ms.
The virtual NIC negotiated the same IP, the existing OpenSSH PTY survived,
and the 61,651-byte PNG matched. The dual replay separately verifies the
CM4 lease eligibility flag and the delayed completion path.

Physical RAM image `4d61a3cc4fda33addd9ff466a54bc4f27f24b4a52b80da0f85cf82f4cc883754`
booted with CM4 DHCP. An initial run with four idle Termius sessions,
a fifth SSH connection running Breakout Auto and a separate SFTP client
lost the radio link. TX stalled for 2003 ms with five ACL packets
outstanding and no free credits, followed by HCI 0x08 at 55294 ms.
PAN regained a CM4 lease at 70480 ms, link generation 2, RPC timeouts 0
and fallback 0. This is distinct from the earlier ARM DHCP takeover.
