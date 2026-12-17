#ifndef MENIOS_INCLUDE_KERNEL_FS_TMPFS_H
#define MENIOS_INCLUDE_KERNEL_FS_TMPFS_H

#ifdef __cplusplus
extern "C" {
#endif /* MENIOS_INCLUDE_KERNEL_FS_TMPFS_H */

#include <stdbool.h>

bool tmpfs_mount(void);
int tmpfs_mount_at(const char* path, unsigned long flags);

#ifdef __cplusplus
}
#endif

#endif
