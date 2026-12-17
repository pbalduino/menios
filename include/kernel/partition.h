#ifndef MENIOS_KERNEL_PARTITION_H
#define MENIOS_KERNEL_PARTITION_H
#include <kernel/block_device.h>

enum partition_kind { PART_OTHER, PART_FAT, PART_EFI, PART_LINUX };
// Boot-time discovery. Registers slices only after the complete table is validated.
bool partition_scan(block_device_t* disk);
#endif
