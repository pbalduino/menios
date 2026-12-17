# VFS Streaming I/O and Buffer Cache

## Current State

The ext2 driver opens regular files by inode. Its file operations perform
positional I/O, sparse writes and truncation. An explicit `fsync` drains the
filesystem cache and the parent disk cache and waits for the device flush.
The VFS also has streaming and whole-file buffered adapters for other drivers.
Writable opens through these adapters require the driver’s `write` hook.
Read-only opens use `read_all` when available and fall back to streaming
`read`. Buffered dirty handles use `write_all` at close.

FAT32 implements offset-based reads and writes, and its sector access uses
`bread()`, `bget()` and owner-held `bwrite()`. The cache is part of the filesystem
path. See [block devices](block_devices.md) for buffer ownership and writeback.

## tmpfs file growth

Seeking past the end of a regular file in `/tmp` only changes the descriptor
position. A subsequent nonempty write allocates enough contiguous heap space
for the file and fills the gap with zero bytes before publishing its new size.
A zero-length write preserves both the file size and the descriptor position.
The mount lock covers allocation, gap initialization, data copy and size update.

File positions and lengths fit in a signed 64-bit offset. A relative seek past
that limit returns `EOVERFLOW`, a seek before byte zero returns `EINVAL`, and
a write whose end exceeds the limit returns `EFBIG`. A representable write
can still fail with `ENOMEM` if the kernel heap cannot hold the buffer. A
rejected seek or failed growth preserves the file contents, size and position.

## Cache and Writeback

The cache has up to 512 buffers for blocks no larger than 4 KiB. A device/LBA
has one reservation even while its first read is pending. Other readers or
writers wait for initialized data; failed reads release the reservation and
wake waiters to retry.

`block_device_write()` marks owned buffers dirty. The dirty-limit heuristic
(`BCACHE_DIRTY_LIMIT`, currently 128) can flush an idle dirty buffer. Eviction,
explicit flushes and FAT32's synchronous `bwrite()` also drive backend writes;
there is no independent background write-behind worker.

Flushes retain exclusive buffer ownership until I/O completion. They cannot
clear a newer write's dirty state or complete against a reassigned slot. Failed
eviction preserves the old bytes and key and fails the new acquisition. Failed
invalidation or shutdown writeback also retains recoverable dirty data. Callers
release their buffers before device-wide flush/invalidation.

## Read-Ahead

The block layer detects sequential requests and also prefetches after multi-block
reads. `BLOCK_DEVICE_READAHEAD_WINDOW` is four blocks, bounded by the device's
remaining capacity. Prefetch uses synchronous `bread()`/`brelse()` calls; this is
not asynchronous I/O or a separate prefetch thread.

## Metadata and Positional Reads

The `.stat` callback in `file_ops` supports descriptor metadata. VFS also exposes
`vfs_path_info()` for path queries and caches `fs_path_info` on open handles.
Ext2 queries the open inode. FAT32 and pseudo-filesystems provide their own metadata; see
[filesystem architecture](filesystem.md).

The `.read_at` callback performs positional reads without advancing the open
file's offset. Ext2, FAT32 and tmpfs use this path for private file-mapping snapshots,
which are populated before mmap returns. Page faults do not perform VFS reads;
see [per-process VM](per_process_vm.md).

## Validation

- `make test-block-cache` covers overlapping reads/writes, in-flight reservation
  uniqueness, eviction failures, read retry, pressure/device flushes and bwrite.
- `make test-scheduler` verifies that a real cache waiter can resume under heap
  allocation failure without stale wait nodes.
- `test/test_tmpfs.c` in `make test` checks gaps within existing capacity and
  across reallocation, overwrites, empty writes, failed growth and seek limits.
  `make check-vm` exercises the same zero-fill rule through guest file descriptors.
- `make test` includes FAT32, VFS partial-read, seek, append/truncate and metadata
  regressions alongside these focused targets.
- `python3 scripts/qemu_shell_validation.py --interactive-only` checks `/home`
  write/read on the selected root with the network device present, plus shell/job-control behavior.

The native runner uses a snapshot and does not verify persistence across boots
or recovery from power loss. Host tests inject backend errors; they do not
establish recovery from physical device faults. The original implementation was
tracked by #295–#298; concurrency/error-path corrections are tracked by #446.


User reads and writes check the user address range before passing a buffer
to a filesystem. Reads validate the destination chunk before consuming file
data and copy out after the backend returns. Kernel console output explicitly
uses a kernel buffer even while serving a user process.
