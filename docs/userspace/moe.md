# moe — meniOS editor

Run `moe /etc/network.conf` from Mosh, or `moe /home/test.mosh` to create a
script. `moe` follows the name of `mosh` (meniOS shell). The executable is
installed at `/bin/moe` by the normal image build.

| Key | Action |
| --- | --- |
| Ctrl+S | Save |
| Ctrl+Q | Quit; if modified, Y explicitly discards, any other key returns to editing |
| Ctrl+Z | Undo the latest modification, including indentation or deleting a line |
| Ctrl+D | Delete the entire current line; the only line becomes an empty buffer |
| Ctrl+A / Home | Beginning of line |
| Ctrl+E / End | End of line |
| Arrows | Move; scroll vertically and horizontally to keep the cursor visible |
| Page Up / Page Down | Move by one visible page |
| Tab / Shift+Tab | Add four spaces / remove up to four leading spaces or one leading tab |
| Enter | Insert newline |
| Backspace / Delete | Delete before / at the cursor; join lines at line boundaries |

The status bar shows the filename, line, visual column and `*` for unsaved
changes. A steady reverse-video block marks the editing position, including
empty lines and the end of a line. Moving it restores the previous cell without
changing file contents. Navigation does not modify text. Undo restores one
previous edit; it is not an undo history or redo command. Ctrl+C/Ctrl+V clipboard operations
are deferred. Existing tabs are displayed at four-column tab stops.

## Files and saving

This version accepts printable ASCII, tabs and LF newlines. It rejects NUL,
other control characters, CR/CRLF and non-ASCII bytes instead of silently
changing them. Files are limited to 65,536 bytes and lines to 4,096 bytes
(excluding LF). Empty files and the presence or absence of a final newline
are preserved exactly. Edits exceeding either limit leave the buffer and
undo unchanged. Only regular files are opened; device streams are rejected.

Saving first writes a new sibling `FILE.moeN.tmp` (N from 0 to 99), closes
it and reads it back to verify the contents. For an existing file, it also
creates and verifies `FILE.moeN.bak` containing the previous saved version.
Existing sibling names are skipped; they are never silently overwritten.
The temporary file is then renamed over the destination. Successful saves
retain the backup; the status bar gives its path. Old backups can be removed
when no longer needed. If all 100 sibling names are occupied, saving fails
without changing the buffer. Paths must leave room within 256 bytes for the
suffix and terminator.

A changed original is detected before saving and rejected with `EBUSY`.
Short writes and interrupted writes are retried. Failed allocation, I/O,
verification or rename leaves the unsaved buffer available. If replacement
fails after a verified backup was made, use the reported backup to recover
the original. A clean save clears `*`; a failed save never does.

On ext2, renaming the temporary file over the destination replaces the name
atomically for running processes. moe closes and rereads the temporary file,
but its save path does not call `fsync()` on the file or parent directory.
A verified save can therefore still be lost on sudden power failure. The
verified backup is available for recovery. [Ext2 persistence guarantees](../architecture/filesystem.md#explicit-persistence)

The default image stores `/home` and `/etc` on the same persistent ext2 disk.
`/tmp` is volatile. `make build` generates a fresh disk image; rebuilding is
not a persistence test and replaces its files with build-time defaults.

After editing `/etc/network.conf`, run `netctl network reload` to apply it.
A shell script can be opened as `moe /home/test.mosh` and run with
`mosh /home/test.mosh`.

## Console and signals

The current meniOS console already delivers raw bytes without canonical
processing, echo, software flow control or kernel-generated control-key
signals. Full POSIX termios remains tracked in #336; its old completed state
was inconsistent with the source. `moe` uses the existing console and does
not require termios to be implemented first.

`MENIOS_TTY_CLAIM` reserves the input queue for the calling process so Mosh
and other readers cannot consume its keys; `MENIOS_TTY_RELEASE` returns it.
The kernel releases the reservation on process stop, exec and exit, including
forced termination. These operations do not implement POSIX process groups.
The editor must run in the foreground on `/dev/tty0`, without redirected
stdin/stdout. It supports console dimensions of 20–300 columns and 5–100 rows.
`TIOCGWINSZ` now reports the framebuffer's actual text geometry.

Ctrl+Z is undo while editing. An external SIGTSTP clears/releases the console
and stops the editor; `fg`/SIGCONT reacquires it and redraws. External SIGSTOP
also releases input in the kernel; SIGCONT redraws on return. SIGINT/SIGTERM
exit after clearing the display and releasing input (unsaved changes are lost
on external termination). SIGKILL cannot run application cleanup, but the
kernel still returns input ownership. No terminal mode settings are changed.

## Validation

`make test-moe` covers buffer edits, navigation, key decoding, bounds,
unsupported input, file preservation, allocation/short-write/write/rename
failures, backups and concurrent modification detection. TTY reservation
regressions are in `test/test_ioctl.c` and run with `make test`.

`python3 scripts/qemu_moe_validation.py` copies the image and uses real QEMU
PS/2 key events to create/edit/save/reopen a multiline file, check Shift+Tab,
arrows, Home/End, Page Up/Down, scrolling, undo, explicit discard, shell return
and reboot persistence. The guest `shell_check moe-signals` assertion covers
external SIGTSTP/SIGSTOP, SIGCONT, SIGTERM and SIGKILL cleanup. The runner also
verifies file bytes directly from the stopped test disk and checks cursor
visibility and old-cell restoration in framebuffer
screenshots. The user's disk is untouched.
