#include <errno.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <sys/mount.h>

int mount(const char* source, const char* target, const char* type, unsigned long flags, const void* data) {
  long rc = __menios_syscall5(SYS_MOUNT, (long)source, (long)target, (long)type, flags, (long)data);
  if(rc < 0) { errno = -rc; return -1; }
  return 0;
}

int umount(const char* target) {
  long rc = __menios_syscall1(SYS_UMOUNT, (long)target);
  if(rc < 0) { errno = -rc; return -1; }
  return 0;
}
