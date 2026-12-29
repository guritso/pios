# TCP receive checksum integration (VITA IV lab)

ARM9 RAM image `167870818236958c87e97b66926a1a6cf453a85daff796f59062d656f179a9f7`.
Use the same isolated IRQ-based PAN snapshot and verified [controller
extension](../rx/README.md) as the RX diagnostic. Apply this directory's
`pan.patch` instead of the earlier patch and copy `tcp_rx.h` and `sum.inc`
to `net/pan/`. Rebuild from scratch; the extra include applies only to
lwIP `tcp_in.c`. Neither the shared lwIP sources nor outgoing checksums
are modified. `bt regs` snapshots counters then advances the mode.

```
CM4 RX halfword sum + byte count -> normal H4 notification
ARM9 slot -> H4 record -> ACL continuation -> TCP segment sum
         -> synchronous Ethernet input -> lwIP TCP checksum decision
```

0 uses stock `ip_chksum_pseudo` through the timed wrapper. 1 compares
the derived result with that function and returns the local result.
2 uses the derived result on a match. The regular lwIP nonzero-result
drop stays in place. The IP header is checked independently by lwIP.
The derived path joins odd byte boundaries, subtracts headers, and adds
the pseudo-header on ARM9. Mixed records may require local slice sums.

Only IPv4 IHL 5, unfragmented TCP on supported unextended BNEP frames
is eligible. Track one ACL handle and compare its BTstack recombination
position on continuations. Bind once during synchronous NO_SYS delivery
to an unchained pbuf matching the length, EtherType, IP and first 20 TCP
bytes. Require that exact pbuf and payload address at the checksum call.
Missing metadata or a failed match uses the stock calculation. The
consumed length tag is cleared before slot release. This relies on slot
ownership and faithful copying after the controller sum; it does not
detect payload changes introduced during those copies.

## Replay

From the isolated image directory with rx.bin and publish.bin built as
in the RX experiment, run `uv run --no-project --with unicorn python -B
"$LAB/dual.py" "$NET" "$ROM"`. LAB is this directory; NET and ROM are
as in the RX experiment. The fixture uses this image's symbols and
netif layout. It runs the CM4 producer, ARM9 mailbox and lwIP Ethernet,
IPv4 and TCP input. It substitutes the synchronous BTstack handoff,
pbuf deallocation and outgoing reset, and injects IRQ29 status.
A valid segment for a closed port must reach the reset path; a second
with a one-bit checksum error must not. The five runs cover the three
modes, masked CM4 and a different IPv4 identification with corrected IP
checksum. The last two must use local verification. This fixture splits
the H4 record over slots, not over ACL continuations.

## Physical VITA IV, 2026-12-21

USB boot confirmed, Bluetooth ready after 247 ms. Arch PAN, SSH and
`speedtest http://10.42.77.1:8080/speedtest-1m.bin`. [Snapshots](rounds.csv)
are cumulative from calls onward except rate (25,985 ticks/ms). The first
six intervals each include 80 ICMP requests (128-byte payload, 25 ms)
and one 1 MiB GET. The last three each include two GETs (semicolon
separated) without deliberate ICMP. Control traffic including SSH is
counted; first local interval includes startup. Four setup probes and
480/480 measured ICMP replies. All twelve GETs returned HTTP 200 and
1,048,576 bytes. Final queue full, TX errors and TCP drops all zero.

| Traffic | Mode | TCP calls | Check us | Prep us | Combined us |
|---|---|---:|---:|---:|---:|
| Mixed | Local | 1558 | 48.48 | — | 48.48 |
| Mixed | Compare | 1543 | 50.27 | 37.15 | 87.42 |
| Mixed | CM4 | 1546 | 4.63 | 36.87 | 41.50 |
| HTTP | Local | 1541 | 48.98 | — | 48.98 |
| HTTP | Compare | 1522 | 50.73 | 36.02 | 86.75 |
| HTTP | CM4 | 1519 | 4.66 | 35.74 | 40.40 |

Sum tick deltas per mode, divide by 25.985 and by TCP calls. Prep
charges enabled-mode tag reads, processing of all H4 records including
non-TCP traffic, and pbuf matching. Local mode does not accumulate prep.
Timer reads, counters and different numbers of timed spans bias this
estimate. Common transport, copy and stack costs outside the spans and
controller time are excluded. The combined measured cost per call fell
14.4% mixed and 17.5% HTTP. This is not whole-system utilization.
Throughput ranged from 221.4 to 223.3 KiB/s; no clear speedup.

3,065 compared segments matched exactly. Another 3,065 used the derived
result for 4,275,730 TCP bytes. No local fallback in the enabled intervals
and no nonzero TCP results on hardware. Corrupt input and fallback were
tested in Unicorn only. Shutdown requested over SSH. Keep experimental:
the main remaining measured cost is preparation, not final folding.
