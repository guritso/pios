# Interruptible work budget (physical sweep below)

This is a throughput experiment, not a sleep residency or CPU utilization
counter. At the stock pre-sleep slot A04 the worker runs only with all
four masks/context checks clear. It always forwards to 10027139. The
76 bytes at E4–12F use zero padding before the stock read at 134; this
is a provisional allocation for a RAM-only diagnostic. No IRQ hooks,
clock changes, SysTick ownership or additional pSRAM allocation.

Build from this directory, with `ROM` set to the stock CM4 ROM path:

```sh
out=../../../build/cm4-atlas
mkdir -p "$out"
make -C ../../cm4-net ../../build/cm4-net/host.bin
clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -nostdlib -fuse-ld=lld \
  -Wl,--image-base=0,-Ttext=0xe4,-e,budget budget.S -o "$out/budget.elf"
llvm-objcopy -O binary -j .text "$out/budget.elf" "$out/budget.bin"
PYTHONPATH=../../cm4-net uv run --no-project --with unicorn python -B verify.py \
  ../../../build/cm4-net "$ROM" "$out/budget.bin"
```

Unicorn verified selectors 0–4 and 255, the exact mix count per original
callback, and an IRQ9 during the 512-iteration block with a concurrent
selector change. The resumed block finishes, then the next callback
observes the new mode. The HCI response and WFI were checked. A native
fixture exercised ARM9 time/count wrap, report order and link loss.

ARM9 lab integration: clear shared +328 and +324 after version consumption.
Include `sampler.inc` after rx.h, call budget_poll(up) in pan_poll after
updating online and use budget_report(out) for the temporary BT_OP_REGS.
Apply instrument.py only to the temporary firmware packet. ARM9 image
SHA-256 `3fd94a30a7684df68a9d6807a15b89211de042ac274680af5472afc35bafaa3d`.

First `bt regs` arms a 1500 ms delay then five consecutive windows of at
least 600 ms. Second read after completion returns mode:ms:jobs:H4_RX_bytes.
Use no added traffic, ICMP ping and a 1 MiB LAN HTTP speedtest in separate
sweeps. Check RX deltas for overlap; these are not HTTP payload counts.
Modes 1/2/3/4/1 correspond to 0/32/128/512/0 iterations per callback.
Compute iterations/s as jobs × iterations × 1000 / elapsed_ms. One block
can straddle each boundary. The zero-work controls still pay wrapper and
counter overhead. The synthetic add/XOR loop does not predict lwIP packet
rates. Check HCI continuity, loss and latency alongside throughput.

## Physical VITA IV — 2026-12-21

USB RAM boot confirmed BT ready at 247 ms. Arch NAP and SSH worked.
[All 15 windows](samples.csv) lasted 600 ms each. For 512 iterations
per callback:

| Workload | Completed blocks | Iterations/s | H4 RX bytes |
|---|---:|---:|---:|
| No added traffic | 2345 | 2,001,067 | 0 |
| ICMP | 2161 | 1,844,053 | 7616 |
| HTTP | 1616 | 1,378,987 | 144739 |

Arch `ping -D -i 0.025 -s 256 -w 6` reported 235/236 replies, 14.143 ms
mean RTT over the whole run. Sequence 236 was not observed by the deadline.
The initial HTTP server's ephemeral port was blocked by UFW (SYN to
41911, TCP -13); that sweep was discarded. `speedtest` against
`http://10.42.77.1:8080/speedtest-1m.bin` returned HTTP 200, 1,048,576
bytes in 4636 ms (220.8 KiB/s, TTFB 20 ms). SSH returned the results
and final stats. The HTTP rate spans all modes and time outside the
sweep. The busy window had 144739 H4 bytes versus 140989 and 141693
in the two controls. This single ordered run demonstrates concurrent
execution, not a bound on spare cycles or proof of unchanged performance.
