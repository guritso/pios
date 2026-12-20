# PiOS nano

A standalone PiOS editor with nano-style shortcuts, implemented for the
PiOS ABI. It is independent of GNU nano. Build with `make -C apps/nano`.
Use `make -C apps/nano check` with a current ARM emulator build or set
`PIOS_TEST_BUILD` to its build directory.

Install with `pkg -Sy nano` on pkg 1.1.0 or later. Run `nano /sd/note.txt`.
For an SSH command, allocate a PTY with `ssh -t root@HOST 'nano /sd/note.txt'`.

| Action | SSH terminal | VITA |
| --- | --- | --- |
| Save and confirm name | Ctrl+O, Enter | Left soft key, OK |
| Exit | Ctrl+X | Right soft key |
| Confirm save on exit | Y, Enter | OK, OK |
| Discard on exit | N | Right soft key |
| Cancel prompt | Ctrl+G | Left soft key |
| Move | Arrows, Home, End, Ctrl+Home, Ctrl+End | Up/down move one character left/right |
| Delete previous character | Backspace | * |
| New line | Enter | OK |
| Switch abc / ABC / 123 | Keyboard shift | # |

Tap a digit repeatedly within 700 ms. The green key ends a multi-tap
sequence early. Use 0 for space and 1 for punctuation.

The local frontend uses /dev/fb0 and /dev/input0 with the console's Noto
Sans Mono glyphs (see ../../drivers/video/LICENSE-Noto). SSH uses the PTY
alternate screen. Text accepts ASCII with LF and tabs.
Tabs occupy one cell. Ctrl+C interrupts the process without a save prompt.

Saving stages NAME.new beside NAME. For an existing file, the editor checks
its contents against the loaded snapshot, renames NAME to NAME.bak, installs
NAME.new and removes the backup. Avoid concurrent writers. The rename pair
is not atomic. After a power interruption inspect both siblings before
recovering. A pre-existing backup blocks replacement. Save As requires a
new name.

## Large documents

Version 1.1.0 stores text in linked 4096-byte blocks. Three slots handle
splitting. The process requests up to five more zeroed pages as needed.
The 32 KiB cache is independent of document size. Once it fills, the
editor spills blocks to an exclusively created /sd/.nano-*.tmp file.
Leave room for that file and the complete staged save. The current
signed seek offset limits scratch storage to just under 2 GiB including
block headers and unused space. No maximum-size card test has been run.
A streaming BLAKE2b digest detects changes to the original before replacing
it. After abnormal termination, stale work files may need manual cleanup.
Only remove a work file once its editor has exited.
