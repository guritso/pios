# Physical IRQ sampler — VITA IV, 2026-12-21

Diagnostic sources only. ARM9 image SHA-256
`6376187a383ac93161302983d5721f0c00c1ff001bc7f6327e1d5c8a48773d21`.
The temporary loader checked stock IRAM and pSRAM hashes as in
`../../cm4-net/replay.py` and replaced IRAM [d4,130) in the RAM payload.
The 92-byte dispatcher replaces the old slot lookup and uses adjacent
zero padding. No change to stock pSRAM. Build in a scratch directory:

```sh
clang --target=arm-none-eabi -mcpu=cortex-m4 -mthumb -nostdlib -fuse-ld=lld \
  -Wl,--image-base=0,-Ttext=0xd4,-e,dispatch irq.S -o irq.elf
llvm-objcopy -O binary -j .text irq.elf irq.bin
sha256sum irq.bin
# 4d51131e85440348072bb26f100b3f2cd6ae15f148cdd09f31cfa67784a9951f
```

`sampler.inc` archives the ARM9 additions to net/pan/pan.c: call
`sample_irq(up)` after updating `online` in pan_poll, and `irq_report(out)`
instead of the ordinary BT_OP_REGS report. The first `bt regs` starts a
sweep; two subsequent reads return hexadecimal ms:count:ticks in line
order. After consuming the controller version, ARM9 selects a single
channel at shared +328 and reads 16-bit completions at +322 and 32-bit
total ticks at +324. Each window closes with selector 255 and a 30 ms
drain before snapshot. This is a boundary guard, not a handshake.

CM4 tail-calls unselected slots. For the selected slot it skips timing
when SysTick enable or interrupt is set, otherwise programs a 24-bit
core-clock downcounter around BLX, stops it and rechecks the selector.
Only completions still selected are counted. This changes SysTick state
and adds 16 bytes of stack on the measured path. Ticks include call,
return, timer read and nested work; they exclude most dispatcher overhead.
No wrap detection. Zero counts cannot establish absence of interrupts.
No IRQ was forced on hardware. Unicorn exercised all 13 returning paths
with a synthetic 1234-tick interval, then checked HCI with sampling off.

## Hardware observations

The first successful boot was manually interrupted and is excluded. On
the next boot Bluetooth was ready in 248 ms. Arch NAP, DHCP and SSH
worked. [Raw samples](samples.csv) are decimal, one 1000 ms window per
IRQ per sweep, not simultaneous. Idle means no added ping traffic; SSH
starts and collects each sweep. The second sweep ran during Arch
`ping -i 0.025 -s 256` over PAN: 621/621 replies over the entire load
interval (including SSH setup and margins), mean RTT 15.820 ms. SSH
returned both pages and subsequent stats. A shutdown request was sent;
SSH timed out and the link went down without power-off confirmation.

| IRQ | Manual label | Idle/s | Ping/s | Mean ticks, idle | Mean ticks, ping |
|---:|---|---:|---:|---:|---:|
| 2 | BT_TIMER0 | 799 | 799 | 12285.8 | 12310.8 |
| 8 | ARM9_LINE1 | 1 | 118 | 173.0 | 247.0 |
| 9 | ARM9_LINE0 | 0 | 78 | — | 8668.3 |
| 10 | BT_TIMER1 | 800 | 799 | 762.5 | 867.8 |
| 12 | ARM9_GLOBAL | 0 | 0 | — | — |
| 21 | PAGE_TIMEOUT | 744 | 317 | 5297.2 | 5503.9 |
| 22 | SYNC_DETECT | 53 | 393 | 2668.5 | 2668.9 |
| 23 | RX_HEADER | 55 | 395 | 10948.6 | 11311.3 |
| 24 | BT_TIMER2 | 797 | 800 | 1432.3 | 2254.4 |
| 25 | PKD | 105 | 396 | 8016.9 | 7534.3 |
| 26 | PKA | 56 | 394 | 3000.6 | 2972.3 |
| 27 | AUX_TIMER | 0 | 0 | — | — |
| 31 | BT_TIMER3 | 799 | 800 | 786.2 | 879.0 |

The four BT timers stayed near 800 completions/s. IRQ2 had the largest
measured tick total in both sweeps. IRQ21 decreased while IRQ22–23 and
25–26 increased. Manual labels do not establish packet semantics. IRQ12
and IRQ27 had no completions, and IRQ3 was excluded. These windows cannot
be added to estimate CPU utilization or establish a live core frequency.
