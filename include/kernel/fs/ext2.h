#ifndef MENIOS_KERNEL_FS_EXT2_H
#define MENIOS_KERNEL_FS_EXT2_H
#include <kernel/block_device.h>
int ext2_mount_at(block_device_t* device, const char* path, unsigned long flags);
#endif
