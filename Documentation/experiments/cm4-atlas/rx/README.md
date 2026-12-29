# RX partial sums delivered by the normal H4 notification

RAM-only experiment, controller 17.47.4. Board ARM9 SHA-256
`afdd7e9eaaf0dcd68b25c5ffe2cb28e71d0bbc2e8b1cb0dd584329d2e1537045`.
This tests a side calculation in parallel with the production input
path. No change to lwIP verification, acceptance, or TCP state.

## Ownership and notification

Stock pSRAM 1000b4ba calls 1002c574 after filling H4 RX. That function
publishes the byte count at 301003f8 and ORs 0x40 into 52700038 at
1002c58a. The phone’s ARM9 handles its mailbox RX via
IRQ29; IRQ30 means TX slot release. This probe does not reassign either
line, acknowledge a second interrupt, or synthesize a register write.
The manual's CM4 IRQ8/9 name the other direction. These observations
do not map every bit of the undocumented registers.

Redirect only this BL to the verified repacked version publisher's
entry at 1000ccec. It saves registers and checks PRIMASK and BASEPRI.
IRAM E4 checks FAULTMASK and IPSR. If permitted and enabled, sum the
current 1–500 bytes at 301005f4 as little-endian halfwords with zero
padding of an odd tail. Publish the raw sum at shared +324 and length
tag at +322, DMB, restore registers and tail-call the stock publisher.
+329 is the enable byte (the consumed version terminator). The original
pre-sleep slot is untouched. No payload logging.

ARM9 copies bytes as usual, consumes metadata before releasing that
same slot and clears the tag before acknowledging consumption. This
single-slot lifetime, not uniqueness of length, prevents stale reuse.
An absent/mismatched tag falls back to ARM9. There is no separate
request, reply wait, or completion poll. A queued slot retains its sum.
`bt regs` reports cumulative counters then cycles local (0), compare
(1), remote with fallback (2). One slot can cross a mode boundary.

The additional parser joins split H4 records and ACL continuations.
It subtracts H4/L2CAP/BNEP/IP prefixes, handles odd alignment, and
adds the TCP pseudo-header. It checks ICMP and TCP in unextended IPv4
IHL 5 traffic on one active reassembly. Mixed H4 records in one slot
can require summing slices locally. Counts are diagnostic, not an
exhaustive protocol decoder or proof that all bytes went through CM4.

## Offline checks

Use the IRQ-based PAN lab snapshot, `pan.patch` and `sum.inc` in net/pan.
Keep the image loader separate from the normal USB queue. Pass rx.bin
and publish.bin to instrument.py after verifying the original inputs.
With RX pointing at this directory, NET at build/cm4-net and ROM at the
32 KiB ROM, from the isolated board build directory:

```sh
for name in rx publish call; do
    entry=$name; addr=0xe4; src="$RX/$name.S"; opts=
    case $name in
        publish) addr=0x1000cccc; src="$RX/../pair/publish.S" ;;
        call) entry=callsite; addr=0x1000b4b8; opts=,--defsym=target=0x1000cced ;;
    esac
    clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -nostdlib -fuse-ld=lld \
      -Wl,--image-base=0,-Ttext=$addr,-e,${entry:-$name}$opts "$src" -o "$name.elf"
    llvm-objcopy -O binary -j .text "$name.elf" "$name.bin"
done
# call.bin includes two alignment bytes; BL at +2 is 01 f0 17 fc.
PYTHONPATH="$RX/../../cm4-net" uv run --no-project --with unicorn python -B \
  "$RX/context.py" "$NET" "$ROM"
uv run --no-project --with unicorn python -B "$RX/dual.py" "$NET" "$ROM"
```

`context.py` observed zero masks and IPSR at the stock handoff for
version and buffer-size replies in Unicorn. `dual.py` executes the
linked ARM9 receive path and CM4 publisher. It bridges MMIO explicitly,
injects IRQ29 status and stubs the BTstack consumer. Four configurations
including masked execution checked lengths 1 and 500, odd splits, H4
aggregation, L2CAP continuation, TCP and ICMP plus a corrupted TCP sum.
The test checks metadata at the guest doorbell write, not RF timing.

## VITA IV, 2026-12-21

RAM boot confirmed BT ready in 248 ms. Five early connectivity probes
did not return before the first SSH command. All 720 measured ICMP
requests returned. [Samples](rounds.csv) are cumulative snapshots from
`bt regs`. The `mode` column refers to the preceding interval; `bytes`
counts only tagged H4 bytes. Control traffic, including SSH, is included.

Two sequences of local, compare, remote. Each interval ran 80 ICMP
requests (128-byte payload, 25 ms requested interval), then an HTTP
download from `http://10.42.77.1:8080/speedtest-1m.bin`. Six HTTP 200
responses of 1,048,576 bytes. The local count includes startup. Timer 2
measured 26,024 ticks/ms. Divide the sum of tick deltas by 26.024 and
by total slot count per mode, not by packet count.

| Mode | H4 slots | ARM9 us/slot | HTTP KiB/s |
|---|---:|---:|---|
| ARM9 local | 7169 | 14.392 | 223.0, 222.9 |
| CM4 with ARM9 comparison | 7032 | 14.861 | 222.6, 223.2 |
| CM4 result only in diagnostic | 7032 | 1.351 | 222.1, 222.4 |

The remote-only intervals used 2,240,948 tagged bytes versus 2,240,786
in compare. The local-vs-remote reduction was 90.6% **inside rx_sum**.
This includes timer and metadata access but not copying, reassembly,
CM4 cost, or the network stack. The local control uses this diagnostic's
byte loop, not an optimized lwIP checksum. No system CPU or throughput
gain has been established. The original lwIP still checks input.

The first odd-test snapshot is a separator after SSH setup. The next
two intervals each ran 30 ICMP requests at each payload length 1, 127,
499 and 1401 (35 ms requested interval), compare then remote. All 240
returned. At the final snapshot, CM4 had supplied 15,368 sums covering
4,629,034 bytes, including 7,683 compared directly with no mismatch.
No local-count increment within any enabled interval. The extra parser
reported 4,731 TCP and 725 ICMP checks across all modes with zero
failures; this includes startup and control traffic. The diagnostic
does not measure delivery of each individual physical IRQ. Final queue
stats: zero full, errors, late TX completions and TCP drops. Shutdown
requested over SSH.
