# IPv4 TX shadow probe

This is an isolated diagnostic on the PAN lab snapshot. Keep the real
lwIP checksum and Bluetooth doorbell. Measure both modes in one boot:
`bt regs` toggles the next mode and returns cumulative counters. Start
disabled. Compare the same ICMP and 1 MiB LAN HTTP workload off/on/off/on.
Only outbound IPv4 headers are processed, e.g. TCP ACKs for a download.

The worker uses the 80 bytes of verified stock zero padding E4–133
and the original interruptible pre-sleep callback at A04. This is not
proof that the padding is free in all controller states. After reading
the version, ARM9 clears +328 and +324. ARM9 publishes 128 + the header
offset at +328 after copying H4 TX and before its ordinary doorbell.
The worker sums ten little-endian halfwords of the already checksummed
header, writes the unfolded sum at +324, then clears +328 after DMB.
ARM9 independently compares the raw sum and checks for folded FFFF.
This checks computation and packet sharing, not a net speedup. There
is no additional packet copy or controller pSRAM allocation.

`shadow.inc` belongs before mail_post in the IRQ-based PAN lab driver.
Invoke ip_submit(frame,size) after copying and before signalling. Require
ip_retire() after busy and tx_completed before recycling the slot.
Report via ip_toggle(out) in the lab BT_OP_REGS case. Only IPv4 IHL 5,
unextended BNEP forms and ACL starts are admitted. A timeout after two
ARM9 ms releases TX, never accepts that late result and skips publication
until the worker clears the old request. A late read may see reused data;
its sum is discarded. Never use this scheme to modify a frame in flight.
Reported ms cover submission to retirement, not isolated CM4 time.

Run here with ROM pointing at the stock CM4 ROM and a scratch OUT directory:

```sh
make -C ../../cm4-net ../../build/cm4-net/host.bin
clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -nostdlib -fuse-ld=lld \
  -Wl,--image-base=0,-Ttext=0xe4,-e,checksum checksum.S -o "$OUT/checksum.elf"
llvm-objcopy -O binary -j .text "$OUT/checksum.elf" "$OUT/checksum.bin"
cc -Wall -Werror check.c -o "$OUT/check" && "$OUT/check"
PYTHONPATH=../../cm4-net uv run --no-project --with unicorn python -B verify.py \
  ../../../build/cm4-net "$ROM" "$OUT/checksum.bin"
```

The native fixture covers truncation, ACL continuation, timer wrap, late
completion, mismatch and success. Unicorn runs the actual controller and
worker at offsets 12, 18 and 24 with staged data, checks IRQ8 mid-loop,
unchanged bytes, no duplicate work, HCI and return to WFI. The two tests
do not model the physical TX slot lifetime or prove on-device operation.

## VITA IV — 2026-12-21

ARM9 image `bed26871a789932d64bc6b60d43dda5d3c79483219ca72d86cc674dd7886e7b6`,
CM4 worker `135c8e82a4b4babf75619b3e2132eb81bf98887c6c08f939826a4327009ca7bf`.
BT ready in 248 ms. A separate normal boot delivered 221.2 KiB/s.
The following four rounds used the same instrumented boot. Each round
sent 80 Arch ICMP requests (128-byte data, 25 ms interval) followed by
a 1 MiB `speedtest` from `http://10.42.77.1:8080/speedtest-1m.bin`.
All four replies were HTTP 200. Six early connectivity probes before
the first SSH session had no replies and are outside the four rounds.

| Probe | Ping received | Mean RTT ms | HTTP ms | KiB/s | New matches |
|---|---:|---:|---:|---:|---:|
| Off | 80 | 14.257 | 4600 | 222.6 | 0 |
| On | 80 | 13.768 | 4612 | 222.0 | 495 |
| Off | 80 | 13.444 | 4620 | 221.6 | 0 |
| On | 80 | 13.546 | 4596 | 222.8 | 497 |

Final snapshot: 992 submitted and matched, 832 IPv4/TCP and 160 IPv4/ICMP,
including SSH control traffic. Zero pending, mismatches, invalid header
sums, skips or timeouts. Aggregate retirement age 387 ms; maximum 12 ms.
The 2 ms fallback applies only when the request is still outstanding
at retirement, not to scheduling or Bluetooth completion latency.

The CM4 directly read real outbound IPv4 headers at the H4 TX slot.
It did not compute TCP checksums or replace lwIP verification. Both modes
retain the installed callback. The samples do not establish an ARM9 CPU
saving, long-run stability or a throughput gain. SSH shutdown was requested.
