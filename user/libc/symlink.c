#include <errno.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <unistd.h>

int symlink(const char* target, const char* path) {
  long rc = __menios_syscall2(SYS_SYMLINK,(long)target,(long)path);
  if(rc < 0) { errno = -rc; return -1; }
  return 0;
}

ssize_t readlink(const char* path, char* buffer, size_t size) {
  long rc = __menios_syscall3(SYS_READLINK,(long)path,(long)buffer,size);
  if(rc < 0) { errno = -rc; return -1; }
  return rc;
}

int link(const char* old_path, const char* new_path) {
  long rc = __menios_syscall2(SYS_LINK, (long)old_path, (long)new_path);
  if(rc < 0) { errno = -rc; return -1; }
  return 0;
}

int chown(const char* path, uid_t uid, gid_t gid) {
  long rc = __menios_syscall3(SYS_CHOWN, (long)path, uid, gid);
  if(rc < 0) { errno = -rc; return -1; }
  return 0;
}
