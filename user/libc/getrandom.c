#include <errno.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <sys/random.h>

ssize_t getrandom(void* buffer, size_t length, unsigned flags) {
  long rc = __menios_syscall3(SYS_GETRANDOM, (long)buffer, (long)length, flags);
  if(rc < 0) { errno = (int)-rc; return -1; }
  return rc;
}
