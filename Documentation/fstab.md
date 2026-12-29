# Persistent boot settings on microSD

PiOS reads `/etc/fstab` from the card at `/sd/etc/fstab`. Both paths name the
same file. Use a trusted card. Boot may create a swap file at a configured
path. PiOS checks the FAT mirrors it uses, the volume flags and the PiOS
swap header. A conflicting ordinary file cannot become a swap file.

## Enable the existing swap file at every boot

First check `ls /sd` and `cat /etc/fstab`. If `etc` is missing, create it
with `mkdir /etc`. The following example **replaces the entire table**.
Keep existing entries if you already have a table.

```sh
write /etc/fstab /sd/swapfile none swap sw,size=8M 0 0
swapon -a
swapon --show
```

A successful boot with the same card reports `/sd/swapfile 0/8192 KiB`
before any pages are swapped out. The configuration and backing file
persist. Page ownership, running programs and memory contents are never
restored. Data from older sessions may remain on the card in plaintext.
`swapoff -a` only affects this boot. To disable activation on later boots,
add `noauto` to the entry or remove that entry from the table.

## Supported entries

PiOS follows the field layout of [Linux fstab(5)](https://man7.org/linux/man-pages/man5/fstab.5.html).
Its fixed volume layout supports these three entries, once each. To prepare
a multiline table on a computer, save it as `etc/fstab` at the root of the mounted
card. Leave the computer's own `/etc/fstab` unchanged.

```fstab
# source        target  type  options        dump pass
/sd             /tmp    vfat  defaults       0    0
ram             none    swap  sw,size=128K   0    0
/sd/swapfile    none    swap  sw,size=8M     0    0
```

- `mount -a` processes the `/tmp` entry. It requests a fresh PiOS session
  directory on a checked card, reusing an already active session.
  Large physical `tmp` directories are scanned across scheduler turns.
  While `mount` reports `SD scan pending`, `/tmp` stays in RAM; PiOS
  keeps a populated RAM fallback rather than hiding its files.
  `swapon -a` processes only swap entries. Reapplying the same settings
  leaves active tiers intact. Neither command detaches existing volumes.
- Boot tries both operations. With a missing table or an omitted `/tmp`
  entry, boot still attempts the usual card-backed temporary session.
  Use `/sd /tmp vfat noauto 0 0` to start with RAM-backed `/tmp`.
  An explicit `-a` requires a readable table.
- Use `defaults` or `sw` (swap only). Comma-separated options include
  `noauto` to skip an entry and `nofail` to log an activation error
  without returning it. Check `dmesg` after boot or a failed command.
- The PiOS option `size=` limits swap in KiB (bare number or K) or MiB (M).
  Use multiples of 4 KiB. Default and maximum sizes are 256 KiB for RAM
  and 8 MiB for SD. Use a canonical absolute SD path outside `/sd/tmp` and `/sd/PIOS-TMP`.
  The SD file grows as pages are stored.
- The table fits in 512 bytes. Separate fields with spaces or tabs.
  Blank lines and comments beginning with `#` are allowed. The optional
  final two fields must be zero. Escaped spaces, partitions by UUID,
  arbitrary mount points, dump and filesystem repair are unsupported.
- A malformed table prevents all automatic actions and leaves `/tmp`
  in RAM at boot. Runtime failures are logged individually. Successfully
  activated entries stay active if another entry fails.

`make check-storage` tests this behavior on disposable FAT images in ARM
emulation. No physical card is needed.
