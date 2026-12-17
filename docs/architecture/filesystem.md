# Filesystem Library

The storage stack now includes a minimal filesystem layer capable of mounting
and reading FAT32 volumes discovered on GPT-partitioned disks. The initial
implementation is intentionally small but provides the primitives needed to load
configuration files and, eventually, user binaries from persistent storage.

## Design Overview

- **Mount points** – `fs_mount_fat32_first()` scans the attached block device
  for GPT entries, validates their boot sector, and mounts the first partition
  that exposes a FAT32 volume. Callers receive an opaque `fs_mount_t` handle
  describing the mounted filesystem.
- **GPT awareness** – The mount logic parses the primary GPT header and partition
  table directly from the disk, avoiding assumptions about hard-coded offsets.
  Only partitions with a non-zero type GUID are considered; each candidate is
  validated against the FAT32 BPB before use.
- **In-memory FAT** – The driver loads the first FAT into kernel memory during
  mount. The table provides fast cluster-chain traversal for file and directory
  operations while keeping the code simple. The current disk image requires only
  a few hundred KiB for the FAT copy.
- **Read operations** – The API focuses on safe read access:
  - `fs_list_directory()` iterates a directory tree using a callback.
  - `fs_file_read()` streams a portion of a file into a caller-provided buffer.
  - `fs_file_read_all()` returns a kernel-allocated buffer containing the full
    contents of a file. The buffer is NUL-terminated to simplify text handling.
- **Write support (incremental)** – Buffered writes now cover truncation and
  overwriting existing files, as well as creating new directory entries for
  both files and subdirectories. The writer emits the full Long File Name (LFN)
  sequence alongside a unique 8.3 short-name alias so long filenames survive
  round-trips through legacy FAT tooling.
- **LFN support** – Long File Name entries are reconstructed so callers can use
  the human-readable names present on the EFI system partition (e.g.,
  `limine.conf`, `EFI/BOOT/BOOTX64.EFI`). The driver falls back to short 8.3
  aliases when no LFN metadata exists.

## Integration Points

- `src/kernel/fs/fat32.c` implements the GPT scanner, FAT32 parser, and the
  public API surface declared in `include/kernel/fs.h`.
- `user_demo_launch()` now demonstrates the stack end-to-end: it mounts the SATA
  disk through the VFS, walks the FAT32 directory tree (depth-limited), and logs
  both the top-level entries and the first layer of children to `com1.log`.
- The FAT32 mount plugs into the VFS dispatcher declared in `include/kernel/vfs.h`.
  `vfs_mount_fat32_root()` discovers the first GPT partition, registers it at
  the `/` mountpoint, and exposes generic helpers such as `vfs_list()` and
  `vfs_open()`. The open helper now returns `int` error codes and fills an
  output `file_t*`, rejecting write/create flags (`-EROFS`) while falling back
  to a read-only, buffered view when the filesystem driver does not offer a
  native `open` implementation.
- The VFS layer feeds the existing file-descriptor subsystem (`file.c`), so
  `fopen("/path", "r")` transparently loads data from the mounted FAT32 volume
  while other sources (serial, framebuffer) continue to use bespoke handlers.
- Userspace now reaches the filesystem via the usual Unix syscalls: `open`
  installs descriptors backed by the VFS, `read`/`write` reuse the existing file
  helpers, and `lseek` walks the per-file offsets maintained by the buffered
  `vfs_open()` context.
- Regression coverage exercises the syscall dispatcher and VFS bridge end to
  end: a Unity harness issues `SYS_OPEN`/`SYS_READ`/`SYS_LSEEK`/`SYS_CLOSE`
  requests, validating descriptor allocation, stream positioning, and error
  propagation for missing files or unsupported write flags.

## File Metadata (stat family)

The filesystem layer now exposes file metadata through a unified infrastructure
spanning the kernel, VFS, and individual filesystem drivers. This enables
userspace programs to query file properties via the POSIX stat() family.

### Architecture

**Kernel Infrastructure** (`include/kernel/fs.h:24`, `src/kernel/fs/fat32.c:2721`):
- `struct fs_path_info` — uniform descriptor for file metadata including size,
  permissions, timestamps, file type, ownership, and inode number.
- `fs_path_info_to_stat()` — helper to convert `fs_path_info` to POSIX
  `struct stat` format for userspace consumption.

**VFS Integration** (`include/kernel/vfs.h:21`, `src/kernel/fs/vfs.c:203`):
- `vfs_path_info()` — query function to retrieve metadata for a given path.
  Resolves the path through the VFS namespace and delegates to the appropriate
  filesystem driver.
- `.stat` callback in `file_ops` — allows individual drivers to report metadata
  for open file descriptors. The VFS invokes this during `fstat()` syscalls.
- Metadata caching — when opening files, the VFS caches `fs_path_info` data for
  efficient repeated queries via `fstat()` without re-parsing directory entries.

**Syscall Interface** (`include/menios/syscall.h:40`,
`src/kernel/syscall/syscall.c:933`):
- `SYS_STAT` (89) — retrieve metadata by path, following symbolic links
- `SYS_LSTAT` (90) — retrieve metadata by path, without following symlinks
  (currently identical to `SYS_STAT` since symlinks are not yet implemented)
- `SYS_FSTAT` (91) — retrieve metadata for an open file descriptor

All three syscalls validate inputs, resolve paths or file descriptors through
the VFS, invoke the appropriate driver callbacks, convert results to
`struct stat` format, and copy the result to userspace memory.

**Libc Wrappers** (`src/libc/stat.c:20`, `src/libc/unistd.c:325`,
`user/libc/realpath.c:1`):
- `stat()`, `lstat()`, `fstat()` — delegate directly to the corresponding
  syscalls, handling error conversion and errno setting.
- `access()` — uses `stat()` to check real mode bits for file accessibility,
  replacing the previous stub that unconditionally failed.
- `realpath()` — canonicalizes paths and validates existence with `stat()`,
  ensuring POSIX-correct behavior.
- `pathconf()` — returns POSIX-compliant values for `_PC_PATH_MAX`, `_PC_NAME_MAX`,
  `_PC_LINK_MAX`, `_PC_CHOWN_RESTRICTED`, `_PC_NO_TRUNC` (issue #368 closed).

### Driver Support

**FAT32** (`src/kernel/fs/fat32.c`):
- Implements `.stat` callback (`fat32_stream_stat()`).
- Populates `fs_path_info` with cluster-derived metadata including timestamps,
  DOS attribute byte, and derived POSIX mode bits.
- Converts the FAT timestamps and attributes for both path-based queries and
  open-file handles so VFS caching stays coherent.
- **Remaining limitations** (tracked in issue #367 unless noted):
  - Timestamp granularity follows FAT32 rules (2s resolution for mtime, date-only for atime).
  - Long filename (LFN) metadata is not used to refine permissions or locales.
  - POSIX ownership remains synthetic (uid/gid are always zero).

**Pseudo-filesystems**:
- **tmpfs, procfs, devfs, pipes, console devices** — now expose fully populated
  `.stat` callbacks with synthetic metadata (type, permissions, timestamps,
  inode identifiers). Timestamps derive from boot-time monotonic clocks to
  provide stable, non-zero values even though the data is virtual.

### Use Cases Enabled

- **ls command** — Can display file sizes, permissions, and timestamps (once
  full metadata is implemented).
- **Build tools** — `make` and other build systems can use modification times
  for incremental builds.
- **File tests** — Shell scripts can use `test -f`, `test -d`, etc. to check
  file types.
- **find command** — Can filter by file type, size, or modification time.
- **realpath()** — Resolves canonical paths and verifies existence.
- **access()** — Checks file permissions correctly.

### Outstanding Work

- ~~**Issue #367** — Parse rich FAT32 metadata (timestamps, DOS attributes, LFN
  information).~~ ✅ Completed
- ~~**Issue #317** — Implement `utime()` syscall to modify file timestamps~~ ✅ Completed
- **Issue #368** — Complete `pathconf()` implementation for all POSIX queries.

## Limitations and Follow-up Work

- Write support remains limited to buffered, single-writer use cases; unlinking
  currently handles regular files and empty directories, but recursive pruning
  or concurrent writers still need design work.
- Only the primary GPT is consulted. Mirroring, MBR fallbacks, and partition
  attributes are not validated yet.
- The global block cache (Issue #63) keeps frequently accessed sectors resident,
  so repeated directory walks avoid redundant DMA transactions.
- There is no generic mount manager; callers track their own `fs_mount_t`
  handles. The upcoming VFS layer (Issue #65) should centralize mount tables
  and expose filesystem namespaces.

Despite these gaps, the kernel can now load configuration files directly from
its install media—an essential milestone on the road to user-space loaders and a
shell.

## ext2

`src/kernel/fs/ext2/ext2.c` adapts the kernel block API to the vendored lwext4 core, built with its ext2 feature set. The adapter serializes library calls because the library shares a mount registry across volumes. Disk access goes through the partition and its parent cache. The library validates the superblock and block-group geometry, manages allocation bitmaps, and follows direct and indirect block pointers.

Regular files support reads, writes, truncation and zero-filled gaps. The driver persists directory entries, symbolic and hard links, mode, owner, group and timestamps. `stat` reports the target inode and `lstat` reports the final link. The pathname walker resolves relative targets against the containing directory and returns `ELOOP` after 40 links. FAT32 continues to use synthetic ownership. Process credentials and multiuser permission enforcement are separate roadmap items.

The ext2 build disables journaling, extents and extended attributes. Journaled volumes are rejected during probing. Keep ext2 backups and use host e2fsprogs for offline checks following an unclean shutdown. Writable VFS streams currently retain a pathname. Applications that need to continue writing through a descriptor after its last name is removed require inode-backed open handles.

Run `make test-ext2` to exercise 16 read-only mount cycles and check that every kernel allocation and mount slot is released.
