# Optional Dash port: ARM validation record

The default `/bin/sh` in this source is the [resident PiOS shell](../../sessions.md). Dash 0.5.12 was built separately as a freestanding ARMv5TE/Thumb executable with Newlib and the GCC runtime. The Dash source, historical patch snapshots, staging toolchain and ELF are **not distributed in this directory**. None of the paths from the original lab are prerequisites for building PiOS.

## What the experiment established

- The final ARM PAN and legacy fixtures ran **54 shell witnesses** (30 baseline and 24 extended). They exercised the upstream parser, functions, subshells, command substitution, pipelines, globbing, redirections, scripts, trap/job behavior and exit status. These are feature tests, not POSIX certification or a physical handset test.
- The final startup-vector probes exercised 100 external arguments, a 6,000-byte argument and a 7,000-byte environment value. A private PTY ran an interactive pipeline and background job, returned the expected status and reclaimed 514/514 free pages in its fixture. Those figures are specific to that emulated image, not available RAM on a VITA.
- A signed-package fixture launched the native Dash ELF via the normal verification path. The graphical fixture used the resident login and launched Dash as a child in a private PTY; it did **not** replace the default login shell.

The relevant pieces now present in PiOS are [process creation, fork and dynamic exec vectors](../../../kernel/proc.c), [descriptor semantics](../../../fs/fd.c), [the termios ABI](../../../include/pios/termios.h) and [private PTY tests](../../../tests/ptmx_arm.py). The resident parser and SDK environment helpers retain their own [limits](../../apps.md). There is no Linux ABI, dynamic linker or claim that FAT implements Unix ownership/mode bits. This directory is an evidence record, not a recipe to apply an old kernel patch.

## Provenance

Upstream: [Dash project](https://git.kernel.org/pub/scm/utils/dash/dash.git) and [dash 0.5.12 source archive](https://deb.debian.org/debian/pool/main/d/dash/dash_0.5.12.orig.tar.gz). The recorded archive SHA-256 is `6a474ac46e8b0b32916c4c60df694c82058d3297d8b385b74508030ca4a8f28a`. The experiment used the Debian Newlib ARMv4T Thumb/no-FP and GCC 14.2 Thumb/no-FP runtimes. The original upstream notices and GCC Runtime Library Exception govern those components; this record does not relicense them.

Retained inputs: [host undefined symbols](host-imports.txt), [native undefined symbols](native-imports.txt), [Newlib imports](native-imports-newlib.txt), and [toolchain archive hashes](toolchain-sha256.txt). Host libc symbols are not a statement of the PiOS ABI.
