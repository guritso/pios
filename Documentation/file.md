# file

Run `file [-b|--brief] [--] FILE` in either PiOS terminal. Each invocation
accepts one path. Use `-b` to omit the path or `--` before a name starting
with a hyphen.

```text
$ file /bin/sh
/bin/sh: ELF 32-bit LSB executable, ARM
$ file -b /tmp
directory
$ file /proc/version
/proc/version: ASCII text
```

The ARM applet checks directory descriptors and samples up to 512 bytes
through a read-only descriptor. It recognizes empty files, ELF, the PiOS
v1 swap header, PNG, JPEG, GIF, PDF, gzip and ASCII text. Other samples
are reported as `data`, including text containing non-ASCII bytes.
Classification uses the sample alone. A recognized header cannot establish
that a file is complete or executable. Use `swapon --show` for active swap.
An active swap file may be locked against reads.
