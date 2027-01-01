/* Adversarial user-pointer regression suite for syscall arguments (#507).
 *
 * Each table row names one pointer argument of one syscall, its transfer
 * direction and the number of bytes the kernel transfers through it. Every row
 * runs against the same address classes, so a new syscall adds a row and, when
 * it consumes queued state, prepare/after hooks. The oracle is shared:
 *
 *   invalid address   -> -EFAULT (-EINVAL for a misaligned futex word)
 *   NULL              -> -EFAULT unless the row documents another contract
 *   read-only memory  -> the row's valid result for input, -EFAULT for output
 *   untouched mapping -> the row's valid result (the kernel populates it)
 *   NUL in final byte -> the row's valid result (strings only)
 *
 * A row's valid result is one exact return value (a byte count, a pid or 0),
 * or one specific errno when the valid arguments name something that does not
 * exist (MISSING_PATH, for example). Rows that produce data also check it.
 *
 * A failed output transfer must not modify the readable prefix of a buffer
 * that continues into an inaccessible page: user copies validate the whole
 * span before writing. Rows that validate only the bytes they produce
 * (readlink, getcwd, the directory listing and pipe reads) may succeed when the result
 * fits in the readable prefix, and must then leave the rest untouched. Hooks
 * check that failed transfers consume no queued data, move no file offset and
 * install no descriptor.
 */
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <menios/futex.h>
#include <menios/syscall.h>
#include <menios/syscall_user.h>
#include <netinet/in.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/select.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <kernel/vm_layout.h>
#include "guest_free_pages.h"

#ifndef IPC_STAT
#define IPC_STAT 2
#endif

#define PAGE 4096u
#define STRING_LEN 24u
#define MISSING_PATH "/tmp/uaccess-absent/x"
#define FILE_PATH "/tmp/uaccess-file"
#define LINK_PATH "/tmp/uaccess-link"
#define LINK_TARGET "/tmp"
#define LIST_PATH "/dev"
#define LIST_CAPACITY 512u
#define KERNEL_ADDRESS UINT64_C(0xffffffff80000000)
#define NONCANONICAL_ADDRESS UINT64_C(0x8000000000000000)
#define FILL 0xa5

enum direction { IN, OUT, INOUT, STRING };
enum address_class {
  CLASS_NULL, CLASS_UNMAPPED, CLASS_GUARD, CLASS_PROT_NONE, CLASS_READONLY, CLASS_PREFIX, CLASS_KERNEL,
  CLASS_NONCANONICAL, CLASS_LIMIT, CLASS_WRAP, CLASS_LAZY, CLASS_FINAL_NUL, CLASS_COUNT
};
static const char* const class_names[CLASS_COUNT] = {
  "null", "unmapped", "guard", "prot-none", "readonly", "valid-prefix", "kernel", "noncanonical",
  "user-limit", "wrap", "lazy", "final-nul"
};

/* NULL contracts other than -EFAULT. */
#define NULL_EFAULT 0
#define NULL_VALID 1  /* optional argument: NULL gives the row's valid result */
#define NULL_SKIP 2   /* NULL changes the operation (for example, an infinite wait) */
#define NULL_RESULT 3 /* NULL returns .null_rc */
#define NULL_ERRNO(e) .null_contract = NULL_RESULT, .null_rc = -(e)

/* Valid results known only once the fixture exists. */
#define SUCCESS_LISTING (LONG_MIN + 1) /* the length of the reference listing */
#define SUCCESS_RANDOM (LONG_MIN + 2)  /* 16 bytes with entropy, otherwise -EAGAIN */
#define SUCCESS_ZOMBIE (LONG_MIN + 3)  /* the pid of the prepared child */

struct row {
  const char* name;
  enum direction direction;
  size_t size;
  long (*call)(void* p);
  int null_contract;
  long null_rc;
  int valid_errno;              /* nonzero: valid arguments return this errno */
  long success;                 /* otherwise the exact return value */
  int futex_word;               /* a misaligned address returns -EINVAL */
  int (*prepare)(void);
  int (*after)(long rc);
  int (*content)(const unsigned char* p, long rc); /* checks data a successful call wrote */
  size_t (*produced)(long rc);  /* bytes written by a successful call, if fewer than size */
  int empty_errno;              /* strings: result for an empty string if not valid_errno */
  int pieces;                   /* a fault may follow a partial result in the prefix */
};

static struct {
  unsigned char* prefix;   /* writable page followed by a PROT_NONE page */
  unsigned char* none;
  unsigned char* guard;    /* the lower guard page of the fixture mapping */
  unsigned char* readonly; /* zeros, then MISSING_PATH at offset 2048 */
  int file, pipe_r, pipe_w, ep, usrc, udst, ubind, inet, inet_bind, shm;
  struct sockaddr_in inet_address;
  long listing;
  char reference[LIST_CAPACITY]; /* the listing of LIST_PATH */
  int file_created, link_created;
  int entropy;                   /* nonblocking getrandom succeeds */
  char cwd[128];
  sigset_t mask; /* process state the table must leave unchanged */
  void (*handler)(int);
} F = {.file = -1, .pipe_r = -1, .pipe_w = -1, .ep = -1, .usrc = -1, .udst = -1, .ubind = -1,
       .inet = -1, .inet_bind = -1, .shm = -1};

static long sys3(long n, long a, long b, long c) { return __menios_syscall3(n, a, b, c); }

/* ---- Hooks and invariants ------------------------------------------------ */

static int readable_within(int fd, int ms) {
  struct pollfd p = {.fd = fd, .events = POLLIN};
  return poll(&p, 1, ms) == 1 && (p.revents & POLLIN);
}
static int readable(int fd) { return readable_within(fd, 0); }
static int drain(int fd) {
  char buffer[256];
  while(readable(fd)) {
    if(read(fd, buffer, sizeof(buffer)) < 0) { return 0; }
  }
  return 1;
}
static int rewind_file(void) { return lseek(F.file, 0, SEEK_SET) == 0; }
static int offset_kept(long rc) { return rc >= 0 || lseek(F.file, 0, SEEK_CUR) == 0; }
static int nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL);
  return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}
static int queue_pipe_byte(void) { return drain(F.pipe_r) && write(F.pipe_w, "q", 1) == 1 && readable(F.pipe_r); }
static int pipe_byte_kept(long rc) {
  if(rc >= 0) { return rc == 1 && !readable(F.pipe_r); }
  char c = 0;
  return readable(F.pipe_r) && read(F.pipe_r, &c, 1) == 1 && c == 'q';
}
static int empty_unix_queue(void) { return drain(F.udst) && !readable(F.udst); }
/* Data inputs are zero-filled. A send with an omitted name uses "x". */
static int sent_data(int fd, long rc) {
  static const char zeros[16] = {0};
  char buffer[32];
  if(rc != 0 && rc != 1 && rc != 16) { return 0; }
  return recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT) == rc &&
         !memcmp(buffer, rc == 1 ? "x" : zeros, (size_t)rc);
}
static int nothing_sent_unix(long rc) {
  if(rc >= 0) { return readable(F.udst) && sent_data(F.udst, rc) && !readable(F.udst); }
  return !readable(F.udst);
}
static int queue_unix_datagram(void) {
  return empty_unix_queue() && send(F.usrc, "hello", 5, 0) == 5 && readable(F.udst);
}
static int unix_datagram_kept(long rc) {
  if(rc >= 0) { return !readable(F.udst); }
  char buffer[8];
  return recv(F.udst, buffer, sizeof(buffer), MSG_DONTWAIT) == 5 && !memcmp(buffer, "hello", 5);
}
/* UDP loopback delivery goes through the network stack, so allow it time. */
static int empty_inet_queue(void) {
  while(readable_within(F.inet, 20)) {
    char buffer[64];
    if(recv(F.inet, buffer, sizeof(buffer), MSG_DONTWAIT) < 0) { return 0; }
  }
  return 1;
}
static int nothing_sent_inet(long rc) {
  if(rc >= 0) {
    return readable_within(F.inet, 500) && sent_data(F.inet, rc) && !readable_within(F.inet, 20);
  }
  return !readable_within(F.inet, 20);
}
static int queue_inet_datagram(void) {
  return empty_inet_queue() && send(F.inet, "hello", 5, 0) == 5 && readable_within(F.inet, 500);
}
static int inet_datagram_kept(long rc) {
  if(rc >= 0) { return !readable_within(F.inet, 20); }
  char buffer[8];
  return recv(F.inet, buffer, sizeof(buffer), MSG_DONTWAIT) == 5 && !memcmp(buffer, "hello", 5);
}
static int open_descriptors(void) {
  int count = 0;
  for(int fd = 0; fd < 256; ++fd) { count += fcntl(fd, F_GETFD) >= 0; }
  return count;
}
static int descriptors_before;
static int count_descriptors(void) { descriptors_before = open_descriptors(); return descriptors_before > 0; }
static int descriptors_kept(long rc) {
  (void)rc;
  return open_descriptors() == descriptors_before;
}
static int ready_epoll(void) {
  struct epoll_event e = {.events = EPOLLOUT};
  return epoll_ctl(F.ep, EPOLL_CTL_MOD, F.pipe_w, &e) == 0;
}
static pid_t zombie;
static int make_zombie(void) {
  fflush(stdout);
  zombie = fork();
  if(!zombie) { _exit(7); }
  return zombie > 0;
}
/* As on Linux, the status word is copied after the exit is collected, so a
 * failed copy still reaps the child. Either way no zombie remains. */
static int zombie_reaped(long rc) {
  (void)rc;
  return waitpid(zombie, NULL, WNOHANG) == -1 && errno == ECHILD;
}
static size_t produced_bytes(long rc) { return (size_t)rc; }
static size_t produced_cwd(long rc) { (void)rc; return strlen(F.cwd) + 1; }
static size_t produced_listing(long rc) { return (size_t)rc + ((size_t)rc < LIST_CAPACITY); }

/* Data written by successful calls. */
#define FILE_TEXT "uaccess fixture, not an executable image\n"
static int file_head(const unsigned char* p, long rc) { (void)rc; return !memcmp(p, FILE_TEXT, 16); }
/* write-data rows overwrite the head of the file; restore it before reading. */
static int restore_file(void) {
  return lseek(F.file, 0, SEEK_SET) == 0 && write(F.file, FILE_TEXT, 16) == 16 && rewind_file();
}
static int written_data(long rc) {
  if(rc < 0) { return offset_kept(rc); }
  static const char zeros[16] = {0};
  char buffer[16];
  return rc == 16 && lseek(F.file, 0, SEEK_CUR) == 16 && rewind_file() &&
         read(F.file, buffer, sizeof(buffer)) == 16 && !memcmp(buffer, zeros, 16);
}
static int shm_stat(const unsigned char* p, long rc) {
  struct shmid_ds info;
  (void)rc;
  memcpy(&info, p, sizeof(info));
  return info.shm_segsz == PAGE && info.shm_nattch == 0 && (info.shm_perm.mode & 0777) == 0600;
}
static int name_length(const unsigned char* p, long rc) {
  socklen_t length;
  (void)rc;
  memcpy(&length, p, sizeof(length));
  return length == offsetof(struct sockaddr_un, sun_path) + 6;
}
static int empty_option_length(const unsigned char* p, long rc) {
  socklen_t length;
  (void)rc;
  memcpy(&length, p, sizeof(length));
  return length == 0; /* Zero capacity on the untouched page. */
}
static int pipe_byte(const unsigned char* p, long rc) { (void)rc; return p[0] == 'q'; }
static int hello(const unsigned char* p, long rc) { (void)rc; return !memcmp(p, "hello", 5); }
static int link_target(const unsigned char* p, long rc) { (void)rc; return !memcmp(p, LINK_TARGET, 4); }
static int cwd_text(const unsigned char* p, long rc) { (void)rc; return !memcmp(p, F.cwd, strlen(F.cwd) + 1); }
static int listing_text(const unsigned char* p, long rc) {
  return !memcmp(p, F.reference, produced_listing(rc));
}
static int file_stat(const unsigned char* p, long rc) {
  struct stat s;
  memcpy(&s, p, sizeof(s));
  (void)rc;
  return S_ISREG(s.st_mode) && s.st_size == (off_t)strlen(FILE_TEXT);
}
static int directory_stat(const unsigned char* p, long rc) {
  struct stat s;
  memcpy(&s, p, sizeof(s));
  (void)rc;
  return S_ISDIR(s.st_mode);
}
static int timespec_value(const unsigned char* p, long rc) {
  struct timespec t;
  memcpy(&t, p, sizeof(t));
  (void)rc;
  return t.tv_nsec >= 0 && t.tv_nsec < 1000000000L && (t.tv_sec || t.tv_nsec);
}
static int unix_name(const unsigned char* p, long rc) {
  sa_family_t family;
  memcpy(&family, p, sizeof(family));
  (void)rc;
  return family == AF_UNIX;
}
static int inet_name(const unsigned char* p, long rc) {
  struct sockaddr_in a;
  memcpy(&a, p, sizeof(a));
  (void)rc;
  return a.sin_family == AF_INET && a.sin_port == F.inet_address.sin_port &&
         a.sin_addr.s_addr == htonl(INADDR_LOOPBACK);
}
static int descriptor_pair(const unsigned char* p, long rc) {
  int fds[2];
  memcpy(fds, p, sizeof(fds));
  (void)rc;
  if(fds[0] < 0 || fds[1] < 0 || fds[0] == fds[1]) { return 0; }
  int ok = open_descriptors() == descriptors_before + 2;
  ok &= close(fds[0]) == 0;
  ok &= close(fds[1]) == 0;
  return ok;
}
static int exit_status(const unsigned char* p, long rc) {
  int status;
  memcpy(&status, p, sizeof(status));
  (void)rc;
  return WIFEXITED(status) && WEXITSTATUS(status) == 7;
}
static int dgram_type(const unsigned char* p, long rc) {
  int type;
  memcpy(&type, p, sizeof(type));
  (void)rc;
  return type == SOCK_DGRAM;
}

/* ---- Calls --------------------------------------------------------------- */

static long c_write(void* p) { return sys3(SYS_WRITE, F.file, (long)p, 16); }
static long c_read(void* p) { return sys3(SYS_READ, F.file, (long)p, 16); }
static long c_read_pipe(void* p) { return sys3(SYS_READ, F.pipe_r, (long)p, 16); }
static long c_sendto(void* p) {
  return __menios_syscall6(SYS_SENDTO, F.usrc, (long)p, 16, MSG_DONTWAIT, 0, 0);
}
static long c_sendmsg_header(void* p) { return sys3(SYS_SENDMSG, F.usrc, (long)p, MSG_DONTWAIT); }
static long c_sendmsg_iov(void* p) {
  struct msghdr m = {.msg_iov = p, .msg_iovlen = 1};
  return sys3(SYS_SENDMSG, F.usrc, (long)&m, MSG_DONTWAIT);
}
static long c_sendmsg_base(void* p) {
  struct iovec v = {p, 16};
  struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1};
  return sys3(SYS_SENDMSG, F.usrc, (long)&m, MSG_DONTWAIT);
}
static long c_sendmsg_control(void* p) {
  struct iovec v = {"x", 1};
  struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = p,
                     .msg_controllen = CMSG_SPACE(sizeof(int))};
  return sys3(SYS_SENDMSG, F.usrc, (long)&m, MSG_DONTWAIT);
}
static long c_sendmsg_name(void* p) {
  struct iovec v = {"x", 1};
  struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_name = p,
                     .msg_namelen = sizeof(struct sockaddr_un)};
  return sys3(SYS_SENDMSG, F.usrc, (long)&m, MSG_DONTWAIT);
}
static long c_bind(void* p) { return sys3(SYS_BIND, F.ubind, (long)p, sizeof(struct sockaddr_un)); }
static long c_setsockopt(void* p) {
  return __menios_syscall5(SYS_SETSOCKOPT, F.udst, SOL_SOCKET, SO_PASSCRED, (long)p, sizeof(int));
}
static long c_open(void* p) {
  long fd = sys3(SYS_OPEN, (long)p, O_RDONLY, 0);
  if(fd >= 0) { close((int)fd); }
  return fd;
}
static long c_stat_path(void* p) { struct stat s; return sys3(SYS_STAT, (long)p, (long)&s, 0); }
static long c_chdir(void* p) {
  long rc = sys3(SYS_CHDIR, (long)p, 0, 0);
  if(rc >= 0) { chdir(F.cwd); }
  return rc;
}
static long c_mkdir(void* p) { return sys3(SYS_MKDIR, (long)p, 0700, 0); }
static long c_unlink(void* p) { return sys3(SYS_UNLINK, (long)p, 0, 0); }
static long c_readlink_path(void* p) { char b[16]; return sys3(SYS_READLINK, (long)p, (long)b, sizeof(b)); }
static long c_listdir_path(void* p) { char b[16]; return sys3(SYS_LISTDIR, (long)p, (long)b, sizeof(b)); }
static long c_shm_open(void* p) {
  long fd = sys3(SYS_SHM_OPEN, (long)p, O_RDONLY, 0);
  if(fd >= 0) { close((int)fd); }
  return fd;
}
static char* const exec_argv[] = {"x", NULL};
static long c_execve_path(void* p) { return sys3(SYS_EXECVE, (long)p, (long)exec_argv, 0); }
static long c_execve_argv(void* p) { return sys3(SYS_EXECVE, (long)FILE_PATH, (long)p, 0); }
static long c_execve_arg(void* p) {
  char* argv[] = {p, NULL};
  return sys3(SYS_EXECVE, (long)FILE_PATH, (long)argv, 0);
}
static long c_execve_envp(void* p) { return sys3(SYS_EXECVE, (long)FILE_PATH, (long)exec_argv, (long)p); }
static long c_nanosleep(void* p) { return sys3(SYS_NANOSLEEP, (long)p, 0, 0); }
static long c_sigprocmask_set(void* p) { return sys3(SYS_SIGPROCMASK, SIG_BLOCK, (long)p, 0); }
static long c_sigprocmask_old(void* p) { return sys3(SYS_SIGPROCMASK, SIG_BLOCK, 0, (long)p); }
static long c_sigaction_new(void* p) { return sys3(SYS_SIGACTION, SIGPIPE, (long)p, 0); }
static long c_sigaction_old(void* p) { return sys3(SYS_SIGACTION, SIGPIPE, 0, (long)p); }
static long c_sigpending(void* p) { return sys3(SYS_SIGPENDING, (long)p, 0, 0); }
static long c_setitimer_new(void* p) { return sys3(SYS_SETITIMER, ITIMER_REAL, (long)p, 0); }
static long c_setitimer_old(void* p) {
  struct itimerval off = {0};
  return sys3(SYS_SETITIMER, ITIMER_REAL, (long)&off, (long)p);
}
static long c_getitimer(void* p) { return sys3(SYS_GETITIMER, ITIMER_REAL, (long)p, 0); }
static long c_clock_gettime(void* p) { return sys3(SYS_CLOCK_GETTIME, CLOCK_MONOTONIC, (long)p, 0); }
static long c_clock_getres(void* p) { return sys3(SYS_CLOCK_GETRES, CLOCK_MONOTONIC, (long)p, 0); }
static long c_gettimeofday(void* p) { return sys3(SYS_GETTIMEOFDAY, (long)p, 0, 0); }
/* time and getcwd return a value, not a status; map success to zero. */
static time_t returned_time;
static long c_time(void* p) {
  long rc = sys3(SYS_TIME, (long)p, 0, 0);
  if(rc < 0) { return rc; }
  returned_time = rc;
  return 0;
}
static int time_value(const unsigned char* p, long rc) {
  (void)rc;
  return !memcmp(p, &returned_time, sizeof(returned_time));
}
/* Only inspect the descriptor pair once the oracle has bounded the output. */
static long c_pipe(void* p) { return sys3(SYS_PIPE, (long)p, 0, 0); }
/* Without entropy a blocking request waits, so the table never blocks. */
static long c_getrandom(void* p) { return sys3(SYS_GETRANDOM, (long)p, 16, GRND_NONBLOCK); }
static long c_readlink(void* p) { return sys3(SYS_READLINK, (long)LINK_PATH, (long)p, 16); }
static long c_listdir(void* p) { return sys3(SYS_LISTDIR, (long)LIST_PATH, (long)p, LIST_CAPACITY); }
static long c_fstat(void* p) { return sys3(SYS_FSTAT, F.file, (long)p, 0); }
static long c_stat_result(void* p) { return sys3(SYS_STAT, (long)"/tmp", (long)p, 0); }
static long c_getcwd(void* p) {
  long rc = sys3(SYS_GETCWD, (long)p, 64, 0);
  return rc < 0 && rc > -4096 ? rc : (rc == (long)p ? 0 : -ENOTRECOVERABLE);
}
static long c_poll(void* p) { return sys3(SYS_POLL, (long)p, 1, 0); }
static long c_ppoll_timeout(void* p) { return __menios_syscall4(SYS_PPOLL, 0, 0, (long)p, 0); }
static long c_ppoll_mask(void* p) {
  struct timespec zero = {0};
  return __menios_syscall4(SYS_PPOLL, 0, 0, (long)&zero, (long)p);
}
static long c_select_set(void* p) {
  struct timeval zero = {0};
  return __menios_syscall5(SYS_SELECT, F.pipe_r + 1, (long)p, 0, 0, (long)&zero);
}
static long c_select_timeout(void* p) { return __menios_syscall5(SYS_SELECT, 0, 0, 0, 0, (long)p); }
static long c_epoll_ctl(void* p) {
  return __menios_syscall4(SYS_EPOLL_CTL, F.ep, EPOLL_CTL_MOD, F.pipe_w, (long)p);
}
static long c_epoll_wait(void* p) {
  long rc = __menios_syscall4(SYS_EPOLL_WAIT, F.ep, (long)p, 1, 0);
  return rc == 1 ? 0 : (rc >= 0 ? -1000 : rc);
}
static long c_futex(void* p) {
  return __menios_syscall6(SYS_FUTEX, (long)p, MENIOS_FUTEX_WAKE | MENIOS_FUTEX_PRIVATE, 1, 0, 0, 0);
}
static long c_ioctl_winsize(void* p) { return sys3(SYS_IOCTL, STDIN_FILENO, TIOCGWINSZ, (long)p); }
static long c_shmctl(void* p) { return sys3(SYS_SHMCTL, F.shm, IPC_STAT, (long)p); }
static long c_recvfrom_data(void* p) {
  return __menios_syscall6(SYS_RECVFROM, F.udst, (long)p, 16, MSG_DONTWAIT, 0, 0);
}
static long c_recvfrom_address(void* p) {
  char b[16];
  socklen_t length = sizeof(struct sockaddr_un);
  return __menios_syscall6(SYS_RECVFROM, F.udst, (long)b, sizeof(b), MSG_DONTWAIT, (long)p, (long)&length);
}
static long c_recvfrom_length(void* p) {
  char b[16];
  struct sockaddr_un address;
  return __menios_syscall6(SYS_RECVFROM, F.udst, (long)b, sizeof(b), MSG_DONTWAIT, (long)&address, (long)p);
}
static long c_recvmsg_header(void* p) { return sys3(SYS_RECVMSG, F.udst, (long)p, MSG_DONTWAIT); }
static long c_recvmsg_iov(void* p) {
  struct msghdr m = {.msg_iov = p, .msg_iovlen = 1};
  return sys3(SYS_RECVMSG, F.udst, (long)&m, MSG_DONTWAIT);
}
static long c_recvmsg_base(void* p) {
  struct iovec v = {p, 16};
  struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1};
  return sys3(SYS_RECVMSG, F.udst, (long)&m, MSG_DONTWAIT);
}
static long c_recvmsg_name(void* p) {
  char b[16];
  struct iovec v = {b, sizeof(b)};
  struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_name = p,
                     .msg_namelen = sizeof(struct sockaddr_un)};
  return sys3(SYS_RECVMSG, F.udst, (long)&m, MSG_DONTWAIT);
}
static long c_recvmsg_control(void* p) {
  char b[16];
  struct iovec v = {b, sizeof(b)};
  struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = p,
                     .msg_controllen = CMSG_SPACE(sizeof(int))};
  return sys3(SYS_RECVMSG, F.udst, (long)&m, MSG_DONTWAIT);
}
static long c_getsockname(void* p) {
  socklen_t length = sizeof(struct sockaddr_un);
  return sys3(SYS_GETSOCKNAME, F.udst, (long)p, (long)&length);
}
static long c_getsockname_length(void* p) {
  struct sockaddr_un address;
  return sys3(SYS_GETSOCKNAME, F.udst, (long)&address, (long)p);
}
static long c_getsockopt_value(void* p) {
  socklen_t length = sizeof(int);
  return __menios_syscall5(SYS_GETSOCKOPT, F.udst, SOL_SOCKET, SO_TYPE, (long)p, (long)&length);
}
static long c_getsockopt_length(void* p) {
  int value;
  return __menios_syscall5(SYS_GETSOCKOPT, F.udst, SOL_SOCKET, SO_TYPE, (long)&value, (long)p);
}
static long c_waitpid(void* p) { return sys3(SYS_WAITPID, zombie, (long)p, 0); }
static long c_inet_sendto(void* p) {
  return __menios_syscall6(SYS_SENDTO, F.inet, (long)p, 16, MSG_DONTWAIT, 0, 0);
}
static long c_inet_sendto_address(void* p) {
  return __menios_syscall6(SYS_SENDTO, F.inet, (long)"x", 1, MSG_DONTWAIT, (long)p, sizeof(struct sockaddr_in));
}
static long c_inet_recvfrom(void* p) {
  return __menios_syscall6(SYS_RECVFROM, F.inet, (long)p, 16, MSG_DONTWAIT, 0, 0);
}
static long c_inet_recvfrom_address(void* p) {
  char b[16];
  socklen_t length = sizeof(struct sockaddr_in);
  return __menios_syscall6(SYS_RECVFROM, F.inet, (long)b, sizeof(b), MSG_DONTWAIT, (long)p, (long)&length);
}
static long c_inet_bind(void* p) { return sys3(SYS_BIND, F.inet_bind, (long)p, sizeof(struct sockaddr_in)); }
static long c_inet_getsockname(void* p) {
  socklen_t length = sizeof(struct sockaddr_in);
  return sys3(SYS_GETSOCKNAME, F.inet, (long)p, (long)&length);
}

#define ROW(n, d, s, c, ...) {.name = n, .direction = d, .size = s, .call = c, __VA_ARGS__}
#define MISSING .valid_errno = ENOENT
/* Readonly and untouched inputs hold zeros: an empty message header, vector
 * or pollfd, a zero timeout, an empty signal set or an AF_UNSPEC address. */
static const struct row rows[] = {
  /* File and pipe data. Failed transfers leave the offset and queued bytes. */
  ROW("write-data", IN, 16, c_write, .success = 16, .prepare = rewind_file, .after = written_data),
  ROW("read-data", OUT, 16, c_read, .success = 16, .content = file_head, .prepare = restore_file,
      .after = offset_kept),
  /* A pipe read copies only the queued byte, so only that byte must fit. */
  ROW("pipe-read-data", OUT, 16, c_read_pipe, .success = 1, .content = pipe_byte, .produced = produced_bytes,
      .prepare = queue_pipe_byte, .after = pipe_byte_kept),
  /* Pathnames and exec vectors. Valid strings name a missing path. */
  ROW("open-path", STRING, STRING_LEN, c_open, MISSING),
  ROW("stat-path", STRING, STRING_LEN, c_stat_path, MISSING),
  ROW("chdir-path", STRING, STRING_LEN, c_chdir, MISSING),
  ROW("mkdir-path", STRING, STRING_LEN, c_mkdir, MISSING, .empty_errno = EINVAL),
  ROW("unlink-path", STRING, STRING_LEN, c_unlink, MISSING),
  ROW("readlink-path", STRING, STRING_LEN, c_readlink_path, MISSING),
  ROW("listdir-path", STRING, STRING_LEN, c_listdir_path, MISSING, NULL_ERRNO(EINVAL)),
  ROW("shm-open-name", STRING, STRING_LEN, c_shm_open, .valid_errno = EINVAL),
  ROW("execve-path", STRING, STRING_LEN, c_execve_path, MISSING),
  /* The fixture file is not an executable image, so valid vectors reach the loader. */
  ROW("execve-argv", IN, 2 * sizeof(char*), c_execve_argv, .valid_errno = ENOEXEC, .null_contract = NULL_VALID),
  ROW("execve-argv-string", STRING, STRING_LEN, c_execve_arg, .valid_errno = ENOEXEC, .null_contract = NULL_VALID),
  ROW("execve-envp", IN, 2 * sizeof(char*), c_execve_envp, .valid_errno = ENOEXEC, .null_contract = NULL_VALID),
  /* Stat and directory results. */
  ROW("fstat-result", OUT, sizeof(struct stat), c_fstat, .content = file_stat),
  ROW("stat-result", OUT, sizeof(struct stat), c_stat_result, .content = directory_stat),
  ROW("readlink-result", OUT, 16, c_readlink, .success = 4, .content = link_target, .produced = produced_bytes),
  ROW("listdir-result", OUT, LIST_CAPACITY, c_listdir, .success = SUCCESS_LISTING, .null_contract = NULL_VALID,
      .content = listing_text, .produced = produced_listing, .pieces = 1),
  ROW("getcwd-result", OUT, 64, c_getcwd, NULL_ERRNO(EINVAL), .content = cwd_text, .produced = produced_cwd),
  ROW("pipe-result", OUT, 2 * sizeof(int), c_pipe, .content = descriptor_pair, .prepare = count_descriptors,
      .after = descriptors_kept),
  ROW("getrandom-result", OUT, 16, c_getrandom, .success = SUCCESS_RANDOM),
  ROW("shmctl-stat", OUT, sizeof(struct shmid_ds), c_shmctl, .content = shm_stat),
  /* Time and signal structures. */
  ROW("nanosleep-request", IN, sizeof(struct timespec), c_nanosleep),
  ROW("clock-gettime-result", OUT, sizeof(struct timespec), c_clock_gettime, .content = timespec_value),
  ROW("clock-getres-result", OUT, sizeof(struct timespec), c_clock_getres, .null_contract = NULL_VALID,
      .content = timespec_value),
  ROW("gettimeofday-result", OUT, sizeof(struct timeval), c_gettimeofday, .null_contract = NULL_VALID),
  ROW("time-result", OUT, sizeof(time_t), c_time, .null_contract = NULL_VALID, .content = time_value),
  ROW("setitimer-new", IN, sizeof(struct itimerval), c_setitimer_new),
  ROW("setitimer-old", OUT, sizeof(struct itimerval), c_setitimer_old, .null_contract = NULL_VALID),
  ROW("getitimer-result", OUT, sizeof(struct itimerval), c_getitimer),
  ROW("sigprocmask-set", IN, sizeof(sigset_t), c_sigprocmask_set, .null_contract = NULL_VALID),
  ROW("sigprocmask-old", OUT, sizeof(sigset_t), c_sigprocmask_old, .null_contract = NULL_VALID),
  ROW("sigaction-new", IN, sizeof(struct sigaction), c_sigaction_new, .null_contract = NULL_VALID),
  ROW("sigaction-old", OUT, sizeof(struct sigaction), c_sigaction_old, .null_contract = NULL_VALID),
  ROW("sigpending-result", OUT, sizeof(sigset_t), c_sigpending),
  /* Readiness and futex words. A zeroed pollfd asks about no events. */
  ROW("poll-descriptors", INOUT, sizeof(struct pollfd), c_poll),
  ROW("ppoll-timeout", IN, sizeof(struct timespec), c_ppoll_timeout, .null_contract = NULL_SKIP),
  ROW("ppoll-mask", IN, sizeof(sigset_t), c_ppoll_mask, .null_contract = NULL_VALID),
  ROW("select-set", INOUT, sizeof(fd_set), c_select_set, .null_contract = NULL_VALID),
  ROW("select-timeout", IN, sizeof(struct timeval), c_select_timeout, .null_contract = NULL_SKIP),
  ROW("epoll-ctl-event", IN, sizeof(struct epoll_event), c_epoll_ctl, .prepare = ready_epoll),
  ROW("epoll-wait-events", OUT, sizeof(struct epoll_event), c_epoll_wait, .prepare = ready_epoll),
  /* No thread waits on the word, so a wake reports none. */
  ROW("futex-word", IN, sizeof(unsigned), c_futex, .futex_word = 1),
  /* Device ioctls reject a missing argument before any transfer. */
  ROW("ioctl-winsize", OUT, sizeof(struct winsize), c_ioctl_winsize, NULL_ERRNO(EINVAL)),
  ROW("waitpid-status", OUT, sizeof(int), c_waitpid, .success = SUCCESS_ZOMBIE, .null_contract = NULL_SKIP,
      .content = exit_status, .prepare = make_zombie, .after = zombie_reaped),
  /* Unix socket data, names, options and nested message fields. A zeroed
   * header or vector sends or receives an empty message. */
  ROW("sendto-data", IN, 16, c_sendto, .success = 16, .prepare = empty_unix_queue, .after = nothing_sent_unix),
  ROW("sendmsg-header", IN, sizeof(struct msghdr), c_sendmsg_header,
      .prepare = empty_unix_queue, .after = nothing_sent_unix),
  ROW("sendmsg-iov-array", IN, sizeof(struct iovec), c_sendmsg_iov,
      .prepare = empty_unix_queue, .after = nothing_sent_unix),
  ROW("sendmsg-iov-base", IN, 16, c_sendmsg_base, .success = 16, .prepare = empty_unix_queue,
      .after = nothing_sent_unix),
  /* A zeroed control record is malformed once it has been copied. */
  ROW("sendmsg-control", IN, CMSG_SPACE(sizeof(int)), c_sendmsg_control, .valid_errno = EINVAL,
      .prepare = empty_unix_queue, .after = nothing_sent_unix),
  /* A connected Unix socket ignores a missing destination name. */
  ROW("sendmsg-name", IN, sizeof(struct sockaddr_un), c_sendmsg_name, .valid_errno = EAFNOSUPPORT,
      .null_contract = NULL_RESULT, .null_rc = 1, .prepare = empty_unix_queue, .after = nothing_sent_unix),
  ROW("bind-address", IN, sizeof(struct sockaddr_un), c_bind, .valid_errno = EAFNOSUPPORT),
  ROW("setsockopt-value", IN, sizeof(int), c_setsockopt),
  ROW("recvfrom-data", OUT, 16, c_recvfrom_data, .success = 5, .content = hello,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvfrom-address", OUT, sizeof(struct sockaddr_un), c_recvfrom_address, .success = 5,
      .null_contract = NULL_VALID, .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvfrom-length", INOUT, sizeof(socklen_t), c_recvfrom_length, .success = 5,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvmsg-header", INOUT, sizeof(struct msghdr), c_recvmsg_header,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvmsg-iov-array", IN, sizeof(struct iovec), c_recvmsg_iov,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvmsg-iov-base", OUT, 16, c_recvmsg_base, .success = 5, .content = hello,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvmsg-name", OUT, sizeof(struct sockaddr_un), c_recvmsg_name, .success = 5, .null_contract = NULL_VALID,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("recvmsg-control", OUT, CMSG_SPACE(sizeof(int)), c_recvmsg_control, .success = 5,
      .prepare = queue_unix_datagram, .after = unix_datagram_kept),
  ROW("getsockname-address", OUT, sizeof(struct sockaddr_un), c_getsockname, .content = unix_name),
  ROW("getsockname-length", INOUT, sizeof(socklen_t), c_getsockname_length, .content = name_length),
  ROW("getsockopt-value", OUT, sizeof(int), c_getsockopt_value, .content = dgram_type),
  ROW("getsockopt-length", INOUT, sizeof(socklen_t), c_getsockopt_length, .content = empty_option_length),
  /* UDP over loopback: data, addresses and names. */
  ROW("udp-sendto-data", IN, 16, c_inet_sendto, .success = 16, .prepare = empty_inet_queue,
      .after = nothing_sent_inet),
  ROW("udp-sendto-address", IN, sizeof(struct sockaddr_in), c_inet_sendto_address, .valid_errno = EAFNOSUPPORT,
      NULL_ERRNO(EINVAL), .prepare = empty_inet_queue, .after = nothing_sent_inet),
  ROW("udp-recvfrom-data", OUT, 16, c_inet_recvfrom, .success = 5, .content = hello,
      .prepare = queue_inet_datagram, .after = inet_datagram_kept),
  ROW("udp-recvfrom-address", OUT, sizeof(struct sockaddr_in), c_inet_recvfrom_address, .success = 5,
      .null_contract = NULL_VALID, .content = inet_name, .prepare = queue_inet_datagram,
      .after = inet_datagram_kept),
  ROW("udp-bind-address", IN, sizeof(struct sockaddr_in), c_inet_bind, .valid_errno = EAFNOSUPPORT),
  ROW("udp-getsockname", OUT, sizeof(struct sockaddr_in), c_inet_getsockname, .content = inet_name),
};
#define ROWS (sizeof(rows) / sizeof(rows[0]))

/* ---- Fixture ------------------------------------------------------------- */

static int fixture_step(int ok, const char* step);

static int fixture_close(void) {
  int ok = 1;
  int* fds[] = {&F.file, &F.pipe_r, &F.pipe_w, &F.ep, &F.usrc, &F.udst, &F.ubind, &F.inet, &F.inet_bind};
  for(size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); ++i) {
    if(*fds[i] >= 0) { ok &= fixture_step(!close(*fds[i]), "close"); }
    *fds[i] = -1;
  }
  if(F.shm >= 0) { ok &= fixture_step(!shmctl(F.shm, IPC_RMID, NULL), "shm-rmid"); }
  F.shm = -1;
  if(F.file_created) { ok &= fixture_step(!unlink(FILE_PATH), "unlink-file"); }
  if(F.link_created) { ok &= fixture_step(!unlink(LINK_PATH), "unlink-link"); }
  F.file_created = F.link_created = 0;
  if(F.prefix) { ok &= fixture_step(!munmap(F.prefix, 3 * PAGE), "munmap"); }
  F.prefix = NULL;
  return ok;
}

static int fixture_step(int ok, const char* step) {
  if(!ok) { printf("VM_UACCESS FAIL fixture step=%s errno=%d\n", step, errno); }
  return ok;
}

static int fixture_setup(void) {
  unsigned char* area = mmap(NULL, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if(!fixture_step(area != MAP_FAILED, "mmap")) { return 0; }
  memset(area, 0, 3 * PAGE);
  F.guard = area - PAGE;
  F.prefix = area;
  F.none = area + PAGE;
  F.readonly = area + 2 * PAGE;
  strcpy((char*)F.readonly + 2048, MISSING_PATH);
  if(!fixture_step(!mprotect(F.none, PAGE, PROT_NONE) && !mprotect(F.readonly, PAGE, PROT_READ), "layout")) {
    return 0;
  }
  struct sigaction action;
  if(!fixture_step(getcwd(F.cwd, sizeof(F.cwd)) && !sigprocmask(SIG_BLOCK, NULL, &F.mask) &&
                   !sigaction(SIGPIPE, NULL, &action), "process-state")) { return 0; }
  F.handler = action.sa_handler;
  unlink(LINK_PATH);
  F.file = open(FILE_PATH, O_CREAT | O_RDWR | O_TRUNC, 0600);
  int fds[2];
  F.file_created = F.file >= 0;
  if(!fixture_step(F.file_created && write(F.file, FILE_TEXT, sizeof(FILE_TEXT) - 1) == sizeof(FILE_TEXT) - 1,
                   "file")) { return 0; }
  F.link_created = !symlink(LINK_TARGET, LINK_PATH);
  if(!fixture_step(F.link_created, "symlink") || !fixture_step(!pipe(fds), "pipe")) { return 0; }
  F.pipe_r = fds[0];
  F.pipe_w = fds[1];
  if(!fixture_step(nonblocking(F.pipe_r), "nonblocking-pipe")) { return 0; }
  F.listing = sys3(SYS_LISTDIR, (long)LIST_PATH, 0, 0);
  if(!fixture_step(F.listing > 0 && F.listing < (long)LIST_CAPACITY &&
                   sys3(SYS_LISTDIR, (long)LIST_PATH, (long)F.reference, LIST_CAPACITY) == F.listing, "listing")) {
    return 0;
  }
  unsigned char byte;
  long random = sys3(SYS_GETRANDOM, (long)&byte, 1, GRND_NONBLOCK);
  F.entropy = random == 1;
  if(!fixture_step(random == 1 || random == -EAGAIN, "entropy")) { return 0; }
  F.ep = epoll_create1(0);
  struct epoll_event e = {.events = EPOLLOUT};
  if(!fixture_step(F.ep >= 0 && epoll_ctl(F.ep, EPOLL_CTL_ADD, F.pipe_w, &e) == 0, "epoll")) { return 0; }
  struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = {0, 'u', 'a', '5', '0', '7'}};
  socklen_t length = offsetof(struct sockaddr_un, sun_path) + 6;
  F.usrc = socket(AF_UNIX, SOCK_DGRAM, 0);
  F.udst = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0);
  F.ubind = socket(AF_UNIX, SOCK_DGRAM, 0);
  if(!fixture_step(F.usrc >= 0 && F.udst >= 0 && F.ubind >= 0, "unix-sockets") ||
     !fixture_step(bind(F.udst, (struct sockaddr*)&a, length) == 0, "unix-bind") ||
     !fixture_step(connect(F.usrc, (struct sockaddr*)&a, length) == 0, "unix-connect")) {
    return 0;
  }
  /* A UDP socket bound to loopback and connected to itself. */
  struct sockaddr_in loopback = {.sin_family = AF_INET, .sin_addr = {.s_addr = htonl(INADDR_LOOPBACK)}};
  socklen_t size = sizeof(F.inet_address);
  F.inet = socket(AF_INET, SOCK_DGRAM, 0);
  F.inet_bind = socket(AF_INET, SOCK_DGRAM, 0);
  if(!fixture_step(F.inet >= 0 && F.inet_bind >= 0, "udp-sockets") ||
     !fixture_step(bind(F.inet, (struct sockaddr*)&loopback, sizeof(loopback)) == 0, "udp-bind") ||
     !fixture_step(getsockname(F.inet, (struct sockaddr*)&F.inet_address, &size) == 0 &&
                   F.inet_address.sin_port, "udp-name") ||
     !fixture_step(connect(F.inet, (struct sockaddr*)&F.inet_address, size) == 0, "udp-connect")) {
    return 0;
  }
  F.shm = shmget(IPC_PRIVATE, PAGE, IPC_CREAT | 0600);
  return fixture_step(F.shm >= 0, "shmget");
}

static int fixture_open(void) {
  if(fixture_setup()) { return 1; }
  fixture_close();
  return 0;
}

/* ---- Oracle -------------------------------------------------------------- */

static int applicable(const struct row* r, enum address_class c) {
  if(c == CLASS_FINAL_NUL) { return r->direction == STRING; }
  if(c == CLASS_NULL) { return r->null_contract != NULL_SKIP; }
  return 1;
}

/* Place an invalid span. `offset` in [1, size) picks where it straddles. */
static unsigned char* address_for(const struct row* r, enum address_class c, size_t offset, void** lazy) {
  switch(c) {
    case CLASS_NULL: return NULL;
    /* Below the ELF text base no region is ever created. */
    case CLASS_UNMAPPED: return (unsigned char*)(uintptr_t)(VM_TEXT_BASE / 2 + offset);
    case CLASS_GUARD: return F.guard + PAGE - offset;
    case CLASS_PROT_NONE: return F.none + offset;
    case CLASS_READONLY: return F.readonly + (r->direction == STRING ? 2048 : 0);
    case CLASS_PREFIX: {
      unsigned char* p = F.prefix + PAGE - offset;
      memset(p, r->direction == STRING ? 'a' : FILL, offset);
      return p;
    }
    case CLASS_KERNEL: return (unsigned char*)(uintptr_t)(KERNEL_ADDRESS + (offset & ~UINT64_C(7)));
    case CLASS_NONCANONICAL: return (unsigned char*)(uintptr_t)(NONCANONICAL_ADDRESS + (offset & ~UINT64_C(7)));
    case CLASS_LIMIT: return (unsigned char*)(uintptr_t)(VM_USER_LIMIT - offset);
    case CLASS_WRAP: return (unsigned char*)(uintptr_t)(UINTPTR_MAX - offset + 1);
    case CLASS_LAZY: {
      unsigned char* p = mmap(NULL, 2 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
      if(p == MAP_FAILED) { return NULL; }
      *lazy = p;
      /* An aligned word cannot straddle, so it starts the second untouched page. */
      return r->futex_word ? p + PAGE : p + PAGE - offset;
    }
    case CLASS_FINAL_NUL: {
      size_t n = strlen(MISSING_PATH) + 1;
      unsigned char* p = F.prefix + PAGE - n;
      memcpy(p, MISSING_PATH, n);
      return p;
    }
    default: return NULL;
  }
}

static long success_for(const struct row* r) {
  switch(r->success) {
    case SUCCESS_LISTING: return F.listing;
    case SUCCESS_RANDOM: return F.entropy ? 16 : -EAGAIN;
    case SUCCESS_ZOMBIE: return zombie;
    default: return r->success;
  }
}

static int valid_result(const struct row* r, long rc) {
  return rc == (r->valid_errno ? -r->valid_errno : success_for(r));
}

/* A valid result in a writable buffer must also carry the right data. */
static int valid_output(const struct row* r, const unsigned char* p, long rc) {
  return valid_result(r, rc) && (rc < 0 || !r->content || r->content(p, rc));
}

static int untouched(const unsigned char* p, size_t from, size_t to) {
  for(size_t i = from; i < to; ++i) {
    if(p[i] != FILL) { return 0; }
  }
  return 1;
}

/* listdir commits complete newline-terminated entries, then a separate NUL. */
static int listing_prefix(const unsigned char* p, size_t length) {
  size_t complete = 0;
  for(size_t i = 0; i < length && i < (size_t)F.listing; ++i) {
    if(F.reference[i] == '\n') { complete = i + 1; }
  }
  return !memcmp(p, F.reference, complete) && untouched(p, complete, length);
}

static int prefix_fits(const struct row* r, size_t available) {
  return r->produced && r->produced(success_for(r)) <= available;
}

static int expected(const struct row* r, enum address_class c, unsigned char* p, size_t offset, long rc) {
  /* Futex words are checked for alignment before they are read. */
  if(r->futex_word && ((uintptr_t)p & 3)) { return rc == -EINVAL; }
  int fault = rc == -EFAULT;
  switch(c) {
    case CLASS_NULL:
      if(r->null_contract == NULL_VALID) { return valid_result(r, rc); }
      if(r->null_contract == NULL_RESULT) { return rc == r->null_rc; }
      return fault;
    case CLASS_READONLY:
      return r->direction == IN || r->direction == STRING ? valid_result(r, rc) : fault;
    case CLASS_LAZY:
      /* An untouched page reads as zeros: an empty string. */
      if(r->direction == STRING && r->empty_errno) { return rc == -r->empty_errno; }
      return r->direction == IN || r->direction == STRING ? valid_result(r, rc) : valid_output(r, p, rc);
    case CLASS_FINAL_NUL:
      return valid_result(r, rc);
    case CLASS_PREFIX:
      if(r->direction == STRING || r->direction == IN) { return fault; }
      /* Bound the content check by the known result, never the syscall's claim. */
      if(prefix_fits(r, offset)) {
        return valid_output(r, p, rc) && untouched(p, r->produced(success_for(r)), offset);
      }
      return fault && (r->pieces ? listing_prefix(p, offset) : untouched(p, 0, offset));
    default:
      return fault;
  }
}

static int is_positive(const struct row* r, enum address_class c, size_t offset) {
  if(c == CLASS_PREFIX) { return prefix_fits(r, offset); }
  return c == CLASS_LAZY || c == CLASS_FINAL_NUL ||
         (c == CLASS_READONLY && (r->direction == IN || r->direction == STRING)) ||
         (c == CLASS_NULL && r->null_contract != NULL_EFAULT);
}

struct tally { unsigned cases, negative, positive, failed; };

static int run_case(const struct row* r, enum address_class c, size_t offset, struct tally* t, const char* tag) {
  if(!applicable(r, c)) { return 1; }
  if(offset == 0 || offset >= r->size) { offset = r->size / 2 ? r->size / 2 : 1; }
  int ok = !r->prepare || r->prepare();
  long rc = -ENOTRECOVERABLE;
  void* lazy = NULL;
  unsigned char* p = NULL;
  if(ok) {
    p = address_for(r, c, offset, &lazy);
    if(c == CLASS_LAZY && !lazy) { ok = 0; }
  }
  if(ok) {
    rc = r->call(p);
    ok = expected(r, c, p, offset, rc);
    if(r->after && !r->after(rc)) { ok = 0; }
  } else {
    printf("VM_UACCESS FAIL %s row=%s class=%s setup\n", tag, r->name, class_names[c]);
  }
  if(lazy && munmap(lazy, 2 * PAGE)) { ok = 0; }
  ++t->cases;
  if(is_positive(r, c, offset)) { ++t->positive; } else { ++t->negative; }
  if(!ok) {
    ++t->failed;
    printf("VM_UACCESS FAIL %s row=%s class=%s offset=%u rc=%ld\n", tag, r->name, class_names[c],
           (unsigned)offset, rc);
  }
  return ok;
}

/* ---- Lengths, counts and zero-length transfers --------------------------- */

/* Regular files validate the whole requested span. Bounded streams and epoll
 * clamp the request to one kernel chunk first and validate only that span,
 * so their buffers here hold a full chunk. */
#define RANDOM_CHUNK 256
#define EPOLL_LIMIT 64
struct limit { const char* name; long rc; long want; };

static int report_limits(const char* kind, const struct limit* checks, size_t count) {
  int ok = 1;
  for(size_t i = 0; i < count; ++i) {
    if(checks[i].rc != checks[i].want) {
      ok = 0;
      printf("VM_UACCESS FAIL %s=%s rc=%ld want=%ld\n", kind, checks[i].name, checks[i].rc, checks[i].want);
    }
  }
  printf("VM_UACCESS %s=%u\n", kind, (unsigned)count);
  return ok;
}

static int length_limits(void) {
  static unsigned char buffer[RANDOM_CHUNK];
  static struct epoll_event events[EPOLL_LIMIT];
  struct pollfd fds[1] = {{.fd = F.pipe_r, .events = POLLIN}};
  struct iovec big[2] = {{buffer, SIZE_MAX}, {buffer, SIZE_MAX}};
  struct msghdr many = {.msg_iov = big, .msg_iovlen = SIZE_MAX / sizeof(struct iovec) + 2};
  struct msghdr wide = {.msg_iov = big, .msg_iovlen = 2};
  if(!rewind_file() || !ready_epoll() || !empty_unix_queue()) { return 0; }
  long random = sys3(SYS_GETRANDOM, (long)buffer, (long)SIZE_MAX, GRND_NONBLOCK);
  struct limit checks[] = {
    {"read-size-max", sys3(SYS_READ, F.file, (long)buffer, (long)SIZE_MAX), -EFAULT},
    {"write-size-max", sys3(SYS_WRITE, F.file, (long)buffer, (long)SIZE_MAX), -EFAULT},
    {"write-span-wraps", sys3(SYS_WRITE, F.file, (long)(UINTPTR_MAX - 7), 16), -EFAULT},
    /* One clamped chunk with entropy; the standard VM has no source. */
    {"getrandom-size-max", random, F.entropy ? RANDOM_CHUNK : -EAGAIN},
    {"poll-count-over-limit", sys3(SYS_POLL, (long)fds, 257, 0), -EINVAL},
    {"poll-count-wraps", sys3(SYS_POLL, (long)fds, (long)(SIZE_MAX / sizeof(struct pollfd) + 2), 0), -EINVAL},
    {"select-count-over-limit", __menios_syscall5(SYS_SELECT, FD_SETSIZE + 1, 0, 0, 0, 0), -EINVAL},
    {"sendmsg-iov-count-wraps", sys3(SYS_SENDMSG, F.usrc, (long)&many, MSG_DONTWAIT), -EMSGSIZE},
    {"sendmsg-iov-length-sum", sys3(SYS_SENDMSG, F.usrc, (long)&wide, MSG_DONTWAIT), -EMSGSIZE},
    {"epoll-wait-count-negative", __menios_syscall4(SYS_EPOLL_WAIT, F.ep, (long)events, -1, 0), -EINVAL},
    /* One registered descriptor is ready, so one event is written. */
    {"epoll-wait-count-clamped", __menios_syscall4(SYS_EPOLL_WAIT, F.ep, (long)events, INT32_MAX, 0), 1},
  };
  int ok = offset_kept(-1) && !readable(F.udst);
  return report_limits("limit", checks, sizeof(checks) / sizeof(checks[0])) && ok;
}

/* A zero-length transfer inspects neither operand, whatever the address.
 * Descriptor access is still checked first. */
static int zero_length(void) {
  static const uintptr_t bad[] = {0, VM_TEXT_BASE / 2, KERNEL_ADDRESS, NONCANONICAL_ADDRESS, UINTPTR_MAX - 7};
  int ok = 1;
  unsigned cases = 0;
  for(size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
    long p = (long)bad[i];
    struct msghdr empty = {.msg_iov = (void*)p, .msg_iovlen = 0};
    if(!rewind_file() || !empty_unix_queue()) { return 0; }
    struct limit checks[] = {
      {"read", sys3(SYS_READ, F.file, p, 0), 0},
      {"write", sys3(SYS_WRITE, F.file, p, 0), 0},
      {"pipe-write", sys3(SYS_WRITE, F.pipe_w, p, 0), 0},
      {"write-read-only-descriptor", sys3(SYS_WRITE, F.pipe_r, p, 0), -EBADF},
      {"read-write-only-descriptor", sys3(SYS_READ, F.pipe_w, p, 0), -EBADF},
      {"getrandom", sys3(SYS_GETRANDOM, p, 0, GRND_NONBLOCK), 0},
      {"poll", sys3(SYS_POLL, p, 0, 0), 0},
      /* A size query writes nothing and returns the listing length. */
      {"listdir", sys3(SYS_LISTDIR, (long)LIST_PATH, p, 0), F.listing},
      {"getcwd", sys3(SYS_GETCWD, p, 0, 0), -EINVAL},
      /* Datagram sockets send an empty message without reading the buffer. */
      {"unix-send", __menios_syscall6(SYS_SENDTO, F.usrc, p, 0, MSG_DONTWAIT, 0, 0), 0},
      {"unix-recv", __menios_syscall6(SYS_RECVFROM, F.udst, p, 0, MSG_DONTWAIT, 0, 0), 0},
      {"sendmsg-no-vectors", sys3(SYS_SENDMSG, F.usrc, (long)&empty, MSG_DONTWAIT), 0},
      /* Receives the empty message queued by sendmsg above. */
      {"recvmsg-no-vectors", sys3(SYS_RECVMSG, F.udst, (long)&empty, MSG_DONTWAIT), 0},
      {"recvmsg-empty-queue", sys3(SYS_RECVMSG, F.udst, (long)&empty, MSG_DONTWAIT), -EAGAIN},
      /* select reads each supplied set in full even when the count is zero. */
      {"select-zero-count", __menios_syscall5(SYS_SELECT, 0, p, 0, 0, (long)&(struct timeval){0}),
       p ? -EFAULT : 0},
      {"epoll-wait-zero", __menios_syscall4(SYS_EPOLL_WAIT, F.ep, p, 0, 0), -EINVAL},
    };
    char name[24];
    snprintf(name, sizeof(name), "zero-%u", (unsigned)i);
    ok = report_limits(name, checks, sizeof(checks) / sizeof(checks[0])) && ok;
    cases += sizeof(checks) / sizeof(checks[0]);
    ok = ok && offset_kept(-1) && empty_unix_queue();
  }
  printf("VM_UACCESS zero-length cases=%u\n", cases);
  return ok;
}

/* Regular-file reads fill one kernel bounce chunk (FILE_IO_BOUNCE_CHUNK) at
 * a time and return the completed chunks when a later one faults; writes
 * validate the whole span first. Pipe reads copy straight from the 4 KiB ring
 * and consume only the bytes that reached the destination, so a fault in the
 * second piece of a wrapped read returns the first piece. */
#define BOUNCE_CHUNK (4 * PAGE)
#define PIPE_RING PAGE
static int chunk_boundaries(void) {
  static unsigned char data[3 * BOUNCE_CHUNK], scratch[PIPE_RING];
  for(size_t i = 0; i < sizeof(data); ++i) { data[i] = (unsigned char)(i * 7 + (i >> 8)); }
  unsigned char* buffer = mmap(NULL, 7 * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  int fd = open("/tmp/uaccess-chunks", O_CREAT | O_RDWR | O_TRUNC, 0600);
  int fds[2] = {-1, -1};
  int ready = buffer != MAP_FAILED && fd >= 0 && pipe(fds) == 0 && nonblocking(fds[0]) && nonblocking(fds[1]) &&
              write(fd, data, sizeof(data)) == (long)sizeof(data) &&
              mprotect(buffer + 5 * PAGE, 2 * PAGE, PROT_NONE) == 0;
  unsigned char* edge = ready ? buffer + 5 * PAGE : NULL; /* first inaccessible byte */
  struct limit checks[9];
  size_t n = 0;
#define CHECK(label, condition) checks[n++] = (struct limit){label, (condition) ? 1 : 0, 1}
  CHECK("setup", ready);
  if(ready) {
    memset(buffer, FILL, 5 * PAGE);
    long rc = lseek(fd, 0, SEEK_SET) == 0 ? sys3(SYS_READ, fd, (long)buffer, 6 * PAGE) : -1;
    CHECK("read-completed-chunk", rc == BOUNCE_CHUNK && !memcmp(buffer, data, BOUNCE_CHUNK) &&
                                  untouched(buffer, BOUNCE_CHUNK, 5 * PAGE) && lseek(fd, 0, SEEK_CUR) == BOUNCE_CHUNK);
    rc = lseek(fd, 0, SEEK_SET) == 0 ? sys3(SYS_READ, fd, (long)(edge - 100), 200) : -1;
    CHECK("read-first-chunk-faults", rc == -EFAULT && untouched(edge - 100, 0, 100) && lseek(fd, 0, SEEK_CUR) == 0);
    struct stat st;
    rc = sys3(SYS_WRITE, fd, (long)buffer, 6 * PAGE);
    CHECK("write-validates-span", rc == -EFAULT && lseek(fd, 0, SEEK_CUR) == 0 && fstat(fd, &st) == 0 &&
                                  st.st_size == (off_t)sizeof(data));
    /* Move the ring head six bytes before the end, then queue 16 bytes. */
    CHECK("pipe-ring-setup", write(fds[1], data, PIPE_RING - 6) == PIPE_RING - 6 &&
                             read(fds[0], scratch, PIPE_RING - 6) == PIPE_RING - 6 &&
                             write(fds[1], "0123456789abcdef", 16) == 16);
    memset(edge - 8, FILL, 8);
    rc = sys3(SYS_READ, fds[0], (long)(edge - 8), 16);
    CHECK("pipe-wrapped-first-piece", rc == 6 && !memcmp(edge - 8, "012345", 6) && untouched(edge - 8, 6, 8));
    CHECK("pipe-wrapped-rest-kept", read(fds[0], scratch, 16) == 10 && !memcmp(scratch, "6789abcdef", 10));
    rc = write(fds[1], "ABCDEFGH", 8) == 8 ? sys3(SYS_READ, fds[0], (long)(edge - 2), 8) : -1;
    CHECK("pipe-fault-consumes-nothing", rc == -EFAULT && read(fds[0], scratch, 16) == 8 &&
                                         !memcmp(scratch, "ABCDEFGH", 8));
  }
#undef CHECK
  int cleaned = 1;
  if(fd >= 0) {
    cleaned &= close(fd) == 0;
    cleaned &= unlink("/tmp/uaccess-chunks") == 0;
  }
  if(fds[0] >= 0) {
    cleaned &= close(fds[0]) == 0;
    cleaned &= close(fds[1]) == 0;
  }
  int unmapped = buffer == MAP_FAILED || munmap(buffer, 7 * PAGE) == 0;
  return report_limits("chunk", checks, n) && cleaned && unmapped;
}

static int process_state_kept(const char* when) {
  sigset_t mask;
  char cwd[128];
  struct sigaction old;
  struct itimerval timer;
  int ok = sigprocmask(SIG_BLOCK, NULL, &mask) == 0 && mask == F.mask &&
           getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, F.cwd) &&
           getitimer(ITIMER_REAL, &timer) == 0 && !timer.it_value.tv_sec && !timer.it_value.tv_usec &&
           sigaction(SIGPIPE, NULL, &old) == 0 && old.sa_handler == F.handler;
  if(!ok) { printf("VM_UACCESS FAIL process-state %s\n", when); }
  return ok;
}

/* Background kernel work allocates and frees pages asynchronously. A leak is
 * persistent, so sample until the count returns to the baseline. */
static long settled_pages(long baseline) {
  long pages = free_pages();
  for(int i = 0; i < 50 && pages != baseline; ++i) {
    struct timespec pause = {0, 2000000};
    nanosleep(&pause, NULL);
    pages = free_pages();
  }
  return pages;
}

/* ---- Deterministic table ------------------------------------------------- */

/* One complete cycle: fixture setup, every row and class, the length and
 * zero-length contracts, chunk boundaries and teardown. */
static int table_cycle(struct tally* t) {
  if(!fixture_open()) { printf("VM_UACCESS FAIL fixture\n"); return 0; }
  int ok = 1;
  for(size_t i = 0; i < ROWS; ++i) {
    for(int c = 0; c < CLASS_COUNT; ++c) {
      ok &= run_case(&rows[i], (enum address_class)c, 0, t, "table");
    }
  }
  ok = length_limits() && ok;
  ok = zero_length() && ok;
  ok = chunk_boundaries() && ok;
  ok &= fixture_close();
  fflush(stdout);
  return ok;
}

int uaccess_table_check(void) {
  struct tally warm = {0}, t = {0};
  /* The first cycles grow caches, stdio and the stack once. A measured cycle,
   * fixture included, must then leave the free page and descriptor counts
   * exactly where they were. */
  int ok = table_cycle(&warm);
  ok = table_cycle(&warm) && ok;
  long pages = settled_pages(free_pages());
  int fds = open_descriptors();
  ok = table_cycle(&t) && ok;
  long after = settled_pages(pages);
  int fds_after = open_descriptors();
  ok = process_state_kept("after-table") && ok && fds == fds_after && pages > 0 && after == pages;
  printf("VM_UACCESS table rows=%u classes=%d cases=%u negative=%u positive=%u failed=%u "
         "free_pages=%ld/%ld fds=%d/%d\n", (unsigned)ROWS, CLASS_COUNT, t.cases, t.negative, t.positive,
         t.failed + warm.failed, pages, after, fds, fds_after);
  fflush(stdout);
  return ok && !t.failed && !warm.failed;
}

/* ---- Bounded randomized combinations ------------------------------------- */

static uint64_t next_random(uint64_t* state) {
  uint64_t x = *state;
  x ^= x << 13; x ^= x >> 7; x ^= x << 17;
  return *state = x;
}

#define MAX_ITERATIONS 1000000u

/* Every iteration runs one case: a class that does not apply to the drawn
 * row (a NUL terminator for a structure, for example) is drawn again. */
int uaccess_random_check(uint64_t seed, unsigned iterations) {
  /* xorshift never leaves zero. */
  if(!seed || iterations < 4 || iterations > MAX_ITERATIONS) {
    printf("VM_UACCESS FAIL random seed=%llu iterations=%u: need a nonzero seed and 4 to %u iterations\n",
           (unsigned long long)seed, iterations, MAX_ITERATIONS);
    return 0;
  }
  long pages = settled_pages(free_pages());
  int fds = open_descriptors();
  if(!fixture_open()) { printf("VM_UACCESS FAIL fixture\n"); return 0; }
  uint64_t state = seed;
  struct tally t = {0};
  int ok = 1;
  for(unsigned i = 0; i < iterations; ++i) {
    const struct row* r;
    enum address_class c;
    do {
      r = &rows[next_random(&state) % ROWS];
      c = (enum address_class)(next_random(&state) % CLASS_COUNT);
    } while(!applicable(r, c));
    size_t offset = r->size > 1 ? 1 + next_random(&state) % (r->size - 1) : 1;
    char tag[48];
    snprintf(tag, sizeof(tag), "seed=%llu iteration=%u", (unsigned long long)seed, i);
    ok &= run_case(r, c, offset, &t, tag);
  }
  ok &= fixture_close();
  long after = settled_pages(pages);
  int fds_after = open_descriptors();
  ok = process_state_kept("after-random") && ok && t.cases == iterations && fds == fds_after && pages > 0 &&
       after == pages;
  printf("VM_UACCESS random seed=%llu iterations=%u cases=%u negative=%u positive=%u failed=%u "
         "free_pages=%ld/%ld fds=%d/%d\n", (unsigned long long)seed, iterations, t.cases, t.negative, t.positive,
         t.failed, pages, after, fds, fds_after);
  fflush(stdout);
  return ok && !t.failed;
}

/* ---- Mapping churn against concurrent syscalls --------------------------- */

#define WORKERS 3
#define CHURN_PAGES 2
#define WORKER_ITERATIONS 4000
#define STALL_MS 5000

static unsigned char* churn_slot;
static int churn_stop, churn_entropy;
static struct churn_stats {
  unsigned ok, fault, again, timeout, other, ops, migrations;
  uint64_t cpus; /* APIC ids seen, modulo 64 */
  long last_other;
  int op, done, last_op;
} churn[WORKERS];

static unsigned apic_id(void) {
  unsigned eax, ebx, ecx, edx;
  __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
  return ebx >> 24;
}

static int online_cpus(void) {
  FILE* f = fopen("/proc/cpus", "r");
  if(!f) { return -1; }
  char line[160];
  int count = 0;
  while(fgets(line, sizeof(line), f)) { count += strstr(line, " online ") != NULL; }
  fclose(f);
  return count;
}

static int load_int(const int* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void store_int(int* p, int v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }

enum churn_op { OP_READ, OP_CLOCK, OP_STAT, OP_RANDOM, OP_PIPE, OP_WAKE, OP_WAIT, OP_COUNT };

/* Each operation has one successful result; -EFAULT means the span was
 * revoked. Anything else is recorded as unexpected. */
static void churn_note(struct churn_stats* s, enum churn_op op, long rc, long success) {
  __atomic_add_fetch(&s->ops, 1, __ATOMIC_RELAXED); /* read by the watchdog */
  if(rc == success) { ++s->ok; }
  else if(rc == -EFAULT) { ++s->fault; }
  else if(rc == -EAGAIN && op == OP_RANDOM && !churn_entropy) { ++s->again; }
  else if(rc == -ETIMEDOUT && op == OP_WAIT) { ++s->timeout; }
  else { ++s->other; s->last_other = rc; s->last_op = op; }
}

struct worker_args { int index, file, pipe[2]; };

static void* churn_worker(void* raw) {
  struct worker_args* w = raw;
  struct churn_stats* s = &churn[w->index];
  char scratch[64];
  unsigned last_cpu = apic_id();
  for(unsigned i = 0; !load_int(&churn_stop) && i < WORKER_ITERATIONS; ++i) {
    unsigned cpu = apic_id();
    s->cpus |= UINT64_C(1) << (cpu & 63);
    if(cpu != last_cpu) { ++s->migrations; last_cpu = cpu; }
    unsigned char* slot = __atomic_load_n(&churn_slot, __ATOMIC_ACQUIRE);
    void* p = slot + PAGE - 24;
    enum churn_op op = (enum churn_op)((i + w->index) % OP_COUNT);
    store_int(&s->op, op);
    switch(op) {
      case OP_READ:
        if(lseek(w->file, 0, SEEK_SET)) { churn_note(s, op, -ENOTRECOVERABLE, 0); break; }
        churn_note(s, op, sys3(SYS_READ, w->file, (long)p, 48), 48);
        break;
      case OP_CLOCK: churn_note(s, op, sys3(SYS_CLOCK_GETTIME, CLOCK_MONOTONIC, (long)p, 0), 0); break;
      case OP_STAT: churn_note(s, op, sys3(SYS_STAT, (long)"/tmp", (long)p, 0), 0); break;
      case OP_RANDOM: churn_note(s, op, sys3(SYS_GETRANDOM, (long)p, 48, GRND_NONBLOCK), 48); break;
      case OP_PIPE: {
        long rc = sys3(SYS_WRITE, w->pipe[1], (long)p, 8);
        churn_note(s, op, rc, 8);
        if(rc == 8) { churn_note(s, op, sys3(SYS_READ, w->pipe[0], (long)p, 8), 8); }
        while(readable(w->pipe[0])) {
          if(read(w->pipe[0], scratch, sizeof(scratch)) <= 0) { break; }
        }
        break;
      }
      case OP_WAKE:
        churn_note(s, op, __menios_syscall6(SYS_FUTEX, (long)((uintptr_t)p & ~(uintptr_t)3),
                                            MENIOS_FUTEX_WAKE | MENIOS_FUTEX_PRIVATE, 1, 0, 0, 0), 0);
        break;
      case OP_WAIT:
        /* The first word of the slot is never written, so a wait on zero
         * sleeps until its 2 ms timeout while the mapping changes under it. */
        churn_note(s, op, __menios_syscall6(SYS_FUTEX, (long)slot, MENIOS_FUTEX_WAIT | MENIOS_FUTEX_PRIVATE,
                                            0, 2000, 0, 0), 0);
        break;
      default: break;
    }
  }
  store_int(&s->done, 1);
  return NULL;
}

static int wait_done(int* flags[], int count, const char* what) {
  for(unsigned ms = 0; ms < STALL_MS; ++ms) {
    int all = 1;
    for(int i = 0; i < count; ++i) { all &= load_int(flags[i]); }
    if(all) { return 1; }
    struct timespec pause = {0, 1000000};
    nanosleep(&pause, NULL);
  }
  printf("VM_UACCESS FAIL %s stalled\n", what);
  return 0;
}

static int churn_round(unsigned mutations, unsigned* performed) {
  struct worker_args args[WORKERS];
  pthread_t threads[WORKERS];
  memset(churn, 0, sizeof(churn));
  store_int(&churn_stop, 0);
  unsigned char probe;
  churn_entropy = sys3(SYS_GETRANDOM, (long)&probe, 1, GRND_NONBLOCK) == 1;
  *performed = 0;
  unsigned char* slot = mmap(NULL, CHURN_PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if(slot == MAP_FAILED) { return 0; }
  __atomic_store_n(&churn_slot, slot, __ATOMIC_RELEASE);
  int ok = 1, started = 0;
  for(int i = 0; i < WORKERS; ++i) {
    args[i] = (struct worker_args){.index = i, .file = -1, .pipe = {-1, -1}};
    args[i].file = open("/tmp/uaccess-churn", O_CREAT | O_RDWR, 0600);
    ok = ok && args[i].file >= 0 && pipe(args[i].pipe) == 0 &&
         nonblocking(args[i].pipe[0]) && nonblocking(args[i].pipe[1]) &&
         write(args[i].file, "0123456789abcdef0123456789abcdef0123456789abcdef", 48) == 48;
  }
  for(int i = 0; ok && i < WORKERS; ++i) { ok = !pthread_create(&threads[i], NULL, churn_worker, &args[i]); started += ok; }
  uint64_t state = 0x507c;
  unsigned failures = 0;
  for(unsigned i = 0; ok && i < mutations; ++i) {
    int rc = 0;
    switch(next_random(&state) % 5) {
      case 0: rc = mprotect(slot, CHURN_PAGES * PAGE, PROT_READ); break;
      case 1: rc = mprotect(slot, CHURN_PAGES * PAGE, PROT_NONE); break;
      case 2: rc = mprotect(slot, CHURN_PAGES * PAGE, PROT_READ | PROT_WRITE); break;
      case 3: rc = mprotect(slot + PAGE, PAGE, PROT_NONE); break;
      default: {
        /* Publish a fresh, untouched mapping, then remove the old one. */
        unsigned char* fresh = mmap(NULL, CHURN_PAGES * PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if(fresh == MAP_FAILED) { rc = -1; break; }
        __atomic_store_n(&churn_slot, fresh, __ATOMIC_RELEASE);
        rc = munmap(slot, CHURN_PAGES * PAGE);
        slot = fresh;
      }
    }
    if(rc) { ++failures; } else { ++*performed; }
    if(i % 16 == 0) { sys3(SYS_YIELD, 0, 0, 0); }
  }
  store_int(&churn_stop, 1);
  int* done[WORKERS];
  for(int i = 0; i < started; ++i) { done[i] = &churn[i].done; }
  if(!wait_done(done, started, "churn-workers")) {
    for(int i = 0; i < started; ++i) {
      printf("VM_UACCESS FAIL churn worker=%d done=%d op=%d ops=%u\n", i, load_int(&churn[i].done),
             load_int(&churn[i].op), __atomic_load_n(&churn[i].ops, __ATOMIC_RELAXED));
    }
    fflush(stdout);
    _exit(3); /* Runs in a disposable child: do not join a stuck thread. */
  }
  for(int i = 0; i < started; ++i) { if(pthread_join(threads[i], NULL)) { _exit(4); } }
  ok = ok && started == WORKERS && !failures && *performed == mutations;
  /* Each descriptor still performs ordinary I/O with a stable buffer. */
  char buffer[48];
  for(int i = 0; i < WORKERS; ++i) {
    ok = ok && lseek(args[i].file, 0, SEEK_SET) == 0 && read(args[i].file, buffer, 48) == 48 &&
         !memcmp(buffer, "0123456789abcdef", 16) &&
         write(args[i].pipe[1], "z", 1) == 1 && read(args[i].pipe[0], buffer, 1) == 1 && buffer[0] == 'z';
    if(args[i].file >= 0) { ok &= close(args[i].file) == 0; }
    if(args[i].pipe[0] >= 0) { ok &= close(args[i].pipe[0]) == 0; }
    if(args[i].pipe[1] >= 0) { ok &= close(args[i].pipe[1]) == 0; }
  }
  ok = munmap(slot, CHURN_PAGES * PAGE) == 0 && ok;
  ok &= unlink("/tmp/uaccess-churn") == 0;
  for(int i = 0; i < WORKERS; ++i) {
    if(churn[i].other) {
      printf("VM_UACCESS FAIL churn worker=%d unexpected=%u op=%d last=%ld\n", i, churn[i].other,
             churn[i].last_op, churn[i].last_other);
      ok = 0;
    }
    /* Every worker ran, saw both valid and revoked spans. */
    if(!churn[i].ops || !churn[i].ok || !churn[i].fault) {
      printf("VM_UACCESS FAIL churn worker=%d ops=%u ok=%u efault=%u\n", i, churn[i].ops, churn[i].ok, churn[i].fault);
      ok = 0;
    }
  }
  if(failures) { printf("VM_UACCESS FAIL churn mapping-changes-failed=%u\n", failures); }
  return ok;
}

/* ---- Blocked calls whose user memory changes while they wait ------------ */

/* 1 when the process leader sleeps in the kernel, from /proc/processes. */
static int leader_sleeping(pid_t pid) {
  FILE* f = fopen("/proc/processes", "r");
  if(!f) { return -1; }
  char line[160];
  int sleeping = 0;
  while(fgets(line, sizeof(line), f)) {
    unsigned id = 0, parent = 0;
    char state = 0;
    if(sscanf(line, "%u %u %c", &id, &parent, &state) == 3 && id == (unsigned)pid) {
      sleeping = state == 'S';
      break;
    }
  }
  fclose(f);
  return sleeping;
}

/* Enroll the readers in FIFO order. Keep the writer open while checking
 * completion: closing it earlier would wake both and hide a lost wakeup. */
static int two_pipe_readers(int fault_first) {
  int fds[2];
  if(pipe(fds)) { return 0; }
  pid_t children[2] = {-1, -1};
  struct timespec tick = {0, 1000000};
  int ok = 1;
  fflush(stdout);
  for(int i = 0; i < 2 && ok; ++i) {
    children[i] = fork();
    if(!children[i]) {
      if(close(fds[1])) { _exit(2); }
      char data[8];
      int fault = !i && fault_first;
      size_t length = fault_first ? 8 : 4;
      long rc = sys3(SYS_READ, fds[0], fault ? VM_TEXT_BASE / 2 : (long)data, length);
      const char* want = i && !fault_first ? "kedx" : "blockedx";
      _exit(fault ? rc != -EFAULT : rc != (long)length || memcmp(data, want, length) != 0);
    }
    ok = 0;
    for(int ms = 0; children[i] > 0 && ms < STALL_MS; ++ms) {
      if(leader_sleeping(children[i]) == 1) { ok = 1; break; }
      nanosleep(&tick, NULL);
    }
  }
  ok = ok && write(fds[1], "blockedx", 8) == 8;
  for(int i = 0; i < 2 && ok; ++i) {
    int status;
    ok = 0;
    for(int ms = 0; ms < STALL_MS; ++ms) {
      pid_t result = waitpid(children[i], &status, WNOHANG);
      if(result < 0) { break; }
      if(result == children[i]) {
        children[i] = -1;
        ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
        break;
      }
      nanosleep(&tick, NULL);
    }
  }
  ok &= close(fds[1]) == 0;
  for(int i = 0; i < 2; ++i) {
    if(children[i] > 0) { waitpid(children[i], NULL, 0); }
  }
  ok &= close(fds[0]) == 0;
  if(!ok) { printf("VM_UACCESS FAIL two-pipe-readers fault_first=%d\n", fault_first); }
  return ok;
}

enum blocked_kind { BLOCK_PIPE, BLOCK_FUTEX };
enum blocked_change { KEEP, REVOKE_WRITE, REVOKE_ALL, UNMAP };

/* The leader blocks; a helper thread waits until /proc shows it asleep, then
 * changes the mapping and releases it. The change therefore happens while the
 * call is provably waiting, not merely after some delay. */
struct blocked_call {
  enum blocked_kind kind;
  enum blocked_change change;
  pid_t leader;
  int write_fd;
  unsigned char* page;
  unsigned* word;
  int armed, returned, observed, changed, unmapped;
  int64_t wait_start_us;
  long wake_rc, rewake_rc;
};

#define FUTEX_TIMEOUT_US 300000

static int64_t monotonic_us(void) {
  struct timespec now;
  if(clock_gettime(CLOCK_MONOTONIC, &now)) { return -1; }
  return now.tv_sec * INT64_C(1000000) + now.tv_nsec / 1000;
}

static void* blocked_helper(void* raw) {
  struct blocked_call* b = raw;
  while(!load_int(&b->armed)) { sys3(SYS_YIELD, 0, 0, 0); }
  for(unsigned ms = 0; ms < STALL_MS && !b->observed; ++ms) {
    b->observed = leader_sleeping(b->leader) == 1;
    /* A join after an early return also looks asleep in /proc. */
    if(load_int(&b->returned)) { b->observed = 0; return NULL; }
    if(!b->observed) {
      struct timespec pause = {0, 1000000};
      nanosleep(&pause, NULL);
    }
  }
  switch(b->change) {
    case KEEP: b->changed = 1; break;
    case REVOKE_WRITE: b->changed = mprotect(b->page, PAGE, PROT_READ) == 0; break;
    case REVOKE_ALL: b->changed = mprotect(b->page, PAGE, PROT_NONE) == 0; break;
    case UNMAP: b->changed = b->unmapped = munmap(b->page, PAGE) == 0; break;
  }
  if(load_int(&b->returned)) { b->observed = 0; return NULL; }
  if(b->kind == BLOCK_PIPE) {
    /* Without the data the reader would wait forever: end it with EOF. */
    if(write(b->write_fd, "blockedx", 8) != 8) { close(b->write_fd); b->write_fd = -1; b->changed = 0; }
    return NULL;
  }
  /* Even if the leader has not been scheduled to publish its return, the
   * unmap must precede the earliest possible expiry of its timed wait. */
  int64_t now = monotonic_us();
  if(b->wait_start_us < 0 || now < b->wait_start_us || now - b->wait_start_us >= FUTEX_TIMEOUT_US) {
    b->observed = 0;
    return NULL;
  }
  long wake = MENIOS_FUTEX_WAKE | MENIOS_FUTEX_PRIVATE;
  b->wake_rc = __menios_syscall6(SYS_FUTEX, (long)b->word, wake, 1, 0, 0, 0);
  /* meniOS reads the word even to wake, so a revoked word wakes no one until
   * access returns. An unmapped word leaves the waiter to its timeout. */
  if(b->change == REVOKE_ALL && mprotect(b->page, PAGE, PROT_READ | PROT_WRITE) == 0) {
    b->rewake_rc = __menios_syscall6(SYS_FUTEX, (long)b->word, wake, 1, 0, 0, 0);
  }
  return NULL;
}

struct blocked_tally { unsigned rounds, observed, revoked, kept, woken, timed_out, wake_faults; };

static int blocked_round(enum blocked_kind kind, enum blocked_change change, struct blocked_tally* t) {
  struct blocked_call b = {.kind = kind, .change = change, .leader = getpid(), .write_fd = -1};
  int fds[2] = {-1, -1};
  /* A read straddles two pages; a futex word has its own mapping, because
   * only whole mappings can be removed. */
  size_t span = kind == BLOCK_PIPE ? 2 * PAGE : PAGE;
  unsigned char* area = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if(area == MAP_FAILED) { return 0; }
  b.page = area + span - PAGE; /* the page whose access changes */
  b.word = (unsigned*)b.page;
  int ok = kind == BLOCK_FUTEX || pipe(fds) == 0;
  b.write_fd = fds[1];
  pthread_t helper;
  int started = ok && pthread_create(&helper, NULL, blocked_helper, &b) == 0;
  long rc = -ENOTRECOVERABLE;
  if(started) {
    if(kind == BLOCK_FUTEX) { b.wait_start_us = monotonic_us(); }
    store_int(&b.armed, 1);
    if(kind == BLOCK_PIPE) {
      rc = sys3(SYS_READ, fds[0], (long)(b.page - 4), 8);
    } else {
      rc = __menios_syscall6(SYS_FUTEX, (long)b.word, MENIOS_FUTEX_WAIT | MENIOS_FUTEX_PRIVATE, 0,
                             FUTEX_TIMEOUT_US, 0, 0);
    }
    store_int(&b.returned, 1);
    if(pthread_join(helper, NULL)) { _exit(4); }
  }
  ok = started && b.changed;
  ++t->rounds;
  t->observed += b.observed;
  if(ok && kind == BLOCK_PIPE) {
    ok = nonblocking(fds[0]);
    char scratch[16];
    if(change == KEEP) {
      ok = ok && rc == 8 && !memcmp(b.page - 4, "blockedx", 8);
    } else {
      /* The destination was revoked while the read waited: the bytes stay
       * queued, in order, for the next read. */
      ++t->revoked;
      ok = ok && rc == -EFAULT && readable(fds[0]) && read(fds[0], scratch, sizeof(scratch)) == 8 &&
           !memcmp(scratch, "blockedx", 8);
      t->kept += ok;
    }
    ok = ok && write(b.write_fd, "z", 1) == 1 && read(fds[0], scratch, 1) == 1 && scratch[0] == 'z';
  } else if(ok) {
    switch(change) {
      case KEEP: ok = b.wake_rc == 1 && rc == 0; break;
      case REVOKE_ALL: ok = b.wake_rc == -EFAULT && b.rewake_rc == 1 && rc == 0; break;
      case UNMAP: ok = b.wake_rc == -EFAULT && rc == -ETIMEDOUT; break;
      default: ok = 0;
    }
    t->revoked += change != KEEP;
    t->woken += rc == 0;
    t->timed_out += rc == -ETIMEDOUT;
    t->wake_faults += b.wake_rc == -EFAULT;
  }
  if(!ok || !b.observed) {
    printf("VM_UACCESS FAIL blocked %s change=%d changed=%d observed=%d rc=%ld wake=%ld rewake=%ld\n",
           kind == BLOCK_PIPE ? "read" : "futex", change, b.changed, b.observed, rc, b.wake_rc, b.rewake_rc);
  }
  if(fds[0] >= 0) { ok &= close(fds[0]) == 0; }
  if(b.write_fd >= 0) { ok &= close(b.write_fd) == 0; }
  int unmapped = b.unmapped || munmap(area, span) == 0;
  return ok && b.observed && unmapped;
}

/* Pipe reads alternate between a kept and a write-revoked destination;
 * futex waits cycle through a kept word, a revoked word and an unmapped one. */
static int blocked_calls(struct blocked_tally* reads, struct blocked_tally* waits) {
  int ok = 1;
  static const enum blocked_change futex_changes[] = {KEEP, REVOKE_ALL, UNMAP};
  for(unsigned i = 0; i < 8; ++i) { ok = blocked_round(BLOCK_PIPE, i & 1 ? REVOKE_WRITE : KEEP, reads) && ok; }
  for(unsigned i = 0; i < 6; ++i) { ok = blocked_round(BLOCK_FUTEX, futex_changes[i % 3], waits) && ok; }
  return ok && reads->observed == reads->rounds && waits->observed == waits->rounds;
}

/* Each round runs in a child, so an unexpected user fault is reported as a
 * signal, a stuck worker cannot hang the suite, and the child's teardown
 * returns every page it used. */
static int churn_child(unsigned mutations, int last) {
  fflush(stdout);
  pid_t child = fork();
  if(!child) {
    unsigned performed = 0;
    struct blocked_tally reads = {0}, waits = {0};
    int fds = open_descriptors();
    int ok = churn_round(mutations, &performed);
    ok = blocked_calls(&reads, &waits) && ok && fds == open_descriptors();
    unsigned ops = 0, faults = 0, good = 0, timeouts = 0, migrations = 0;
    uint64_t cpus = 0;
    for(int i = 0; i < WORKERS; ++i) {
      ops += churn[i].ops; faults += churn[i].fault; good += churn[i].ok; timeouts += churn[i].timeout;
      migrations += churn[i].migrations; cpus |= churn[i].cpus;
    }
    /* With several CPUs online, the workers must have run on more than one
     * and moved between them while the mapping changed. */
    int online = online_cpus(), used = __builtin_popcountll(cpus);
    ok = ok && online > 0 && (online == 1 || (used > 1 && migrations > 0));
    if(last || !ok) {
      printf("VM_UACCESS churn workers=%d mutations=%u ops=%u ok=%u efault=%u futex_timeouts=%u "
             "cpus=%d/%d migrations=%u fds=%d/%d\n", WORKERS, performed, ops, good, faults, timeouts, used,
             online, migrations, fds, open_descriptors());
      printf("VM_UACCESS blocked reads=%u observed=%u revoked=%u data_kept=%u "
             "futex_waits=%u observed=%u revoked=%u woken=%u timed_out=%u wake_faults=%u\n",
             reads.rounds, reads.observed, reads.revoked, reads.kept, waits.rounds, waits.observed, waits.revoked,
             waits.woken, waits.timed_out, waits.wake_faults);
    }
    fflush(stdout);
    _exit(ok && timeouts ? 0 : 1);
  }
  int status;
  if(child < 0 || waitpid(child, &status, 0) != child) { return 0; }
  if(WIFSIGNALED(status)) { printf("VM_UACCESS FAIL churn signal=%d\n", WTERMSIG(status)); }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int uaccess_churn_check(void) {
  int ok = two_pipe_readers(1);
  ok &= two_pipe_readers(0);
  printf("VM_UACCESS two-readers %s\n", ok ? "PASS" : "FAIL");
  ok = churn_child(400, 0) && churn_child(400, 0) && ok;
  long pages = settled_pages(free_pages());
  ok = churn_child(1200, 1) && ok;
  long after = settled_pages(pages);
  printf("VM_UACCESS churn free_pages=%ld/%ld\n", pages, after);
  fflush(stdout);
  return ok && pages > 0 && after == pages;
}

/* `vm_check uaccess-stress SEED ITERATIONS` repeats the randomized pass. */
static int parse_number(const char* text, unsigned long long limit, unsigned long long* out) {
  char* end = NULL;
  errno = 0;
  unsigned long long value = strtoull(text, &end, 10);
  if(errno || end == text || *end || text[0] == '-' || value > limit) { return 0; }
  *out = value;
  return 1;
}

int uaccess_stress_main(int argc, char** argv) {
  unsigned long long seed = 0x507, iterations = 20000;
  if(argc > 4 || (argc > 2 && !parse_number(argv[2], UINT64_MAX, &seed)) ||
     (argc > 3 && !parse_number(argv[3], MAX_ITERATIONS, &iterations)) || !seed || iterations < 4) {
    printf("UACCESS_STRESS FAIL usage: vm_check uaccess-stress [SEED [ITERATIONS]]\n");
    fflush(stdout);
    return 2;
  }
  /* Standalone stress has no preceding VM suite to populate caches. */
  struct tally warm = {0};
  int ok = table_cycle(&warm);
  ok &= uaccess_random_check(seed, (unsigned)iterations);
  ok = uaccess_churn_check() && ok;
  printf("UACCESS_STRESS %s seed=%llu iterations=%llu\n", ok ? "PASS" : "FAIL", seed, iterations);
  fflush(stdout);
  return ok ? 0 : 1;
}
