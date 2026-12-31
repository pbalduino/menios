# Filesystems and mounts

The default disk boots from a FAT32 EFI System Partition and runs userspace from an ext2 root. On the standard QEMU disk, the kernel mounts `/dev/sata0p3` at `/` and `/dev/sata0p2` at `/boot`. Partition 1 is reserved for BIOS boot. A FAT-only build mounts the read-only ESP at `/`. The kernel, Limine files and EFI loader stay on the ESP in both layouts.

Build the default layout with `make build`. Use `make build DISK_LAYOUT=fat32` for the legacy single-filesystem layout. Booting the ISO still needs the HDD for userspace. In Mosh, `cat /proc/mounts` shows which root init selected. [Default disk and mount diagram](../diagrams/storage_layout.png)

## Boot and mount lifetime

`src/kernel/user/init.c` discovers SATA partitions before launching userspace. It matches the Limine kernel file to the GPT partition UUID or MBR disk signature and partition number. For optical boot or missing identifiers it prefers the partitioned disk named `sata0` and its EFI partition. The selected boot volume is read-only at every mount point. Linux partition candidates supply the writable ext2 root. devfs, procfs and tmpfs appear at `/dev`, `/proc` and `/tmp`. The mount table reports the source, target, filesystem and flags in `/proc/mounts`.

The VFS selects the longest matching mount path at a component boundary. Lookups and open files take references under the mount-table lock. The root, a filesystem with active references or child mounts, and the filesystem containing a process's current directory return `EBUSY` on unmount. A read-only mount rejects mutations. A noexec mount rejects execution and executable mappings.

## ext2

`src/kernel/fs/ext2/ext2.c` adapts the kernel block API to the vendored lwext4 core, built with its ext2 feature set. The adapter serializes library calls because the library shares a mount registry across volumes. Disk access goes through the partition and its parent cache. The library validates the superblock and block-group geometry, manages allocation bitmaps, and follows direct and indirect block pointers.

Regular files support reads, writes and sparse allocation. A seek followed by a write allocates the touched data blocks and any indirect blocks needed to reach them. Holes read as zeros. Ext2 `stat.st_blocks` counts allocated 512-byte sectors, including indirect blocks.

`truncate(path, length)` and `ftruncate(fd, length)` resize regular files. Growing a file exposes zeros, shrinking releases discarded blocks, and open descriptions retain their offsets. The descriptor form requires write access and works on an open unlinked inode. `O_TRUNC` still truncates on open.

Within one ext2 mount, `rename` can replace a file while readers continue using the displaced inode. Two hard links to the same inode are a successful no-op. Directory replacement requires an empty destination directory. To publish a durable update, sync the temporary file, rename it over the destination and sync the parent directory. For a move between directories, sync both parents.

The driver persists directory entries, symbolic and hard links, mode, owner, group and timestamps. `stat` reports the target inode and `lstat` reports the final link. The pathname walker resolves relative targets against the containing directory and returns `ELOOP` after 40 links. FAT32 continues to use synthetic ownership. Process credentials and multiuser permission enforcement are separate roadmap items.

An open ext2 regular file holds a mount reference and an inode number. Each independent open has its own offset. Descriptors shared by `dup` or `fork` share the same offset. Reads, writes, positional reads and descriptor metadata operations use that inode throughout the file description’s lifetime. Removing the final name sets the link count to zero. Existing descriptions still access the data, and creating a new file at that name allocates a separate inode. The last description’s close callback releases the unlinked inode and its blocks.

The ext2 build disables journaling, extents and extended attributes. Journaled volumes are rejected during probing. A writable mount after an unclean shutdown scans the allocated inode bitmap for regular files with zero links and the driver’s deletion-time marker. It reclaims these files and rebuilds the superblock free-space totals from the block-group descriptors. Read-only mounts perform no recovery writes. This scan adds work to unclean writable mounts in proportion to the volume’s inode count. Use host e2fsprogs for broader consistency checks, especially when power fails during a metadata update.

### Support status and remaining validation

The read/write driver and its use as the default root are delivered. The default GPT image uses 4 KiB filesystem blocks and 256-byte inodes. The host and secondary-disk tests use 1 KiB blocks and 128-byte inodes. The host sparse-file test reaches triple-indirect addressing just beyond 4 GiB on a small image. [Driver milestone #227](https://github.com/pbalduino/menios/issues/227)

To qualify the driver for a broader set of ext2 disks, the remaining work is:

- **Format compatibility.** Exercise 2 KiB blocks and additional inode-size combinations. Test read-only and read/write mount outcomes for supported feature combinations, unknown incompatible flags and journaled volumes. Verify guest-written images with host e2fsprogs.
- **Scale and performance.** The sparse-file regression crosses 4 GiB. Qualify dense files near the size limit and directories with 100,000 entries. The QEMU benchmarks compare ext2 and FAT32 throughput and metadata lookups. Isolate cached lookup and block allocation latency for the original targets. The original targets were under 1 ms per cached lookup and under 100 µs per allocation. The guest `ls` has a 4 KiB listing buffer, so use the directory API for the scale test. [Original targets](https://github.com/pbalduino/menios/issues/227) · [Filesystem tools and benchmark guide](../filesystem/README.md)
- **Physical storage.** When a supported AHCI machine is available, repeat the file-and-directory `fsync`, reboot and offline consistency checks on a disposable disk. QEMU and host fault injection cover completed virtual-device writes. [Hardware validation roadmap](../road/road_to_real_hardware.md)

Image creation, inspection and general offline repair currently use e2fsprogs on the host. The guest can mount and unmount volumes. Its VFS has no `statvfs` interface for reporting free blocks and inodes to applications. Persistent device-node creation on ext2, extended attributes and ACLs would extend the current feature set. Ext2 already stores UID, GID and mode bits. Enforcing access by process credentials belongs to the multiuser milestone. [Multiuser roadmap](../road/road_to_multiuser.md)

### Explicit persistence

Call `fsync(fd)` on an open ext2 file to wait for completed writes and inode updates to reach the backing device. This works after unlink while a descriptor still holds the inode. After creating, renaming or removing a name, open its parent with `O_RDONLY | O_DIRECTORY` and sync that descriptor to persist the directory entry. A read-only mount needs no new writes. An open directory pins its inode and attempts to remove that directory return `EBUSY`.

The implementation drains the volume's lwext4 cache, writes the superblock, drains the parent disk's block cache and waits for the device flush. Files sharing the disk may therefore incur each other's latency and see each other's writeback errors. A failed write keeps dirty buffers available for retry. A failed hardware flush requires another successful barrier.

Each independent open records the disk's error counter. Its next `fsync` or explicit `close` reports `EIO` for failures since its previous observation. Descriptors shared by `dup` or `fork` share that observation. An open after a failure starts at the current counter. `close` releases the descriptor even on error and issues no durability barrier. Use `fsync` while the descriptor is still available for retry. An ext2 `umount` reports unobserved errors for the mount and flushes data before marking the superblock clean. While the medium is present, a failed barrier leaves the volume mounted so the caller can retry the writeback. If a mount request fails before the VFS can publish it and rollback also encounters a write error, the driver retains its dirty cache and retries teardown on the next mount request for that device.

### Unmount after USB removal

Once the VFS busy checks pass, ext2 uses the original disk identity to choose the teardown path. If a writable medium has disappeared, the first unmount reports `EIO`. Retrying releases its mount and discards the old cache without writing a clean superblock. A read-only mount can release the disconnected medium on the first attempt. Reconnecting a disk to the same port creates a new block-device identity. [USB storage](usb.md)

![How ext2 handles unmount on present and disconnected media](../diagrams/ext2_unmount.png)

## FAT32 driver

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
  aliases when LFN metadata is missing, malformed or too large for the VFS.
  FAT names are limited to 255 UTF-16 units and the VFS entry buffer to
  255 UTF-8 bytes. The reader verifies LFN sequence numbers, checksum,
  padding and surrogate pairs across entry and cluster boundaries. On disk,
  UTF-16 preserves the supplied spelling. Lookups use canonical equivalence
  and Unicode case folding. Short aliases use OEM code page 437.

The VFS validates UTF-8 before resolving a path. On ext2, the original
bytes determine the directory entry, so composed and decomposed spellings
can name different files.

## File Metadata (stat family)

The filesystem layer now exposes file metadata through a unified infrastructure
spanning the kernel, VFS, and individual filesystem drivers. This enables
userspace programs to query file properties via the POSIX stat() family.

### Architecture

**Kernel Infrastructure** (`include/kernel/fs/core.h`, `src/kernel/fs/fat32/fat32.c`):
- `struct fs_path_info` — uniform descriptor for file metadata including size,
  permissions, timestamps, file type, ownership, and inode number.
- `fs_path_info_to_stat()` — helper to convert `fs_path_info` to POSIX
  `struct stat` format for userspace consumption.

**VFS Integration** (`include/kernel/fs/vfs/vfs.h`, `src/kernel/fs/vfs/vfs.c`):
- `vfs_path_info()` — query function to retrieve metadata for a given path.
  Resolves the path through the VFS namespace and delegates to the appropriate
  filesystem driver.
- `.stat` callback in `file_ops` — allows individual drivers to report metadata
  for open file descriptors. The VFS invokes this during `fstat()` syscalls.
- An ext2 descriptor queries its held inode, so `fstat()` observes link-count and size changes made through other descriptors.

**Syscall Interface** (`include/menios/syscall.h`, `src/kernel/syscall/syscall.c`):
- `SYS_STAT` (99) — retrieve metadata by path, following symbolic links
- `SYS_LSTAT` (101) — retrieve metadata for the final directory entry, including a symbolic link
- `SYS_FSTAT` (100) — retrieve metadata for an open file descriptor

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

**ext2** reads mode, ownership, link count, timestamps, logical size and allocated sectors from the inode for both path and descriptor queries.

**FAT32** (`src/kernel/fs/fat32/fat32.c`):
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

- **ls and stat** — `ls` uses the file type to distinguish a file operand from a directory listing. `stat` prints detailed metadata.
- **Build tools** — `make` and other build systems can use modification times
  for incremental builds.
- **File tests** — Shell scripts can use `test -f`, `test -d`, etc. to check
  file types.
- **find command** — Can filter by file type, size, or modification time.
- **realpath()** — Resolves canonical paths and verifies existence.
- **access()** — Checks file permissions correctly.

## Regression checks

See the [operations guide](../filesystem/README.md) for image inspection, backup, restore, cache counters and performance baselines.

- `make test-block-cache` exercises partition-table validation and bounded I/O.
- `make test-ext2` mounts and reads an e2fsprogs volume 16 times. Each unmount must release every tracked allocation, and the read-only mount must issue zero device writes. Writable tests inject device write and flush failures, check error delivery and retry, and ensure a failed unmount preserves the volume. They also cover independent opens, name reuse, offsets, descriptor metadata and final reclamation. A separate host process exits with two unlinked files open. The next writable mount must preserve a replacement file, recover the original free block and inode counts, and pass offline `e2fsck -fn`.
- The ext2 host suite also exhausts data blocks and inodes, checks sparse allocation across indirect levels, and verifies allocation rollback on ENOSPC. For create, rename and truncate it stops a fresh process after the first, middle and last backing write. It checks the image offline, repairs when needed, and verifies previously synchronized unrelated data. A separate completed-sync run verifies the intended result before repair. These cut points model whole completed device writes.
- `python3 scripts/qemu_vm_validation.py` checks VFS mounts and tmpfs links. On the ext2 image it also checks boot files, symbolic links and the installed executables.
- `python3 scripts/qemu_vm_validation.py --storage` attaches a second disk with an MBR and a 1 KiB-block ext2 filesystem. It syncs a file and its directory, kills QEMU with both descriptors open, then boots a new VM and reads the saved contents from the same volume. It also exercises unlinked descriptors across `dup` and `fork`, name reuse, double-indirect I/O, links, metadata and three read-only remounts, then runs offline `e2fsck -fn` on the guest-written partition.

The ext2 image sets `/root` and the underlying `/boot` mount directory to mode 0700. Root-only access to home and boot contents is a multiuser VFS requirement, including FAT mounts. [Multiuser policy and acceptance tests](../road/road_to_multiuser.md#root-home-and-boot-file-visibility)

## Userland installation paths

Use `/bin` for essential commands, `/sbin` for mount and shutdown tools, and `/usr/bin` for utilities such as grep, xargs and mem. The image retains their original `/bin` paths for existing scripts. Site-installed programs belong in `/usr/local/bin` or `/usr/local/sbin`. System configuration lives in `/etc`, architecture-independent data in `/usr/share`, runtime state in `/run`, and persistent logs and temporary data in `/var/log` and `/var/tmp`. `/tmp` is a fresh tmpfs at boot. PID 1 is embedded in the kernel.
