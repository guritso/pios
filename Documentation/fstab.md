# Mount and swap settings at boot

PiOS reads **the card's** `etc/fstab` (visible as `/etc/fstab` and `/sd/etc/fstab`), not the host computer's fstab. Inspect existing contents before editing. Use a trusted card: a configured SD swap path may cause PiOS to create a file.

## Supported table

At most one entry of each kind is supported. This is an example, not a required replacement for an existing table:

```fstab
# source         target   type  options       dump pass
/sd              /tmp     vfat  defaults      0    0
ram              none     swap  sw,size=128K  0    0
/sd/swapfile     none     swap  sw,size=8M    0    0
```

- `/sd /tmp vfat` requests a [guarded SD scratch session](temporary-sessions.md). With no table or no `/tmp` entry, boot still tries the card. `noauto` on that entry explicitly keeps `/tmp` in RAM. A scan may be pending; existing RAM contents are never hidden.
- Swap sizes must be multiples of 4 KiB. A bare number or `K` means KiB, `M` means MiB. RAM defaults to and is limited to 256 KiB; SD defaults to and is limited to 8 MiB. Use `/swap` for the existing `/sd/swap`, or a canonical `/sd/<file>` outside PiOS scratch. PiOS validates the volume and swap header; it does not repurpose an unrelated file.
- Separate fields with spaces/tabs. Use `defaults` or, for swap, `sw`. Comma-separated `noauto` skips an entry; `nofail` logs activation errors without returning them. Comments start with `#` at field boundaries. The last two fields are optional and must be zero if present. The entire file must fit in 512 bytes. Arbitrary mounts, UUIDs and filesystem repair are not supported.

## Apply and inspect

```sh
mount -a
swapon -a
mount
swapon --show
```

Boot validates the whole table before applying it. If malformed, no entries are activated by it; `/tmp` remains in RAM. Runtime errors on one valid entry do not undo others. `mount -a` and `swapon -a` apply only their own entries and do not detach active volumes. Check `dmesg` for the result.

`swapoff -a` affects this boot only. To skip activation on future boots, change or remove the entry. Swap contents are **not** hibernation: process state is not restored, and plaintext from previous sessions may remain on the card.

[Parser](../fs/fstab.c) · [ARM tests](../tests/fstab.py). The umbrella `make check-storage` also requires private stock backup fixtures not shipped here.
