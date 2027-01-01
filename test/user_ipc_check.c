#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <time.h>
#include "guest_free_pages.h"
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if(!(expr)) { printf("IPC_FAIL line %d errno %d\n", __LINE__, errno); fflush(stdout); return 1; } } while(0)
#define ADDR(x) ((const struct sockaddr*)&(x))

static int named_memory(void) {
  mode_t previous = umask(0077);
  int fd = shm_open("/ipc-named", O_CREAT | O_EXCL | O_RDWR, 0666);
  umask(previous);
  struct stat st;
  CHECK(fd >= 0 && fstat(fd, &st) == 0 && (st.st_mode & 0777) == 0600);
  CHECK(ftruncate(fd, 4096) == 0);
  volatile int* shared = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  CHECK(shared != MAP_FAILED);
  pid_t child = fork();
  CHECK(child >= 0);
  if(!child) {
    fd = shm_open("/ipc-named", O_RDWR, 0);
    if(fd < 0) { _exit(1); }
    volatile int* other = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if(other == MAP_FAILED || other == shared || shm_unlink("/ipc-named")) { _exit(2); }
    *other = 23;
    _exit(0);
  }
  int status;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  CHECK(*shared == 23 && shm_open("/ipc-named", O_RDONLY, 0) < 0 && errno == ENOENT);
  CHECK(munmap((void*)shared, 4096) == 0);
  return 0;
}

static int resize_and_permissions(void) {
  int fd = shm_open("/ipc-resize", O_CREAT | O_EXCL | O_RDWR, 0600);
  CHECK(fd >= 0 && shm_unlink("/ipc-resize") == 0 && ftruncate(fd, 4097) == 0);
  unsigned char* data = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  CHECK(data != MAP_FAILED);
  data[4095] = 7;
  data[4096] = 11;
  data[4097] = 23; // Padding written by the old mapping.
  CHECK(munmap(data, 8192) == 0 && ftruncate(fd, 8193) == 0);
  volatile unsigned char* ro = mmap(NULL, 12288, PROT_READ, MAP_SHARED, fd, 0);
  CHECK(ro != MAP_FAILED && ro[4095] == 7 && ro[4096] == 11 && !ro[4097] && !ro[12287]);
  CHECK(mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0) == MAP_FAILED && errno == EACCES);
  CHECK(mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 12288) == MAP_FAILED && errno == EINVAL);
  CHECK(munmap((void*)ro, 12288) == 0 && ftruncate(fd, 4096) == 0 && ftruncate(fd, 8192) == 0);
  data = mmap(NULL, 8192, PROT_READ, MAP_SHARED, fd, 0);
  CHECK(data != MAP_FAILED && data[4095] == 7 && !data[4096]);
  CHECK(munmap(data, 8192) == 0 && ftruncate(fd, 0) == 0);
  return close(fd);
}

static int datagram_vectors(int src, int dst) {
  // Different send and receive boundaries must preserve the single datagram.
  struct iovec input[] = {{"ab", 2}, {"cde", 3}};
  struct msghdr message = {.msg_iov = input, .msg_iovlen = 2};
  if(sendmsg(src, &message, 0) != 5) { return 0; }

  char first[4] = {0}, second[3] = {0};
  struct iovec output[] = {{first, 3}, {second, 2}};
  struct msghdr received = {.msg_iov = output, .msg_iovlen = 2};
  return recvmsg(dst, &received, MSG_DONTWAIT) == 5 && received.msg_flags == 0 &&
         !memcmp(first, "abc", sizeof(first)) && !memcmp(second, "de", sizeof(second)) &&
         recvmsg(dst, &received, MSG_DONTWAIT) == -1 && errno == EAGAIN;
}

static int datagrams(void) {
  struct sockaddr_un a = {.sun_family=AF_UNIX, .sun_path={0,'a',0,'b'}};
  socklen_t alen = offsetof(struct sockaddr_un, sun_path) + 4;
  int src = socket(AF_UNIX, SOCK_DGRAM, 0);
  int dst = socket(AF_LOCAL, SOCK_DGRAM | SOCK_NONBLOCK, 0);
  CHECK(src >= 0 && dst >= 0);
  CHECK(bind(dst, ADDR(a), alen) == 0);
  CHECK(bind(src, ADDR(a), alen) < 0 && errno == EADDRINUSE);
  CHECK(bind(src, ADDR(a), alen - 1) == 0);
  char buf[8];
  CHECK(recv(dst, buf, sizeof(buf), 0) < 0 && errno == EAGAIN);
  CHECK(sendto(src, "hello", 5, 0, ADDR(a), alen) == 5);
  CHECK(sendto(src, "", 0, 0, ADDR(a), alen) == 0);
  struct sockaddr_un sender;
  socklen_t size = sizeof(sender);
  CHECK(recvfrom(dst, buf, 2, MSG_PEEK | MSG_TRUNC, (struct sockaddr*)&sender, &size) == 5);
  CHECK(size == alen - 1 && !memcmp(&sender, &a, size) && !memcmp(buf, "he", 2));
  CHECK(read(dst, buf, 2) == 2 && read(dst, buf, 8) == 0);
  CHECK(connect(src, ADDR(a), alen) == 0);
  CHECK(datagram_vectors(src, dst));
  CHECK(write(src, "z", 1) == 1 && read(dst, buf, 1) == 1 && buf[0] == 'z');
  close(dst);
  CHECK(recv(src, buf, 1, MSG_DONTWAIT) < 0 && errno == EAGAIN);
  CHECK(send(src, "z", 1, 0) < 0 && errno == ECONNREFUSED);
  close(src);
  return 0;
}

static int send_buffer(int fd, int buffer) {
  union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(int))]; } control = {0};
  struct iovec iov[] = {{"pi",2},{"xels",4}};
  struct msghdr msg = {.msg_iov=iov, .msg_iovlen=2, .msg_control=control.data, .msg_controllen=sizeof(control)};
  struct cmsghdr* c = CMSG_FIRSTHDR(&msg);
  *c = (struct cmsghdr){CMSG_LEN(sizeof(int)), SOL_SOCKET, SCM_RIGHTS};
  memcpy(CMSG_DATA(c), &buffer, sizeof(buffer));
  return sendmsg(fd, &msg, 0);
}

#define SURFACE_BYTES (1920 * 1080 * 4)
#define SURFACE_ROUNDS 4

static int receive_buffer(int peer) {
  union { struct cmsghdr align; char data[CMSG_SPACE(sizeof(int)) + CMSG_SPACE(sizeof(struct ucred))]; } control;
  char label[6];
  struct iovec iov = {label, sizeof(label)};
  struct msghdr msg = {.msg_iov=&iov, .msg_iovlen=1, .msg_control=control.data, .msg_controllen=sizeof(control)};
  if(recvmsg(peer, &msg, MSG_CMSG_CLOEXEC) != sizeof(label) || msg.msg_flags) { return -1; }
  int fd = -1;
  for(struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
    if(c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) { memcpy(&fd, CMSG_DATA(c), sizeof(fd)); }
  }
  return fd;
}

// Keep a view for each client while receiving/replacing the next generation.
static int window_views(int peer, int sender) {
  enum { CLIENTS = 32, BYTES = 4096 };
  unsigned char* views[CLIENTS] = {0};
  for(unsigned round = 0; round < 2; ++round) {
    for(unsigned i = 0; i < CLIENTS; ++i) {
      int fd;
      if(sender) {
        fd = shm_open("/ipc-window", O_CREAT | O_EXCL | O_RDWR, 0600);
        CHECK(fd >= 0 && !shm_unlink("/ipc-window") && !ftruncate(fd, BYTES));
      } else {
        fd = receive_buffer(peer);
        CHECK(fd >= 0);
      }
      unsigned char* p = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      CHECK(p != MAP_FAILED);
      unsigned char tag = 1 + i + round * CLIENTS;
      if(sender) {
        p[0] = tag;
        CHECK(send_buffer(peer, fd) == 6);
      }
      close(fd);
      if(sender) {
        char reply;
        CHECK(read(peer, &reply, 1) == 1 && reply == 'W' && p[BYTES-1] == tag);
      } else {
        CHECK(p[0] == tag);
        p[BYTES-1] = tag;
        CHECK(write(peer, "W", 1) == 1);
      }
      if(views[i]) { CHECK(views[i][0] == i + 1 && !munmap(views[i], BYTES)); }
      views[i] = p;
    }
  }
  for(unsigned i=0; i<CLIENTS; ++i) { CHECK(!munmap(views[i], BYTES)); }
  return 0;
}

static int receive_surfaces(int peer) {
  unsigned char* previous = NULL;
  for(int round = 0; round < SURFACE_ROUNDS; ++round) {
    int fd = receive_buffer(peer);
    CHECK(fd >= 0);
    unsigned char* pixels = mmap(NULL, SURFACE_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    CHECK(pixels != MAP_FAILED);
    for(size_t i = 0; i < SURFACE_BYTES; i += 4096) {
      CHECK(pixels[i] == (unsigned char)(round + i / 4096));
      pixels[i + 4095] = (unsigned char)(i / 4096 + 17);
    }
    if(previous) { CHECK(munmap(previous, SURFACE_BYTES) == 0); }
    previous = pixels;
    CHECK(write(peer, "R", 1) == 1);
  }
  return munmap(previous, SURFACE_BYTES);
}

// Release 16-page runs while keeping the interleaved allocations alive. The
// host regression independently checks exact physical frame identities.
static int fragment_for_surfaces(void) {
  int holes = shm_open("/ipc-holes", O_CREAT | O_EXCL | O_RDWR, 0600);
  int pins = shm_open("/ipc-pins", O_CREAT | O_EXCL | O_RDWR, 0600);
  if(holes < 0 || pins < 0 || shm_unlink("/ipc-holes") || shm_unlink("/ipc-pins")) { return -1; }
  for(size_t run = 1; run <= (2 * SURFACE_BYTES / 4096 + 15) / 16; ++run) {
    if(ftruncate(holes, run * 16 * 4096) || ftruncate(pins, run * 4096)) { return -1; }
  }
  close(holes);
  return pins;
}

static int replace_surfaces(int peer) {
  unsigned char* previous = NULL;
  int pins = fragment_for_surfaces();
  CHECK(pins >= 0);
  long before = free_pages(), minimum = before, max_ms = 0;
  for(int round = 0; round < SURFACE_ROUNDS; ++round) {
    int fd = shm_open("/ipc-surface", O_CREAT | O_EXCL | O_RDWR, 0600);
    CHECK(fd >= 0 && shm_unlink("/ipc-surface") == 0);
    struct timespec start, finish;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &start) == 0 && ftruncate(fd, SURFACE_BYTES) == 0);
    CHECK(clock_gettime(CLOCK_MONOTONIC, &finish) == 0);
    long ms = (finish.tv_sec - start.tv_sec) * 1000 + (finish.tv_nsec - start.tv_nsec) / 1000000;
    if(ms > max_ms) { max_ms = ms; }
    unsigned char* pixels = mmap(NULL, SURFACE_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(pixels != MAP_FAILED);
    for(size_t i = 0; i < SURFACE_BYTES; i += 4096) {
      CHECK(!pixels[i] && !pixels[i + 4095]);
      pixels[i] = (unsigned char)(round + i / 4096);
    }
    CHECK(send_buffer(peer, fd) == 6);
    close(fd);
    char reply;
    CHECK(read(peer, &reply, 1) == 1 && reply == 'R');
    for(size_t i = 0; i < SURFACE_BYTES; i += 4096) {
      CHECK(pixels[i + 4095] == (unsigned char)(i / 4096 + 17));
    }
    long sample = free_pages();
    CHECK(sample >= 0);
    if(sample < minimum) { minimum = sample; }
    if(previous) { CHECK(munmap(previous, SURFACE_BYTES) == 0); }
    previous = pixels;
  }
  CHECK(munmap(previous, SURFACE_BYTES) == 0);
  close(pins);
  printf("SHM_SURFACES frames-per-surface=%d peak-pages=%ld max-allocation-ms=%ld\n",
         SURFACE_BYTES / 4096, before - minimum, max_ms);
  fflush(stdout);
  return 0;
}

static int server(int listener, int parent, volatile int* inherited) {
  int peer = accept(listener, NULL, NULL);
  CHECK(peer >= 0);
  close(listener);
  union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int)) + CMSG_SPACE(sizeof(struct ucred))]; } control;
  char data[6] = {0};
  struct iovec iov = {data, 2};
  struct msghdr msg = {.msg_iov=&iov, .msg_iovlen=1, .msg_control=control.bytes, .msg_controllen=sizeof(control)};
  CHECK(recvmsg(peer, &msg, MSG_CMSG_CLOEXEC) == 2 && msg.msg_flags == 0);
  int buffer = -1;
  struct ucred cred = {.pid=-1};
  for(struct cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
    if(c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) { memcpy(&buffer, CMSG_DATA(c), sizeof(buffer)); }
    if(c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS) { memcpy(&cred, CMSG_DATA(c), sizeof(cred)); }
  }
  CHECK(buffer >= 0 && cred.pid == parent && !cred.uid && !cred.gid);
  CHECK(fcntl(buffer, F_GETFD) == FD_CLOEXEC);
  CHECK(read(peer, data + 2, 4) == 4 && !memcmp(data, "pixels", 6));
  socklen_t n = sizeof(cred);
  CHECK(getsockopt(peer, SOL_SOCKET, SO_PEERCRED, &cred, &n) == 0 && cred.pid == parent);
  volatile int* mapped = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, buffer, 4096);
  CHECK(mapped != MAP_FAILED && *mapped == 42);
  close(buffer);
  *mapped = 45;
  CHECK(*inherited == 45);
  *inherited = 47;
  CHECK(write(peer, "!", 1) == 1);
  CHECK(window_views(peer, 0) == 0);
  CHECK(receive_surfaces(peer) == 0);
  close(peer);
  return 0; // Exit releases both mappings.
}

static int ipc_workload(void) {
  CHECK(named_memory() == 0);
  CHECK(datagrams() == 0);
  int fd = shm_open("/ipc-test", O_CREAT | O_EXCL | O_RDWR, 0600);
  CHECK(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC);
  CHECK(shm_open("/ipc-test", O_CREAT | O_EXCL | O_RDWR, 0600) < 0 && errno == EEXIST);
  CHECK(ftruncate(fd, 8192) == 0);
  int ro = shm_open("/ipc-test", O_RDONLY, 0);
  CHECK(ro >= 0);
  CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, ro, 0) == MAP_FAILED && errno == EACCES);
  close(ro);
  volatile int* pixels = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 4096);
  CHECK(pixels != MAP_FAILED && *pixels == 0);
  *pixels = 42;
  CHECK(ftruncate(fd, 1) < 0 && errno == EBUSY);
  CHECK(shm_unlink("/ipc-test") == 0);
  CHECK(shm_open("/ipc-test", O_RDONLY, 0) < 0 && errno == ENOENT);
  int fresh = shm_open("/ipc-test", O_CREAT | O_EXCL | O_RDWR, 0600);
  struct stat st;
  CHECK(fresh >= 0 && fstat(fresh, &st) == 0 && st.st_size == 0);
  close(fresh);
  CHECK(shm_unlink("/ipc-test") == 0);
  int listener = socket(AF_UNIX, SOCK_STREAM, 0);
  struct sockaddr_un path = {.sun_family=AF_UNIX, .sun_path="/tmp/ipc-test"};
  CHECK(listener >= 0 && bind(listener, ADDR(path), sizeof(path)) == 0);
  CHECK(stat(path.sun_path, &st) == 0 && S_ISSOCK(st.st_mode));
  int enabled = 1;
  CHECK(setsockopt(listener, SOL_SOCKET, SO_PASSCRED, &enabled, sizeof(enabled)) == 0);
  CHECK(listen(listener, 2) == 0);
  int parent = getpid();
  int child = fork();
  CHECK(child >= 0);
  if(!child) {
    close(fd);
    _exit(server(listener, parent, pixels));
  }
  int peer = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(peer >= 0 && connect(peer, ADDR(path), sizeof(path)) == 0);
  close(listener);
  CHECK(unlink(path.sun_path) == 0);
  int replacement = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(replacement >= 0 && bind(replacement, ADDR(path), sizeof(path)) == 0);
  CHECK(listen(replacement, 1) == 0);
  int next = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(next >= 0 && connect(next, ADDR(path), sizeof(path)) == 0);
  int accepted = accept(replacement, NULL, NULL);
  CHECK(accepted >= 0 && write(next, "n", 1) == 1);
  char value;
  CHECK(read(accepted, &value, 1) == 1 && value == 'n');
  CHECK(shutdown(accepted, SHUT_RD) == 0);
  struct pollfd writer = {.fd=next, .events=POLLOUT};
  CHECK(poll(&writer, 1, 1000) == 1 && writer.revents == POLLERR);
  CHECK(send(next, "x", 1, MSG_NOSIGNAL) < 0 && errno == EPIPE);
  CHECK(write(accepted, "r", 1) == 1 && read(next, &value, 1) == 1 && value == 'r');
  close(accepted);
  close(next);
  close(replacement);
  CHECK(unlink(path.sun_path) == 0);
  CHECK(send_buffer(peer, fd) == 6);
  close(fd);
  struct pollfd p = {.fd=peer, .events=POLLIN};
  CHECK(poll(&p, 1, 5000) == 1 && (p.revents & POLLIN));
  char reply;
  CHECK(read(peer, &reply, 1) == 1 && reply == '!' && *pixels == 47);
  CHECK(window_views(peer, 1) == 0);
  CHECK(replace_surfaces(peer) == 0);
  CHECK(read(peer, &reply, 1) == 0);
  int status = 0;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
  CHECK(munmap((void*)pixels, 4096) == 0);
  close(peer);
  return 0;
}

static int exec_release(void) {
  int fd = shm_open("/ipc-exec", O_CREAT | O_EXCL | O_RDWR, 0600);
  CHECK(fd >= 0 && shm_unlink("/ipc-exec") == 0 && ftruncate(fd, 8192) == 0);
  pid_t child = fork();
  CHECK(child >= 0);
  if(!child) {
    if(mmap(NULL, 8192, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED) { _exit(2); }
    if(dup2(fd, 12) < 0 || fcntl(12, F_SETFD, 0) < 0) { _exit(3); }
    char* args[] = {"/bin/ipc_check", "after-exec", NULL};
    execv(args[0], args);
    _exit(4);
  }
  int status;
  CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
  struct stat st;
  CHECK(fstat(fd, &st) == 0 && st.st_size == 4096);
  return close(fd);
}

int main(int argc, char** argv) {
  if(argc == 2 && !strcmp(argv[1], "after-exec")) { return ftruncate(12, 4096) != 0; }
  CHECK(exec_release() == 0 && resize_and_permissions() == 0);
  long baseline = -1, previous = -1, after = free_pages();
  printf("SHM_START free-pages=%ld\n", after);
  fflush(stdout);
  for(int round = 0; round < 4; ++round) {
    pid_t child = fork();
    CHECK(child >= 0);
    if(!child) { _exit(ipc_workload()); }
    int status;
    CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
    after = free_pages();
    printf("SHM_CYCLE round=%d free-pages=%ld\n", round, after);
    fflush(stdout);
    if(!round) { baseline = after; }
    // This is a system-wide counter. Boot jobs can finish during a cycle.
    CHECK(after > 0 && after >= previous);
    previous = after;
  }
  printf("SHM_RETIRED free-before=%ld free-after=%ld\n", baseline, after);
  puts("IPC_OK");
  return 0;
}
