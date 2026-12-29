# Two-header IPv4 queue experiment

Diagnostic ARM9 image SHA-256
`9314d0e51018a17e0613b43bfa505e21128c6ca74e28283a28ba44d4c8693409`.
Use `pan.patch` against the IRQ mailbox PAN lab snapshot in an isolated
tree, `pair.inc` beside tx.h, a full rebuild and the paired version of
instrument.py in the temporary packet loader. As in the [previous TX
experiment](../tx/README.md), lwIP IPv4 TX header generation is disabled
on the sole interface; TCP/UDP payload checksums stay on ARM9.

Here the ARM9 finishes checksums in owned Ethernet queue entries before
BNEP. `bt regs` reports cumulative totals and cycles the next mode:

- 0: ARM9 computes locally.
- 1: CM4 with an immediate request check on each eligible TX poll.
- 2: CM4 with a timer gate of about 1/6 ms between shared request reads.
  Early returns still cost timer reads and scheduler calls.

Neither CM4 mode waits for a second frame. When H4 TX is free, reserve
it, stage one or two 20-byte headers in its first 40 bytes, and publish
the count at shared +329 after consuming the version. Hold the selected
queue entries and block competing H4 sends. No HCI doorbell for staging.
The stock callback slot A04 leads to a small entry in the repacked
version publisher, then an 80-byte IRAM routine at E4. Only run with
interrupts unmasked in thread mode. For each header, the controller
returns a raw halfword sum: low halves at +322/+324, upper bytes at
+326/+328. DMB precedes clearing +329. ARM9 folds and complements.
This uses previously exercised version storage and existing H4 TX,
not a new permanent shared bank.

On timeout, compute locally from queue storage and avoid another
publication until the old completion. A late worker may read reused
TX bytes but only writes dedicated reply fields; the late sum is ignored.
Reset cancels ownership; queue reuse and ACK replacement clear cached
checksums. The scheduler deadline is checked on poll, not by a hard timer.

## Reproduction

From the lab image directory with the full lab path in PAIR:

```sh
for name in batch publish; do
    addr=0xe4
    if [ "$name" = publish ]; then addr=0x1000cccc; fi
    clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -nostdlib -fuse-ld=lld \
      -Wl,--image-base=0,-Ttext=$addr,-e,$name "$PAIR/$name.S" -o "$name.elf"
    llvm-objcopy -O binary -j .text "$name.elf" "$name.bin"
done
uv run --no-project --with unicorn python -B "$PAIR/dual.py" "$NET" "$ROM"
```

NET holds the cm4-net host.bin and host.elf. ROM points to the verified
controller ROM. The test loads this build's ARM9 binary and symbols;
it stubs BNEP availability and transmission and bridges shared memory
explicitly. Ten cases cover both batch sizes, local, immediate and
paced modes, blocked concurrent H4 submission, late completion, output
checksums and subsequent HCI traffic. This does not model radio timing.

## Hardware, VITA IV, 2026-12-21

USB RAM boot, Bluetooth ready at 247 ms. Seven startup pings did not
return before SSH became available. Arch PAN and SSH then completed
[all nine measured intervals](rounds.csv). Columns from jobs onward
are cumulative snapshots except n (pending headers) and rate (timer
ticks/ms). `bt regs` samples and changes mode; counters include SSH,
and the initial local interval includes boot. The first switch from
immediate to paced had one header outstanding, so per-mode deltas
are approximate. The final run had no pending, skipped or fallback work.

First six intervals: local, immediate, paced, repeated. Each included
80 ICMP requests (128-byte payload, requested interval 25 ms) and
`speedtest http://10.42.77.1:8080/speedtest-1m.bin`. All 480 replies
and six HTTP 200 responses with 1,048,576 bytes. The denser follow-up
ran 600 requests per mode at requested interval 5 ms. Actual durations
6.176, 6.466 and 6.121 s; do not assume a sustained 200 packets/s.
All 1800 replied. No further downloads in those intervals.

| Mixed work | Headers | Checks/header | Timed host us/header | KiB/s |
|---|---:|---:|---:|---|
| Local | 1007 | 0 | 5.93 | 223.2, 219.3 |
| Immediate | 991 | 6.28 | 22.61 | 222.2, 221.6 |
| Paced | 989 | 1.22 | 31.12 | 219.2, 220.8 |

Delta ticks / 26.024 / delta completed headers. This is instrumented
ARM9 work including staging, completion, early checks and measurement
overhead, not CPU utilization or controller execution time. Paced
checks fell about 81%, but 8091 early timer gate exits still cost time.
Under denser ICMP the corresponding costs were 4.86, 41.81 and 48.25 us.
Only 28/1952 requests in mixed traffic and 6/1239 in denser traffic
contained two headers. Overall 3191 requests returned 3225 usable sums.
Final stats: 11 queue-full events (9 after mixed rounds), zero TX errors,
zero late IRQ30 completions. Not localized to a particular mode.

Do not promote this path: staging and repeated scheduler checks cost
more than the local operation. There is little backlog to amortize at
this boundary. Prefer local IPv4 sums. A future experiment should measure
longer payload work and event-driven completion, not another timer gate.
SSH shutdown requested at end.
