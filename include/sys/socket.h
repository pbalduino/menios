#ifndef MENIOS_INCLUDE_SYS_SOCKET_H
#define MENIOS_INCLUDE_SYS_SOCKET_H
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/fcntl.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t socklen_t;
typedef uint16_t sa_family_t;
struct sockaddr { sa_family_t sa_family; char sa_data[14]; };
#define AF_UNSPEC 0
#define PF_INET AF_INET
#define AF_INET 2
#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_NONBLOCK O_NONBLOCK
#define SOCK_CLOEXEC O_CLOEXEC
#define SOL_SOCKET 1
#define SO_KEEPALIVE 9 /* Reserved option. The TCP backend returns ENOPROTOOPT. */
#define SO_BROADCAST 6
#define SO_BINDTOIFINDEX 62
#define SO_ACCEPTCONN 30
#define SO_TYPE 3
#define SO_ERROR 4
#define SO_RCVTIMEO 20
#define SO_SNDTIMEO 21
#define MSG_NOSIGNAL 0x4000
#define MSG_TRUNC 0x20
#define MSG_PEEK 2
#define MSG_DONTWAIT 0x40
#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2
struct msghdr {
  void* msg_name;
  socklen_t msg_namelen;
  struct iovec* msg_iov;
  size_t msg_iovlen;
  void* msg_control;
  size_t msg_controllen;
  int msg_flags;
};
ssize_t sendmsg(int fd, const struct msghdr* message, int flags);
ssize_t recvmsg(int fd, struct msghdr* message, int flags);
int socket(int domain, int type, int protocol);
int bind(int fd, const struct sockaddr* address, socklen_t length);
int connect(int fd, const struct sockaddr* address, socklen_t length);
int listen(int fd, int backlog);
int accept(int fd, struct sockaddr* address, socklen_t* length);
int shutdown(int fd, int how);
int getsockname(int fd, struct sockaddr* address, socklen_t* length);
int getpeername(int fd, struct sockaddr* address, socklen_t* length);
int getsockopt(int fd, int level, int option, void* value, socklen_t* length);
int setsockopt(int fd, int level, int option, const void* value, socklen_t length);
ssize_t sendto(int fd, const void* data, size_t length, int flags,
               const struct sockaddr* address, socklen_t address_length);
ssize_t recvfrom(int fd, void* data, size_t length, int flags,
                 struct sockaddr* address, socklen_t* address_length);
ssize_t send(int fd, const void* data, size_t length, int flags);
ssize_t recv(int fd, void* data, size_t length, int flags);
#ifdef __cplusplus
}
#endif
#endif
