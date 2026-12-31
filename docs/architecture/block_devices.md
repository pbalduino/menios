# Block Device Architecture

The kernel now exposes a lightweight block device abstraction that allows
storage drivers to register themselves and provide uniform read/write services
to higher layers.

## Core Concepts

- **`block_device_t`** encapsulates a logical device: name, block size, total
  block count, driver context, and a set of callbacks.
- **Operations** – Drivers implement the `block_device_ops_t` tables:
  - `read_blocks()` performs synchronous reads.
  - `write_blocks()` (optional) handles writes.
  - `flush()` (optional) persists outstanding buffered writes.
- **Registry** – The block layer maintains a global list of registered devices,
  guarded by a mutex. Drivers call `block_device_register()` when ready.
  `block_device_lookup()` returns an owned reference. Call `block_device_put()` when finished. The boot scanner uses `block_device_first/next` before USB hotplug processing begins.
- **Synchronous helpers** – Kernel clients can use
  `block_device_read()`/`block_device_write()` and `block_device_flush()` to
  issue simple operations without worrying about the driver details.
- **Block cache** – `block_cache.c` provides up to 512 buffers with blocks up to
  4 KiB. Each device/LBA has one reservation, including while its first read is
  pending. Competing readers and writers wait for that reservation.

## Buffer Ownership and Writeback

`bread()` and `bget()` grant exclusive ownership until `brelse()`. The owner may
read or change the bytes, mark them with `bdirty()`, or persist them immediately
with `bwrite()`. Normal block-device writes mark the cache dirty; FAT32 also uses
owner-held `bwrite()` for synchronous persistence.

Pressure and device flushes reserve each buffer throughout backend I/O. Device
flush and invalidation wait for active owners; callers must release their own
buffers before invoking these operations. An older flush therefore cannot
clear a later write's dirty state or complete against a reused cache slot.

A failed eviction retains the old key, data and dirty count and returns a failed
acquisition. Failed writeback during invalidation or shutdown also retains the
recoverable dirty copy while the disk remains attached. For a permanently removed USB disk, invalidation waits for busy buffers, records a writeback error for lost dirty data and releases the cache entries. A failed read removes its reservation and wakes waiters
so they can retry. `make test-block-cache` exercises these paths with controlled
concurrent I/O and injected backend errors.

A partition flush resolves to its physical disk. `block_cache_flush_device` reports whether every dirty buffer was written. After a successful drain, `block_device_flush` requires confirmation from the backend. AHCI selects the FLUSH CACHE command advertised by ATA IDENTIFY and waits for completion under the port lock. USB mass storage sends SCSI SYNCHRONIZE CACHE to the LUN. A missing flush operation, command error or timeout fails the barrier. A per-disk error counter records failed writeback, including eviction, so an ext2 descriptor can report a failure after the original write returned.

## Initialization Flow

1. `block_device_system_initialize()` runs early during boot (invoked from `_start`
   after the heap and file layer are available).
2. Storage drivers (e.g., the AHCI PCI controller) discover hardware, obtain
   memory-mapped register ranges, and allocate bookkeeping structures.
3. Once a driver is ready, it allocates a `block_device_t`, populates metadata
  and callbacks, and registers it with the block core.
4. The AHCI driver provisions one DMA command slot per active SATA port, keeps a
   pre-allocated bounce buffer for 512 KiB transfers, submits READ/WRITE DMA
   commands, and acknowledges completions through the shared IRQ path.
5. Higher-level subsystems—block cache, filesystem implementations, ramdisks—can
   discover available devices and issue read/write requests through the unified
   API.

## Next Steps

- SATA disks appear as `sataN` block devices. On the default QEMU disk, init
  mounts the Linux partition at `/` (ext2) and the EFI System Partition at
  `/boot` (FAT32). Check the active devices in `/proc/mounts`.
- Extend the API with asynchronous I/O and request queues once drivers require
  higher throughput.

## Partition discovery

During boot the kernel scans registered SATA disks for a signed MBR. A protective MBR selects GPT. The scanner verifies the header and entry-array CRCs and tries the backup header if the primary copy fails validation. It accepts up to 128 GPT entries or four primary MBR entries. Extended MBR chains remain unsupported. The USB worker also scans each newly attached LUN and removes its slices on disconnect. Filesystems hold a reference to their original media until unmount. [USB mass storage](usb.md)

Each occupied slot becomes a registered device. For example, `sata0p2` keeps the on-disk slot number even if slot 1 is empty. The slice records its type, starting LBA and block count. Reads and writes check the entire requested range and use the parent disk's cache. Overlapping or out-of-range partitions invalidate the table before any child is exposed. A Linux partition type identifies a candidate volume. The filesystem driver validates its contents at mount time.

The partition checks in `make test-block-cache` exercise sparse MBR numbering, translated and out-of-range I/O, overlapping entries, backup GPT recovery and invalid array checksums.

Boot discovery records the sector range of the selected FAT boot partition in its physical disk. The block layer rejects a whole write request if any sector overlaps that range, before modifying cached data. The protection remains active across unmounts. Other partitions retain their own mount policy.
