#ifndef MENIOS_SYS_MOUNT_H
#define MENIOS_SYS_MOUNT_H

#define MS_RDONLY 1ul
#define MS_NOEXEC 8ul

int mount(const char* source, const char* target, const char* type, unsigned long flags, const void* data);
int umount(const char* target);
#endif
