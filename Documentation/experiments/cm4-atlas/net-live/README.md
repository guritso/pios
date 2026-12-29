# The integrated Cortex-M4 PAN path

On a physical VITA IV, the Cortex-M4 runs **both the stock Bluetooth
controller and a small PiOS network worker**. The ARM9 still runs the
Bluetooth host stack and a separate TCP/IP stack: most bytes, including
an ordinary SSH/SFTP session or a bulk HTTP download, are not handled
by a new M4 TCP socket.

| Owner | Responsibilities |
| --- | --- |
| Stock M4 controller (17.47.4) | Radio and controller-side HCI. The PiOS hooks return to the stock receive and pre-sleep routines; no second radio driver. |
| ARM9 / BTstack | HCI and ACL credits, L2CAP reassembly and channel lifetime, frame boundaries and enforcement of negotiated BNEP filters. Applies the worker's outgoing PANU (tethering-client) control decisions. |
| PiOS M4 worker | BNEP setup/response/filter policy; a compact lwIP interface for selected ARP/ACD, DHCP, IPv4, DNS, TCP, UDP and ICMP traffic. |
| ARM9 / PiOS | Ordinary TCP/IP traffic, SSH/SFTP, bulk transfers and unrelated frames. Mirrors an M4 lease and can fall back to ARM DHCP/DNS. The virtual NIC also uses this host stack. |

## How the two halves fit

1. The [ARM9 loader/driver](../../../../drivers/bluetooth/bluetooth.c)
   verifies the original IRAM and pSRAM code digests and installs the
   RX hook, pre-sleep hook and worker **in RAM before controller release**.
   The normal USB/RAM build receives the original board packet separately.
   The optional NOR build embeds a *locally generated* packet from a
   verified handset backup. Neither proprietary firmware nor a board dump
   is distributed here. The [304 KiB reservation](../physical.md#the-64-kib-extension)
   preserves the original region and gives the extension its own 64 KiB.
2. ARM9 queues copies of at most eight control jobs and shares [one
   bounded RPC slot](../rpc-lane/README.md) with other work. M4 makes
   [BNEP control decisions](../../../../net/cm4/control.c); ARM9
   [applies them](../../../../net/pan/bnep_apply.inc) to the live channel.
   [Frame selection](../../../../net/pan/rpc.inc) keeps most traffic on
   ARM9 and mirrors selected ARP into the host neighbor cache.
3. The [M4 network stack](../../../../net/cm4/stack.c) uses IPv4 MTU
   576, TCP MSS 256, 1,024-byte TCP windows and no out-of-order queue.
   [Process clients](../../../../net/cm4/client.h) have two PID-owned
   endpoint slots plus a separate resolver for host services; requests
   carry up to 128 data bytes. This is a nonblocking PiOS syscall, not
   a general POSIX socket API. Gateway test services include TCP echo
   (42426) and a one-record DNS responder (42427), distinct from the
   outbound resolver. [Check configuration limits](../../../../net/cm4/lwipopts.h).
4. On a channel change the ARM9 invalidates jobs, process handles and
   old DNS callbacks. A new outgoing setup gets a new generation; the
   M4 resets its private network state and restarts DHCP. A timed-out
   publication cannot be reused by a new connection. If the M4 stack
   fails, ARM9 can start DHCP; it does not migrate M4 TCP sessions.

Run `bt cm4` to read the link generation, lease, fallback, error and
delay counters. **`bt regs` changes diagnostic mode**; do not use it as
a read-only health check. See [Bluetooth tethering and SSH](../../../pan.md)
for operation and [the atlas](../README.md#verification-from-this-checkout)
for `make check-cm4` versus virtual-NIC `make check-pan`.

## Physical VITA IV, December 21, 2026

The integrated RAM image (`289793d6a65d`, SHA-256 prefix) reported
Bluetooth ready in 248 ms from controller release. During two intentional
disconnects from the Arch NAP in one boot, generations advanced
1 → 2 → 3; completed control jobs rose 5 → 10 → 15. On each rejoin,
the M4 acquired the lease without host fallback. In the fully timed
second rejoin the first ping returned in **16.728 s** and SSH was
verified at **18.032 s**. These times include the host and DHCP/login,
not just M4 execution. Four concurrent M4 TCP echo streams verified
**16,384 bytes total**; DNS, ICMP and process TCP/UDP clients were also
tested after rejoin.

| ARM9 HTTP workload on physical PAN | Local 1 MiB HTTP payload B/s |
| --- | ---: |
| Before disconnection | 228,497 |
| Mixed TCP, UDP, DNS and ICMP | 186,082 |
| Short TCP, UDP, DNS and ICMP | 178,420 |
| After second rejoin | 231,218 |
| Short workload plus two process clients | 209,967 |

Each row is **one HTTP 200 download** from the local NAP, roughly 1.83
Mb/s for the first isolated sample. This is neither the on-air Bluetooth
rate, M4 socket throughput, a guaranteed rate nor a controlled A/B.
Final M4 counters reported 516 frames in, 354 out and zero control
errors/loss/timeouts as defined by the host; these do not measure all
loss across every protocol layer.

The [combined physical workload](../../../../tests/cm4/combined.py)
and [deliberate reconnect test](../../../../tests/cm4/reconnect.py)
are included for a matching private NAP setup. They assume a trusted SSH
identity, a local HTTP fixture and the address/interface layout in
[the harness](../../../../tests/cm4/bench.py) and [its SSH settings](../../../../tests/cm4/perf.py).
The reconnect test explicitly disconnects the verified ACL. The
historical bulk/parallel/recovery wrappers refer to a separate lab
directory absent from this tree; they are not standalone public tests.

### Delayed mailbox polling during SFTP

- **ARM virtual NIC:** [the SFTP regression](../../../../tests/pan_sftp.py)
  exercised a 215 ms delay with a valid response while a file was open,
  then a 500 ms missing response and same-address ARM DHCP takeover. The
  existing OpenSSH PTY survived and the 61,651-byte PNG matched. The
  dual replay separately checks delayed completion and lease eligibility.
- **Physical RAM image `4d61a3cc4fda`:** multiple SSH sessions, an
  active game and SFTP coincided with an ACL stall and HCI `0x08`.
  The handset subsequently reacquired its **M4** lease on link generation
  2, with no RPC timeout or ARM fallback. This is a different failure
  from a slow host poll on an otherwise live link; it does not establish
  an RF cause or a general fix. See the [physical PAN validation](../../../pan-validation.md).

The host checks a completed result before timing out an unpublished
stack request. A high `peak_ms` includes ARM9 scheduling delay; it is
not evidence that the M4 spent that long computing.
