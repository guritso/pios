# Files 1.0.1

Standalone graphical file manager for the PiOS local display or a
window provided by Desktop. It navigates actual VFS directories with streaming
pagination. Selecting a file shows its byte size when available and a bounded
ASCII text preview; binary files are not shown as text.
Device nodes are not opened at all. Directory browsing and file inspection
are read-only. Explicit actions in the context menu can modify files.

```sh
pkg -S files
DISPLAY=:0 files
DISPLAY=:0 files --light /sd
```

Up/Down (2/8) select a row, Left/Right (4/6) move one page, OK (5) opens a
directory or file information. Back (right softkey) returns to the parent
directory, or closes the app at the root. Menu (left softkey) opens the
context menu from the file list; it no longer jumps to the root.
Green refreshes the directory. OK or either softkey closes file information.
The previous directory selection is restored when going up. If launched from
Desktop, Red retains the window manager's normal close behavior.

Press Menu or * to open the context menu. Copy (regular file), Cut (file or
directory), Paste here and Delete use the generic VFS operations. Existing
destinations are never overwritten. The Delete confirmation defaults to
Cancel, identifies the selected pathname, and permits empty directories
only; there is no recursive delete. Files does not pretend an asynchronous
copy is complete: it reports "Transfer queued" and Green refreshes the list.
Existing kernel storage guards and restrictions remain effective. Directory
copy and cross-volume moves are not implemented by the underlying VFS.

The default theme is dark. Desktop can pass `--light` or `--dark`.
Run `make -C apps/files check` for the disposable-card ARM validation,
including cancellation, copy collision, move, and explicit deletion.
