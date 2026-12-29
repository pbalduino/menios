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
#define AF_UNIX 1
#define AF_LOCAL AF_UNIX
#define PF_UNIX AF_UNIX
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
#define SO_PASSCRED 16
#define SO_PEERCRED 17
#define SCM_RIGHTS 1
#define SCM_CREDENTIALS 2
#define MSG_CTRUNC 8
#define MSG_CMSG_CLOEXEC 0x40000000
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
struct ucred { pid_t pid; uid_t uid; gid_t gid; };
struct cmsghdr { size_t cmsg_len; int cmsg_level; int cmsg_type; };
#define CMSG_ALIGN(n) (((size_t)(n) + sizeof(size_t)-1) & ~(sizeof(size_t)-1))
#define CMSG_LEN(n) (CMSG_ALIGN(sizeof(struct cmsghdr)) + (n))
#define CMSG_SPACE(n) CMSG_ALIGN(CMSG_LEN(n))
#define CMSG_DATA(c) ((unsigned char*)(c) + CMSG_ALIGN(sizeof(struct cmsghdr)))
#define CMSG_FIRSTHDR(m) ((m)->msg_controllen < sizeof(struct cmsghdr) ? NULL : (struct cmsghdr*)(m)->msg_control)
static inline struct cmsghdr* CMSG_NXTHDR(const struct msghdr* m, const struct cmsghdr* c) {
  size_t offset = (uintptr_t)c - (uintptr_t)m->msg_control;
  if(offset > m->msg_controllen || c->cmsg_len < sizeof(*c) ||
     c->cmsg_len > SIZE_MAX - sizeof(size_t) || CMSG_ALIGN(c->cmsg_len) > m->msg_controllen - offset) { return NULL; }
  offset += CMSG_ALIGN(c->cmsg_len);
  if(m->msg_controllen - offset < sizeof(*c)) { return NULL; }
  return (struct cmsghdr*)((char*)m->msg_control + offset);
}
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
