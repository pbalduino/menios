# meniOS Kernel Filesystems

The filesystem stack is split by responsibility:

- `core/` – shared helpers (e.g., pipes) and VFS wiring.
- `vfs/` – the virtual filesystem layer and adapters into mounted filesystems.
- `devfs/` – device filesystem nodes (`/dev/*`).
- `procfs/` – process information under `/proc`.
- `tmpfs/` – in-memory temporary filesystem implementation.
- `ext2/` – adapter for the writable root on the default image, backed by the ext2 configuration of `vendor/lwext4/`.
- `fat32/` – the EFI System Partition mounted at `/boot`, and root support for FAT-only images.

See [filesystems and mounts](../../../docs/architecture/filesystem.md) for the disk layout and validation targets.

Headers follow the same layout under `include/kernel/fs/`, so new code should
add interfaces alongside the implementation directory.
