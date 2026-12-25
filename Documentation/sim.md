# Local SIM card inspection (SC6531E Vita IV)

The initial SIM driver exposes **slot 1 only**. It is not a GSM modem,
network registration, telephony, SMS, RF, or subscriber authentication
implementation. No physical card result on Vita IV is claimed yet.

## Evidence and electrical sequence

Credit and comparison: [LoS-OS / kahurangitama](https://github.com/kahurangitama/losos)
[SIM experiments E-001 onward](https://github.com/kahurangitama/losos/blob/main/docs/GSM.md)
and [controller implementation](https://github.com/kahurangitama/losos/blob/main/os/platform/sc6531/src/sim.rs).
These document direct controller access on the SC6531E E281; that is not the
same board as Vita IV. PiOS implements its own asynchronous driver based on
those observations, the SC6531E register documentation, and the Vita IV
stock firmware disassembly.

| Address | Evidence / operation |
|---|---|
| 0x89000000 | Shared controller TX/RX and FIFO/control registers, LoS-OS experiments + Vita stock |
| 0x8b0000a8 | Module gate; Vita stock slot0 callbacks at 0x02c7ce–0x02c7da set bits 26/25; slot1 callback at 0x02c8b0 uses bit2; LoS-OS verifies bit2 on E281 |
| 0x8b000068 | Reset, stock slot0 0x02c7ea–0x02c80e bit20, slot1 near 0x02c8b0–0x02c8e2 bit7 |
| 0x8b0001e0 | Shared pin/slot mux bits3:2, stock routine 0xeaa8–0xeab4; select first slot with zero |
| 0x82001444 / 448 | A-die SIM0 voltage select / power-down (SC6531E §13.1.1.18–19) |
| 0x82001454 | Other SIM supply state; read only, never alter |

Offsets are relative to the stock firmware disassembly, not executable ARM
virtual addresses. The stock voltage routine at 0xe5e2 distinguishes slot0
LDO id10 from slot1 id11 and 1800/3000 mV; stock deactivation near 0xe83e
orders reset, clock, I/O, supply. ETU setup near 0xe518–0xe5a8 writes 2976.
The PDF does not provide sufficient detail for the entire SIM controller
register map, so the controller offsets also rely on LoS-OS and the
stock trace. Shared controller gate/reset selection must still be checked
physically on the Vita IV.

The driver refuses to acquire the controller when either rail is on. It
borrows only the needed gates, pulses the stock slot0 and shared resets,
preserves mux and voltage fields and configures the controller for initial
ISO 7816 timing (nominal 3.25 MHz, 372 ETU, no PPS). Reset, clock, and
output state are controlled explicitly around supply transitions. Two
1.8 V activation attempts precede a 3 V retry **only if no bytes arrived**.
Malformed/noisy ATRs never justify a higher supply voltage. Each timed
phase is scheduler-driven, with finite FIFO work and a 20-second overall
probe deadline. Normal exit and error paths isolate reset, stop clock,
disable I/O, power the SIM off, confirm readback, restore voltage/mux,
and relinquish gates. A failed cleanup sets an explicit sticky fault;
no new probe proceeds until reboot. No changes to the other rail.

## Interface

`sim status` (or `sim`) initiates a bounded local probe. It reports
whether the card answered, ATR length/convention/voltage, a masked ICCID
suffix when readable, basic PIN status from a legacy GSM file response
when available, and whether the supply returned to off.

Public `include/pios/sim.h` defines a fixed 52-byte version-1 ABI:
`SYS_SIM=92`, arguments `{operation, writable_status_pointer, sizeof status}`.
`SIM_PROBE` queues a fresh probe or joins an active one.
`SIM_STATUS` only returns the current snapshot, with no hardware activity.
The generic TTY/device-access and user-range checks apply before execution.
The same ABI works with an arbitrary user-space UI; on nonphysical
platforms it explicitly reports unsupported.

After a supported T=0 ATR, the only APDU instructions are SELECT FILE
(0xa4), GET RESPONSE (0xc0), and READ BINARY (0xb0), selecting MF 3f00,
EF ICCID 2fe2, and DF GSM 7f20 when applicable. Legacy GSM CLA a0 is first;
ISO CLA 00 is a conservative fallback. The 64-byte reply buffer and
timeouts are bounded. No card writes, VERIFY/UNBLOCK PIN, AUTHENTICATE,
IMSI reads, or modem/RF operations exist. Only the last four validated
decimal ICCID digits are exposed; raw ATR and file payloads are erased on
completion. T=1 or unsupported parameters report presence rather than
pretending to read files. Modern UICC PIN state can remain unknown.
A lack of ATR is reported as no answer, not proof that no card is inserted.

## Validation

`make check-sim` runs a host injected-I/O transport/rail fixture and the
actual ARM applet on Unicorn. The fixture covers successful GSM/ISO paths,
negative controls, bounded polling, malformed input, timeout, retry,
busy-supply refusal, and cleanup failure. Unicorn exercises unsupported
platform handling and command validation only. Neither test validates
actual board voltages, card signaling or production wireless operation.
