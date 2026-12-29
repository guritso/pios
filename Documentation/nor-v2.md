# VITA IV NOR layout 2

Run `make check-nor-v2 VITA_BACKUP=/path/to/private/backup` with the
two original matching leitura{1,2}.bin dumps, SHA256SUMS and the local PAN
prerequisites. The default directory is backup/. If needed, set BATTERY_PROFILE
to the absolute path of your own calibration header. Use `make check-live-v2`
for the host updater tests without private inputs.
The separate build-reclaim tree contains private board data and a loader
built with a public test seed. Never deploy that loader. Set PIOS_V2_READS
to a directory containing nor-read1.bin and nor-read2.bin to use a pair of
matching installed reads in the emulator. Otherwise the fixture synthesizes
the installed reset vector from the original image.

| NOR start | End exclusive | KiB | Purpose |
|---|---|---:|---|
| 000000 | 001000 | 4 | Installed reset sector |
| 001000 | 1c1000 | 1792 | A |
| 1c1000 | 381000 | 1792 | B |
| 381000 | 3a8000 | 156 | Loader and growth reserve |
| 3a8000 | 400000 | 352 | Fixed and running NV |

Each bank reserves 112 bytes for its signed header and three 512-byte
marker pages. Payload capacity is 1,833,360 bytes. The ARM extractor runs
after the loader returns control, reusing its RAM. Output starts at
0x14000000, scratch spans [0x141c0000,0x14380000), stack top is 0x143b0000.
The RAM budget for the running kernel still applies independently.

tools/vita_profile.py extracts pins, keys and audio constants at build time.
The signed kernel checks the layout and a digest over the installed reset
sector and fixed NV before using the profile. Running NV remains mutable.
The build still needs factory inputs, including the Bluetooth firmware.
The first sector and final 352 KiB come from the installed reads. The
composer discards the old slot area and old firmware directories.

The VITA4AB2 signed format separates this geometry from VITA4AB1.
The initial conversion overlaps both existing slots and requires a full
offline migration with independent USB recovery and fresh verified backups.
Never deliver it through a layout 1 package update. The layout 1 installer cannot compose a layout 2 image.

## Public kernel releases

The migration image boots A as 12.5.0 (signed ID 0x800c0500). The public
series starts with 1.0.0 (0xc0010000). For layout 2, the signer encodes
0xc0000000 | major << 16 | minor << 8 | patch. The catalog uses canonical
decimal versions of at most nine characters. The loader still compares
unsigned IDs. Major is 1 through 16383, minor and patch are 0 through 255.
Applications retain their own versions.

The migration kernel interprets catalog version 1.0.0 as legacy ID 1.
Use the signed SD inbox once for this transition. Verify the complete
staged file before renaming it to /boot/update.ab. The first boot writes
B and the second tries it. Keep A for rollback. After confirmation use
pkg 1.4.2 or later with pkg -Syu. Never sign a layout 1 payload as layout 2.

## USB observations and remaining validation

Two RAM boots on an installed layout 1 handset reported JEDEC EF4016 twice,
SR1 00, SR2 02, reset target 00381000 and all ones for both SFDP probes.
Mapped and serial reads agreed at offsets 0 and 36. These are samples,
not a full flash comparison. The RAM diagnostic built by `make check-sr-v2`
requires SR1 38 and SR2 02 before attempting a volatile change. Both runs
stopped at this guard (rc -1). The temporary and final fields remained
FFFFFFFF (unset). No status write, erase or program command was issued
by the trial. This does not establish the power-on default or why the
status differs from the earlier factory observations.

With initial SR1 00 the v2 driver skips status writes. The emulator
exercises both banks under this condition as well as the protected model.
Hardware write access and protection boundaries remain unverified.

The modeled SR1 values are 0x64 for A and 0x34 for B, returning to 0x38
on the simulated VITA. The emulator checks the commands against this
assumption. It cannot establish whether SEC/TB/BP on this NOR revision
protect exactly sector zero for 0x64. Verify protection independently
before enabling deployment. Also validate cold boot, recovery, power loss
and rollback on hardware. No change to the ROM USB protocol is required
by the model. No physical recovery test was performed for this layout.


## Offline tools

Run `make boot-ab` before using the host tools. The commands
`python3 tools/nor_v2.py sign --help` and
`python3 tools/nor_v2.py compose --help` describe the input order.
Only use disposable keys for tests. The composer checks two matching
installed reads, the original profile, loader descriptor and embedded
public key, signed banks and release ordering. Supply a trusted loader
from the matching build. The descriptor check cannot authenticate loader code.
The output contains private factory and running NV. Keep it outside Git.
The tool creates a new file and refuses to overwrite an existing one.
The host test exercises 454 failure points on a short update and a separate
full-size signed update, with readback and rollback.
