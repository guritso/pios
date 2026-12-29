# Identify a file

`file [-b|--brief] [--] FILE` examines one PiOS path. Use `-b` to print only the type; put `--` before a filename beginning with a hyphen.

```text
$ file /bin/sh
/bin/sh: ELF 32-bit LSB executable, ARM
$ file -b /tmp
directory
$ file /proc/version
/proc/version: ASCII text
```

The [applet](../usr/file_cli.h) tests for a directory, then reads at most 512 bytes. It recognizes empty files, ELF headers, the PiOS v1 swap header, PNG, JPEG, GIF, PDF, gzip and ASCII text. Unrecognized bytes, including non-ASCII text, report `data`. A matching header is **not** proof of a complete, trusted or [loadable app](apps.md). For active swap use `swapon --show`: an open swap file may be locked against reads.

[ARM command tests](../tests/file_cli.py)
