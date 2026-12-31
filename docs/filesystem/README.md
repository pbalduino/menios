# Filesystem operations and diagnostics

The default GPT disk uses partition 2 for the FAT32 EFI System Partition and partition 3 for the ext2 root. The kernel mounts the ESP read-only at `/boot` and the ext2 root read/write at `/`. The legacy FAT32 root is read-only. Use `/tmp` for temporary writes or mount a separate data partition for persistence. Replacing a boot file requires an offline update. Shut down the VM, back up the image, and rebuild from the updated kernel and Limine assets. [Disk layout](../architecture/filesystem.md) · [Mosh mount examples](../userspace/mosh.md#mounted-filesystems)

## Create, inspect and restore a disk

`make build DISK_SIZE_MIB=288` creates a fresh disk and ISO. To build a second disk from an existing Linux build directory, run the following commands from the repository root. Sizes are in MiB. The defaults are 256 for ext2 and 128 for the FAT-only layout. Allow enough space for the files staged in `build/bin/bin`. The builder installs those executables and the configured samples and boot files. [Builder](../../scripts/build_disk.py)

```sh
python3 scripts/build_disk.py legacy.hdd build/bin config/network.conf fat32 --size-mib 144
python3 scripts/fs_image.py inspect menios.hdd
python3 scripts/fs_image.py sector menios.hdd 1
python3 scripts/fs_image.py check menios.hdd
python3 scripts/fs_image.py backup menios.hdd menios.hdd.gz
python3 scripts/fs_image.py restore menios.hdd.gz restored.hdd
cmp menios.hdd restored.hdd
```

Stop the VM first so the image contains a single consistent point in time. Inspection checks the primary GPT checksums, bounds and partition overlaps. Sector offsets use 512-byte units. `check` extracts each filesystem to a temporary file and runs read-only e2fsprogs and FAT checks there. On Linux install `e2fsprogs` and `dosfstools`. On macOS the FAT check uses `fsck_msdos` and the ext2 check can use the build container. Backup and restore accept a new destination path. Restore verifies the gzip stream before publishing the disk.

To inspect files on the default ESP, use `mdir -i menios.hdd@@2M ::/`. For ext2, use the first LBA and sector count (last minus first plus one) reported by `inspect` to extract an offline partition with `dd`, then run `debugfs -R 'ls -l /home' root.ext2` or `dumpe2fs -h root.ext2`. Run repairs on an offline copy and keep the original archive until the repaired disk boots.

## Follow an operation through the kernel

| Layer | Interface and ownership |
| --- | --- |
| Guest libc | `open`, `read`, `write`, `stat` and `close` operate on paths or process descriptors. Check `fsync` before closing a file when durability matters. [System call ABI](../architecture/syscall_abi.md) |
| Mounts and VFS | Resolve paths by longest mount prefix. Open descriptions pin the mount. Filesystem callbacks implement lookup and mutations, file callbacks implement reads, writes, sync and close. [Filesystem architecture](../architecture/filesystem.md) · [Driver interface](../../include/kernel/fs/vfs/vfs.h) |
| Filesystem drivers | Ext2 holds inodes across unlink and uses lwext4. FAT32 translates directory entries and cluster chains. [Descriptor and streaming operations](../architecture/vfs_streaming.md) |
| Block layer | `bread` and `bget` grant exclusive access until `brelse`. A dirty buffer may need retry after a failed write. Partition flushes reach the physical device. [Block devices](../architecture/block_devices.md) · [Cache API](../../include/kernel/block_cache.h) |

## Diagnose a problem

| Symptom | What to check |
| --- | --- |
| Wrong root or missing program | In Mosh, run `cat /proc/mounts` and `ls /bin`. Check the GPT with `inspect`. An ISO boot still needs the matching HDD for userspace. |
| Unmount returns `EBUSY` | Leave the mounted directory, close descriptors and unmount child mounts first. |
| A write succeeds but persistence fails | Check the return from `fsync` on the file and, after a name change, its parent directory. Check `write_errors` in `/proc/blockcache`. Use the offline checker after an unclean shutdown. [Persistence contract](../architecture/filesystem.md#explicit-persistence) |
| Reads stay slow on a second pass | Compare the change in cache misses and evictions across the same workload. Check heap usage in `/proc/heapinfo` and the fixed cache footprint in `/proc/blockcache`. |

`cat /proc/blockcache` gives a locked snapshot for the whole kernel. Hits count acquisitions of an existing buffer by `bread` or `bget`. Misses count new reservations, including a subsequent failed read or a zero-filled `bget`. An eviction replaces a valid cached identity. Writebacks count successful backend writes and write errors count failed writebacks. Dirty buffers is the current count. Pool bytes includes all preallocated slots and their headers. These counters measure the kernel block cache. Ext2 also has a filesystem-level cache. A hit ratio for an interval is the change in hits divided by the change in hits plus misses, when the denominator is positive.

## Reproduce a benchmark

Build the VM test payload with `make vm-check-payload`. The runner copies the source image, seeds a 256 KiB binary file offline, then boots the copy and validates data while measuring. It measures the first and repeated sequential reads, a fixed permutation of 4 KiB reads, sequential writes through close, file creation and metadata lookups. Directory operations default to 256 files. Set `--bench-files` for scale runs, up to 100,000, and size the image, inode supply and timeout for the workload. Start with a small run on FAT32.

```sh
python3 scripts/qemu_vm_validation.py --image menios.hdd --fs-bench ext2.json
python3 scripts/qemu_vm_validation.py --image legacy.hdd --fs-bench fat32.json
python3 scripts/fs_benchmark_compare.py test/filesystem/ext2-baseline.json ext2.json
python3 scripts/fs_benchmark_compare.py test/filesystem/fat32-baseline.json fat32.json
```

Use the reference disk sizes above (288 and 144 MiB), two vCPUs and the default directory workload when comparing results. Each row records operations, guest monotonic time, cache traffic, total pool bytes and the change in system heap usage between snapshots. Heap figures include other kernel activity. The first read starts with a fresh guest after boot. On the legacy disk the runner mounts a disposable writable FAT32 partition at `/home`. It checks the boot partition digest after both benchmarks. The write measurement ends at close and excludes an explicit durability barrier. Use the restart test for that guarantee.

The checked-in reference measurements observed 756 block-cache misses on the repeated ext2 read and 99,596 on the separate FAT32 data volume, with zero block-cache hits on both runs. The current cache chooses an idle victim before allocating another slot. Timing varies with QEMU and the host. CI compares writebacks, misses and static pool size, allowing 25% growth plus 8 writes or 32 misses for background activity. The tool also reports elapsed time and throughput. Use `--max-time-ratio` with a baseline collected on the same stable runner to enforce a timing limit. [Ext2 reference](../../test/filesystem/ext2-baseline.json) · [FAT32 reference](../../test/filesystem/fat32-baseline.json)

## Regression coverage

`make test` covers the host VFS, FAT32, ext2 and block cache. The ext2 suite includes a sparse file with data beyond 4 GiB, disk and inode exhaustion, device errors and crash recovery. The QEMU storage runner synchronizes a file and directory, restarts the guest on the same volume and verifies the result with an offline filesystem check. The shell runner verifies directory listings and mount isolation. The Filesystems workflow builds both disk layouts, checks a restored backup byte for byte and publishes benchmark JSON and a rendered guide. [Regression commands](../architecture/filesystem.md#regression-checks) · [CI workflow](../../.github/workflows/filesystems.yml)

For USB disks, unmount before unplugging. After surprise removal of a writable ext2 volume, close its open files and leave its mount directory. The first `umount` reports the I/O error. Repeat it to release the disconnected volume. The guest USB regression covers clean and surprise removal on both controller types. [USB storage](../architecture/usb.md)
