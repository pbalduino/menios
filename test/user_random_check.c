#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define REQUIRE(expr) do { if(!(expr)) { printf("RNG_CHECK FAIL line=%d errno=%d\n", __LINE__, errno); return 1; } } while(0)

static volatile int interrupted;
static void on_alarm(int signo) { interrupted = signo; }

static int wait_for_seed(int operation, int fd) {
  unsigned char byte;
  switch(operation) {
    case 0: return getrandom(&byte, 1, 0) == 1;
    case 1: return read(fd, &byte, 1) == 1;
    default: {
      struct pollfd reader = {.fd=fd, .events=POLLRDNORM};
      return poll(&reader, 1, -1) == 1 && (reader.revents & POLLRDNORM);
    }
  }
}

// These vectors are only for disposable test guests with a fixed host fixture.
static int restored_reader(const char* mode, int random, int urandom) {
  static const char* expected[] = {
    "dbe85212140f07be9e656c3c738fb2b5906625c7e6400b9fb0658b65af14e3ef",
    "e51ee61b77773f76793d4c17a05af5668a03f57191e77f8c06488f61c7b50ae1"
  };
  unsigned char output[32];
  struct pollfd readers[] = {{random, POLLIN, 0}, {urandom, POLLIN, 0}};
  REQUIRE(getrandom(output, 1, GRND_NONBLOCK) == -1 && errno == EAGAIN);
  REQUIRE(poll(readers, 2, 0) == 0);
  REQUIRE(read(random, output, 1) == -1 && errno == EAGAIN);
  REQUIRE(read(urandom, output, 1) == -1 && errno == EAGAIN);
  puts("RNG_CLONE_WAITING");
  fflush(stdout);
  REQUIRE(getrandom(output, sizeof(output), 0) == sizeof(output));
  char hex[65];
  for(unsigned i = 0; i < sizeof(output); ++i) { snprintf(hex + 2*i, 3, "%02x", (unsigned)output[i]); }
  REQUIRE(strcmp(hex, expected[strcmp(mode, "cloneb") == 0]) == 0);
  REQUIRE(poll(readers, 2, 0) == 2);
  puts("RNG_CLONE_PASS");
  return 0;
}

int user_random_check(const char* mode) {
  int random = open("/dev/random", O_RDONLY | O_NONBLOCK);
  int urandom = open("/dev/urandom", O_RDONLY | O_NONBLOCK);
  unsigned char a[300], b[256], c[256];
  REQUIRE(random >= 0 && urandom >= 0);
  if(!strcmp(mode, "clonea") || !strcmp(mode, "cloneb")) { return restored_reader(mode, random, urandom); }
  REQUIRE(getrandom(NULL, 0, 0) == 0 && read(random, a, 0) == 0);
  REQUIRE(getrandom(a, 1, 2) == -1 && errno == EINVAL);
  REQUIRE(getrandom(NULL, 1, 0) == -1 && errno == EFAULT);
  struct pollfd readers[] = {{random, POLLIN, 0}, {urandom, POLLIN, 0}};
  struct epoll_event event = {.events=EPOLLIN | EPOLLET, .data.fd=random};
  int ep = epoll_create1(0);
  REQUIRE(ep >= 0 && epoll_ctl(ep, EPOLL_CTL_ADD, random, &event) == 0);
  if(strcmp(mode, "host") != 0) {
    REQUIRE(getrandom(a, 1, GRND_NONBLOCK) == -1 && errno == EAGAIN);
    REQUIRE(read(random, a, 1) == -1 && errno == EAGAIN);
    REQUIRE(read(urandom, a, 1) == -1 && errno == EAGAIN);
    REQUIRE(poll(readers, 2, 0) == 0 && epoll_wait(ep, &event, 1, 0) == 0);
    int alias = dup(urandom);
    REQUIRE(alias >= 0 && fcntl(alias, F_SETFL, 0) == 0 && !(fcntl(urandom, F_GETFL) & O_NONBLOCK));
    close(alias);
    signal(SIGALRM, on_alarm);
    alarm(1);
    REQUIRE(getrandom(a, 1, 0) == -1 && errno == EINTR && interrupted == SIGALRM);
    if(strcmp(mode, "absent") == 0) {
      REQUIRE(poll(readers, 2, 0) == 0);
      puts("RNG_CHECK PASS");
      return 0;
    }
    pid_t waiters[3];
    for(int i = 0; i < 3; ++i) {
      waiters[i] = fork();
      if(!waiters[i]) {
        if(i == 0) { close(random); close(urandom); close(ep); }
        _exit(wait_for_seed(i, urandom) ? 0 : 1);
      }
      REQUIRE(waiters[i] > 0);
    }
    nanosleep(&(struct timespec){.tv_nsec=100000000}, NULL);
    for(int i = 0; i < 3; ++i) { REQUIRE(waitpid(waiters[i], NULL, WNOHANG) == 0); }
    puts("RNG_WAITING");
    fflush(stdout);
    for(int i = 0; i < 3; ++i) {
      int status;
      REQUIRE(waitpid(waiters[i], &status, 0) == waiters[i] && WIFEXITED(status) && !WEXITSTATUS(status));
    }
  }
  REQUIRE(poll(readers, 2, 5000) == 2);
  REQUIRE(epoll_wait(ep, &event, 1, 0) == 1 && event.data.fd == random && (event.events & EPOLLIN));
  REQUIRE(epoll_wait(ep, &event, 1, 0) == 0);
  fd_set readable;
  FD_ZERO(&readable);
  FD_SET(urandom, &readable);
  REQUIRE(select(urandom + 1, &readable, NULL, NULL, &(struct timeval){0}) == 1 && FD_ISSET(urandom, &readable));
  REQUIRE(read(random, a, sizeof(a)) == sizeof(b));
  REQUIRE(read(urandom, b, sizeof(b)) == sizeof(b));
  REQUIRE(getrandom(c, sizeof(c), GRND_NONBLOCK) == sizeof(c));
  REQUIRE(memcmp(a, b, sizeof(b)) && memcmp(b, c, sizeof(c)));
  close(ep);
  close(random);
  close(urandom);
  puts("RNG_CHECK PASS");
  return 0;
}
