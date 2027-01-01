# What the VITA IV PAN measurements show

These measurements were recorded on a physical VITA IV with the indicated build and peer. The transfers were **from a local HTTP server**, not broadband speed tests. Unless explicitly indicated, rates cover the response body, not Bluetooth signalling, SSH login or writes to the microSD.

## Reference measurements

| Setup | Result | What it establishes |
| --- | --- | --- |
| Integrated M4 worker, Linux NAP, 1 MiB HTTP object (21 Dec 2026, image `289793d6`) | 228,497 B/s alone before disconnect; 231,218 B/s after a rejoin; 178,420–209,967 B/s with mixed TCP/UDP/DNS/ICMP loads. | Real IPv4 over Bluetooth, including reconnection. ARM9 handles this bulk TCP stream; this is not the throughput of an M4 socket. [Integrated results](experiments/cm4-atlas/net-live/README.md) |
| Same integrated build, same boot, M4 sockets | Four simultaneous TCP streams echoed 16,384 bytes in total, verified byte-for-byte. Two forced re-connections produced three separate link generations. | The worker processes traffic on the handset; fresh sockets after disconnect are not session migration. [Protocol evidence](experiments/cm4-atlas/net-live/README.md) |
| Linux NAP, 1 MiB, idle versus display workloads (20 Dec, image `20208a73`) | Three idle samples at 174.8–180.0 KiB/s. Three completed checker-pattern samples at 50.6–52.1 KiB/s. | Rendering and other work can substantially affect throughput. Sequential tests do not isolate RF, memory bandwidth, the LCD or the scheduler as the sole cause. |
| Android tethering, server reached over the phone's Wi-Fi (20 Dec, image `677546b9`) | The VITA obtained a PAN lease; the server saw the phone's Wi-Fi source address. Idle samples were 26.8 and 50.9 KiB/s under different conditions. | A second kind of NAP routed the handset's traffic. These are not a fair Linux-versus-Android speed comparison. |
| Four SSH PTYs plus SFTP, physical PIO display mode (22 Dec, image `63a7676b`) | Three batches of eight PNGs (510,360 B per batch) took 21.39–21.80 s including login. All 24 PNG CRCs passed; shells remained connected across those transfers. | Concurrent SSH/SFTP and display work functioned on that boot. No claim of sustained stability across devices or workloads. |

Historical display-load trials also observed HCI `0x08` disconnects with outstanding ACL credits. A timeout could occur even without user frame writes; the experiments did not identify a single root cause. A subsequent successful transfer does not prove that every such failure is fixed.

Since 22 Dec 2026 PiOS sets bits 28 and 29 of AHB `+0xb4` at boot, as the stock firmware does at `0xb78`. The user has reported no `0x08` drops since. The M4 network worker was merged one day earlier and no on/off comparison was made, so the improvement is not attributed to the bits alone. Stock also sets `0x00101020` at `+0xc4`; PiOS does not.

The function of these bits is unconfirmed. The SC6531E datasheet does not describe `+0xb4`. One hypothesis is a per-master bus priority: PDF page 729 labels the M4 path to external memory `M3` on the ARM9 matrix, which would match byte 3 if the register holds one byte per master. `bt hwregs` shows the current value, `38080808` with the bits set.

For actionable diagnostics, see [lost sessions](pan.md#diagnose-a-missing-lease-or-lost-session).

## Repeating a meaningful measurement

1. Enable tethering on a known peer and wait for an IP on the handset. Record the build, peer, `bt cm4` state and display mode. Keep placement and power conditions the same for comparison.
2. Serve a known-size file on the NAP or a directly reachable LAN host. In the separate `speedtest` app run `speedtest http://HOST:PORT/FILE`. Record elapsed time and completed body bytes. Identify interrupted transfers rather than counting partial data as a completed run.
3. Repeat idle and under a specified workload. State how many SSH sessions/apps were active, whether data was written to SD and whether setup/login was included in timing. `bt stats` queue or interrupt counts and the sender's TCP retransmissions describe different layers.
4. Report repeated measurements and units: **KiB/s = bytes/s ÷ 1024**; Mb/s uses decimal bits/s. The [M4 atlas](experiments/cm4-atlas/README.md) retains the underlying experiment tables. A saved [legacy stream sweep](experiments/bt-2026-12-18.csv) used a different, non-IP transport.

## What can be tested without a radio?

[Virtual PAN tests](pan.md#verification) use an ARM image, libslirp and injected HCI events; they cover SSH login/exec, SFTP, package streaming and pairing logic. [Dual-CPU replay](experiments/cm4-atlas/net-live/README.md) uses the original controller inputs and runs the M4 and ARM9 paths under Unicorn. Neither setup measures RF quality, physical mailbox timing, power consumption or the behavior of a particular tethering phone.
