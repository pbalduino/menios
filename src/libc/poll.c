#include <poll.h>
#include <errno.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
int poll(struct pollfd* fds, nfds_t nfds, int timeout) {
  long rc = __menios_syscall3(SYS_POLL, (long)fds, nfds, timeout);
  if(rc < 0) { errno = -rc; return -1; }
  return (int)rc;
}
