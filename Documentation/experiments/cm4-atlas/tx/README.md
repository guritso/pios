# Live IPv4 TX checksum experiment — VITA IV, 2026-12-21

The CM4 partial sum actually supplies the outbound header checksum.
The ARM9 folds and complements that sum and writes the two wire bytes.
The firmware does not compute the IPv4 sum twice. TCP/ICMP checksums
and inbound checks are unchanged. Do not enable in production: this
diagnostic assumes the tested BTstack BNEP encodings and first ACL
fragment layout. It disables lwIP TX IPv4 header generation globally
on a single-interface lab image. A missed frame could leave unchecked.

## Integration and verification

The ARM9 lab uses the IRQ mailbox PAN snapshot, not this branch's older
polling transport. `pan.patch` records the changes against that snapshot;
apply in an isolated lab with `offload.inc` next to `mail_irq.h` and
rebuild all of lwIP. Use the previous [IP worker](../ip/README.md) and
its instrument.py on the temporary RAM packet. Image SHA-256:
`aebf32004c6c1994f89fc5b2938c63a34cdd090e0d4c494ca217a19457ca7b63`.

TX is reserved while the header is staged. The host postpones size
publication and the doorbell until the sum is ready. `ip_poll` runs in
the cooperative mailbox path. After 2 ms with the request still set,
the ARM9 computes the sum from the staged bytes. It will not reuse the
request until the previous one clears. Only ARM9 modifies TX. Late
reads cannot write to another packet. The threshold is not a wall-time
bound: a delayed poll can find a completed result and accept it.

With `build/arm/pios.elf`, `build/pios.bin` and `checksum.bin` in the lab,
run `uv run --no-project --with unicorn python -B /path/to/dual.py
/path/to/build/cm4-net /path/to/cm4.rom.bin`. Requires the symbol names
of this build. Unicorn runs the linked ARM9 send_packet and mailbox plus
the instrumented controller. The harness copies MMIO between machines;
no automatic radio, cache or timing model. All four BNEP types passed
local, remote and timeout-with-late-completion tests. Each produced
checksum B861 at exactly one doorbell for the reference IPv4 header.
Host queue exclusion, WFI and HCI response were checked.

## Measurements

Bluetooth ready at 248 ms. Arch NAP, DHCP and SSH. One of six startup
pings returned before the test; these are separate from the 320/320
successful measured requests. Each round: 80 pings (-i 0.025 -s 128),
then speedtest http://10.42.77.1:8080/speedtest-1m.bin (all HTTP 200,
1,048,576 bytes), then `bt regs` to snapshot cumulative counters and
toggle the next mode. [Raw snapshots](rounds.csv) include boot and SSH
control packets. The first local interval includes boot traffic.
Final stats: one queue-full event, zero TX errors, three late IRQ30
completions. No attribution to a particular mode. Shutdown requested.

Timer 2 measured 25,984 ticks/ms against sys_now over about 20 ms.
Local: (65371 + 306332 - 241920) ticks / 1004 headers = 4.975 us/header.
Remote: 343350 ticks / 995 headers = 13.280 us/header, 6180 polls.
No fallback, skips or pending requests at snapshots. Remote submission
to observing completion averaged 356.3 us, maximum 36.48 ms. This is
not CM4 execution time. The short spans include submission, poll work,
folding and timer overhead, not scheduler gaps, common frame parsing,
or total CPU usage. Remote had 7175 spans vs 1004 local; timer overhead
is not subtracted. The local control uses this driver's software sum,
not lwIP's normal inline generator. No demonstrated CPU saving. Two
runs per mode do not establish a network speedup. Prefer a larger unit
of work and fewer polls before considering production integration.
