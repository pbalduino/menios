# lwext4 in meniOS

This directory contains the filesystem core from [gkostka/lwext4 at b2d8fe0](https://github.com/gkostka/lwext4/tree/b2d8fe025940cf4091fc40334aedd64d56034cdc). The kernel builds the sources directly, so an ordinary build does not fetch upstream code.

The kernel Makefile selects the ext2 feature level, uses the meniOS allocator and open flags, and disables journaling, extents and extended attributes. The import omits the extent and extended-attribute implementations, upstream partitioning tools and mkfs. Local changes bound inode copies to the on-disk size, support metadata access by open inode, and return EOF when an open handle’s offset is past the current file size. The meniOS adapter serializes registration, unlink and final close. The `ext4_fremove_held` and `ext4_reap_unlinked` entry points support deferred deletion. A dirty writable mount calls `ext4_recover_unlinked` to reclaim allocated regular inodes marked deleted with zero links and refresh the free-space totals. Failed cleanup keeps the superblock dirty for recovery.

`ext4_volume_sync` drains dirty blocks, writes the mounted superblock and invokes the adapter’s device flush. Failed buffer writes remain queued for retry. Unmount flushes outstanding data before writing the clean marker and retains the mount if either barrier fails. Once the block layer confirms permanent media removal, the meniOS adapter can call `ext4_umount_removed` to discard the old cache and release the mount slot without issuing I/O.

The ext2 block mapper allocates sparse data and indirect paths on demand. It prepares missing indirect blocks before linking the branch and prunes allocated subtrees on shrink. File replacement pins both directory entries before changing their inode references and defers reclamation when an open description holds the displaced file.

The meniOS VFS and block-device adapter lives in `src/kernel/fs/ext2/ext2.c`. Image creation uses e2fsprogs on the build host. The upstream LICENSE and per-file license notices accompany the imported sources.
