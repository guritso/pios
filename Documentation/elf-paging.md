# Which executable pages stay in RAM?

The ARM [ELF loader](../kernel/proc.c) can reload a clean **4 KiB** page from a pinned, read-only SD executable instead of consuming swap. It applies only to disjoint, full file-backed pages of read-only `PT_LOAD` segments in a loose SD ELF or an installed SD package. Writable data, BSS, stacks, partial/overlapping pages and resident executables are loaded eagerly.

A loose ELF pins a read-only FAT handle. At launch PiOS records a BLAKE2b-128 digest of each eligible page and checks it on reload; this detects changes since launch, **not who published the file**. A signed [package](pkg.md) instead pins the installed generation and verifies against its authenticated block information. Updating or removing a name cannot silently replace instructions in a running process. Conflicting writes or unmount are refused while an image is pinned.

A translation fault loads the needed page. Clean pages can be reclaimed without swap; dirty anonymous memory needs a separate reclaim path. An unavailable or altered page is not mapped. Initial verification, metadata and cold card reads still cost time: demand paging saves resident frames, not all I/O.

**Check:** after building the PAN ARM image with `make arm`, run `bash tests/lazy_ro/run.sh small`. The [harness](../tests/lazy_ro/run.sh) uses offline uv dependencies (Unicorn, PyNaCl, pyfatfs, setuptools<81), disposable media and real guest page tables. Additional modes include `large`, `large-swap`, `tamper`, `signed`, `signed-remove` and `signed-tamper`. Those fixtures check fault/reload behavior, not physical throughput.
