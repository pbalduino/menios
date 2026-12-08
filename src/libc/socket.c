#include <sys/socket.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <errno.h>

static long result(long rc) {
  if(rc < 0) { errno = -rc; return -1; }
  return rc;
}
int socket(int family, int type, int protocol) {
  return result(__menios_syscall3(SYS_SOCKET, family, type, protocol));
}
int bind(int fd, const struct sockaddr* address, socklen_t length) {
  return result(__menios_syscall3(SYS_BIND, fd, (long)address, length));
}
int connect(int fd, const struct sockaddr* address, socklen_t length) {
  return result(__menios_syscall3(SYS_CONNECT, fd, (long)address, length));
}
int listen(int fd, int backlog) { return result(__menios_syscall2(SYS_LISTEN, fd, backlog)); }
int accept(int fd, struct sockaddr* address, socklen_t* length) {
  return result(__menios_syscall3(SYS_ACCEPT, fd, (long)address, (long)length));
}
int shutdown(int fd, int how) { return result(__menios_syscall2(SYS_SOCKET_SHUTDOWN, fd, how)); }
int getsockname(int fd, struct sockaddr* address, socklen_t* length) {
  return result(__menios_syscall3(SYS_GETSOCKNAME, fd, (long)address, (long)length));
}
int getpeername(int fd, struct sockaddr* address, socklen_t* length) {
  return result(__menios_syscall3(SYS_GETPEERNAME, fd, (long)address, (long)length));
}
int getsockopt(int fd, int level, int option, void* value, socklen_t* length) {
  return result(__menios_syscall5(SYS_GETSOCKOPT, fd, level, option, (long)value, (long)length));
}
int setsockopt(int fd, int level, int option, const void* value, socklen_t length) {
  return result(__menios_syscall5(SYS_SETSOCKOPT, fd, level, option, (long)value, length));
}
ssize_t sendto(int fd, const void* data, size_t length, int flags,
               const struct sockaddr* address, socklen_t address_length) {
  return result(__menios_syscall6(SYS_SENDTO, fd, (long)data, length, flags, (long)address, address_length));
}
ssize_t recvfrom(int fd, void* data, size_t length, int flags,
                 struct sockaddr* address, socklen_t* address_length) {
  return result(__menios_syscall6(SYS_RECVFROM, fd, (long)data, length, flags, (long)address, (long)address_length));
}
ssize_t send(int fd, const void* data, size_t length, int flags) { return sendto(fd,data,length,flags,NULL,0); }
ssize_t recv(int fd, void* data, size_t length, int flags) { return recvfrom(fd,data,length,flags,NULL,NULL); }

ssize_t sendmsg(int fd, const struct msghdr* message, int flags) {
  return result(__menios_syscall3(SYS_SENDMSG, fd, (long)message, flags));
}
ssize_t recvmsg(int fd, struct msghdr* message, int flags) {
  return result(__menios_syscall3(SYS_RECVMSG, fd, (long)message, flags));
}
