# Demand paging of executable images

The loader maps complete clean pages of read-only PT_LOAD segments from
ordinary SD ELF files or their authenticated installed package generation.
Partial pages, writable data, BSS, stacks and resident executables remain
eagerly loaded. The executable backing holds a read-only FAT handle or a
reference to the installed package image until all processes sharing it exit.
Detach and conflicting file writes are refused while a raw image is pinned.
A signed package update cannot replace the generation running in an existing
address space.

Raw executable pages are hashed with BLAKE2b-128 at launch, and each reload
verifies its saved digest. Signed package reloads verify the authenticated
block table. Failure or removal fails closed rather than mapping modified
bytes. Translation faults load the requested page and clean pages may be
reclaimed without swap. Anonymous memory pressure can reclaim inactive
process pages using configured swap, preserving the existing eight-frame
emergency reserve. The current instruction page and recently resolved pages
are protected across a scheduling yield.

Test with `bash tests/lazy_ro/run.sh small` on a PAN ARM build; modes also
include large, large-swap, tamper, signed, signed-remove and signed-tamper.
The standard Unicorn emulator supplies missing CP15 translation-fault
metadata from actual guest PTEs and decoded ARM/Thumb accesses. The emulator
rejects unsupported, unaligned, ambiguous or non-translation accesses instead
of manufacturing a page fault; no guest mappings or permissions are changed.
All tests use disposable virtual FAT media. Initial whole-file verification and cold SD
page reads can still add latency. These are generic executable-loader and
memory-management changes, not a Java or emulator-specific kernel path.
