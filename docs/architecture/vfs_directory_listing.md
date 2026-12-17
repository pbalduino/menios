# VFS directory listings

`vfs_list()` merges a filesystem's entries with mount points that are direct
children of the requested, normalized absolute directory. A filesystem-relative
path of `/` does not identify the global root.

For example, with mounts at `/tmp`, `/dev`, `/proc`, `/tmp/tools` and
`/tmp/tools/cache`:

- `/` includes `tmp`, `dev` and `proc`.
- `/tmp` includes its files and `tools`, but not its own mount or sibling mounts.
- `/tmp/tools` includes that filesystem's contents and `cache`.
- `/dev` and `/proc` include their own contents.

Nested mounts also appear under ordinary subdirectories of a filesystem.
Only immediate children are synthesized: mounting `/a/b` alone does not create
an implicit `/a` directory. Entries use basenames, and a mount shadows a
same-named underlying entry without producing duplicates. VFS ordering is unspecified.

The userspace `ls` command sorts by bare name in C/POSIX byte order by default
(#443), ignoring the display suffix `/` when comparing names. `ls -U [DIR]`
preserves the VFS order, including mount points. Sorting belongs to the utility,
not to the VFS or filesystem drivers. See [ls usage](../userspace/ls.md).

Direct mount entries are snapshotted under the VFS lock. Filesystem listing and
consumer callbacks run after releasing that lock. A consumer's request to stop
prevents further entries; a driver failure remains a failure, even if child
mounts exist. Snapshot allocation failures abort the listing and release any
entries already allocated.

## Regression validation (#417)

`test/test_vfs_list.c`, included in `make test`, exercises actual tmpfs, devfs and
procfs mounts, a synthetic root/nested filesystem, normalized paths, mount
shadowing, iterator termination, error propagation and SYS_LISTDIR buffer bounds.
The pre-fix implementation reproduced unrelated mounts in `/tmp`, `/dev` and
`/proc`; the new cases pass with the correction.

To check the real shell and utilities on a disposable QEMU snapshot:

```
make build
python3 scripts/qemu_shell_validation.py --listings-only --cpus 1
```

This verifies root mount entries exactly once, empty tmpfs, a file created with
`touch`, isolated procfs/devfs listings, default name sorting, and `-U` enumeration order. The controller retains serial logs
and a screenshot, then terminates its VM. The fixture exists only in that VM's
tmpfs. Nested mounts are covered by the host tests because the shell has no mount
command for constructing them.

Validation on 2026-12-07: `make build` succeeded; 30 focused host tests passed
(9 new listing cases plus VFS open/create, tmpfs, devfs I/O and pseudo-filesystem
stat tests). The native check passed with one configured CPU: root contained
`dev/`, `tmp/`, `proc/` once each; fresh tmpfs was empty and then contained only
`listing-fixture`; procfs and devfs exposed only their own entries.

## Mount lifetime

Path lookup pins the selected mount before releasing the mount-table lock.
A successful open transfers its pin to the file until the last descriptor
reference closes. Unmount returns `EBUSY` for active operations, open files,
working directories, child mounts and the root. After unmount, paths resolve
against the underlying filesystem again. Opening `/proc/mounts` captures a
snapshot with the source, target, filesystem type and mount options.

The SDK exposes `mount` and `umount` in `<sys/mount.h>`. A runtime target
must be an existing directory. Each tmpfs mount owns an independent instance.
`mount -t tmpfs tmpfs /home/mnt` mounts one there after the directory is
created. `mount` lists the snapshot and `umount /home/mnt` releases it.
`make check-vm` exercises open files, remounting and read-only creation.
