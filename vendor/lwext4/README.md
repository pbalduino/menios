# lwext4 in meniOS

This directory contains the filesystem core from [gkostka/lwext4 at b2d8fe0](https://github.com/gkostka/lwext4/tree/b2d8fe025940cf4091fc40334aedd64d56034cdc). The kernel builds the sources directly, so an ordinary build does not fetch upstream code.

The kernel Makefile selects the ext2 feature level, uses the meniOS allocator and open flags, and disables journaling, extents and extended attributes. The import omits the extent and extended-attribute implementations, upstream partitioning tools and mkfs. The local change in `ext4_raw_inode_fill` bounds the copy to the on-disk inode size for volumes with 128-byte inodes.

The meniOS VFS and block-device adapter lives in `src/kernel/fs/ext2/ext2.c`. Image creation uses e2fsprogs on the build host. The upstream LICENSE and per-file license notices accompany the imported sources.
