#include <sys/epoll.h>
#include <poll.h>
#include <errno.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <sys/select.h>

static int wait_result(long rc) {
  if(rc < 0) { errno = -rc; return -1; }
  return (int)rc;
}
int poll(struct pollfd* fds, nfds_t count, int timeout) {
  return wait_result(__menios_syscall3(SYS_POLL,(long)fds,count,timeout));
}
int ppoll(struct pollfd* fds, nfds_t count, const struct timespec* timeout, const sigset_t* mask) {
  return wait_result(__menios_syscall4(SYS_PPOLL,(long)fds,count,(long)timeout,(long)mask));
}
int pselect(int n, fd_set* r, fd_set* w, fd_set* e, const struct timespec* t, const sigset_t* mask) {
  return wait_result(__menios_syscall6(SYS_PSELECT,n,(long)r,(long)w,(long)e,(long)t,(long)mask));
}
int select(int n, fd_set* r, fd_set* w, fd_set* e, struct timeval* t) {
  return wait_result(__menios_syscall5(SYS_SELECT,n,(long)r,(long)w,(long)e,(long)t));
}

int epoll_create1(int flags) {
  return wait_result(__menios_syscall1(SYS_EPOLL_CREATE1, flags));
}
int epoll_create(int size) {
  return size > 0 ? epoll_create1(0) : wait_result(-EINVAL);
}
int epoll_ctl(int epfd, int op, int fd, struct epoll_event* event) {
  return wait_result(__menios_syscall4(SYS_EPOLL_CTL, epfd, op, fd, (long)event));
}
int epoll_wait(int epfd, struct epoll_event* events, int maxevents, int timeout) {
  return wait_result(__menios_syscall4(SYS_EPOLL_WAIT, epfd, (long)events, maxevents, timeout));
}
